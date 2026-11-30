// SPDX-License-Identifier: BSD-2-Clause
// Live view: one tile per camera, MJPEG (server-drawn overlay) or raw H.264
// over WebSocket into Media Source Extensions with a canvas overlay.
import { api, el, initPage, prefs, sceneFeed, hms, STATES, countText } from './common.js';

const STATE_RGB = {
  free: [60, 200, 90], arriving: [150, 230, 240], occupied: [235, 60, 60],
  vacating: [255, 150, 40], needs_cleaning: [255, 205, 0],
};

// ---- raw H.264 player (fMP4 over WebSocket -> MSE) --------------------------
class RawPlayer {
  constructor(video, camera, { onUnsupported, onStatus }) {
    Object.assign(this, { video, camera, onUnsupported, onStatus });
    this.queue = [];
    this.closed = false;
    this.connect();
  }

  connect() {
    this.ws = new WebSocket(`wss://${location.host}/ws`, 'ma-fmp4');
    this.ws.binaryType = 'arraybuffer';
    this.ws.onopen = () => this.ws.send(`cam=${encodeURIComponent(this.camera)}`);
    this.ws.onmessage = (e) => (typeof e.data === 'string' ? this.control(JSON.parse(e.data)) : this.data(e.data));
    this.ws.onclose = () => {
      if (!this.closed) { this.onStatus('reconnecting…'); setTimeout(() => this.connect(), 2000); }
    };
  }

  control(m) {
    if (m.type === 'unsupported') { this.onUnsupported(`${m.codec} can't play in the browser`); return; }
    if (m.type !== 'init') return;
    const mime = `video/mp4; codecs="${m.codec}"`;
    if (!window.MediaSource || !MediaSource.isTypeSupported(mime)) {
      this.onUnsupported(`this browser can't play ${m.codec}`);
      return;
    }
    // New init segment: (re)build the MediaSource.
    this.queue = [];
    this.sb = null;
    this.ms = new MediaSource();
    this.video.src = URL.createObjectURL(this.ms);
    this.ms.addEventListener('sourceopen', () => {
      URL.revokeObjectURL(this.video.src);
      this.sb = this.ms.addSourceBuffer(mime);
      this.sb.mode = 'segments';
      this.sb.addEventListener('updateend', () => this.pump());
      this.pump();
    }, { once: true });
    this.onStatus('');
  }

  data(buf) {
    this.queue.push(buf);
    if (this.queue.length > 300) this.queue.splice(1, this.queue.length - 150); // never drop the init
    this.pump();
  }

  pump() {
    const sb = this.sb, v = this.video;
    if (!sb || sb.updating || this.ms.readyState !== 'open') return;
    if (this.queue.length) {
      // Append everything queued at once (one fragment per frame otherwise).
      const parts = this.queue.splice(0);
      const total = parts.reduce((n, p) => n + p.byteLength, 0);
      const out = new Uint8Array(total);
      let o = 0;
      for (const p of parts) { out.set(new Uint8Array(p), o); o += p.byteLength; }
      try { sb.appendBuffer(out); } catch { this.queue = []; }
      return;
    }
    if (v.buffered.length) {
      const end = v.buffered.end(v.buffered.length - 1);
      if (v.paused) v.play().catch(() => {});
      // Stay near the live edge.
      if (end - v.currentTime > 1.2 || v.currentTime < v.buffered.start(0)) v.currentTime = Math.max(v.buffered.start(0), end - 0.15);
      // Keep the buffer bounded.
      const start = v.buffered.start(0);
      if (v.currentTime - start > 30) sb.remove(start, v.currentTime - 10);
    }
  }

  close() {
    this.closed = true;
    this.ws && this.ws.close();
    this.video.removeAttribute('src');
    this.video.load();
  }
}

// ---- canvas overlay for raw mode ---------------------------------------------
// Same format as the local window: 45s, 12m, 1h05m.
function shortDur(s) {
  s = Math.max(0, Math.floor(s));
  if (s < 60) return `${s}s`;
  if (s < 3600) return `${Math.floor(s / 60)}m`;
  return `${Math.floor(s / 3600)}h${String(Math.floor(s / 60) % 60).padStart(2, '0')}m`;
}

function contentRect(video, canvas) {
  // The video is letterboxed (object-fit: contain) inside the canvas box.
  const W = canvas.width, H = canvas.height;
  const vw = video.videoWidth || 16, vh = video.videoHeight || 9;
  const s = Math.min(W / vw, H / vh);
  return { x: (W - vw * s) / 2, y: (H - vh * s) / 2, w: vw * s, h: vh * s };
}

function drawOverlay(canvas, video, scene, showBoxes) {
  const dpr = window.devicePixelRatio || 1;
  const cw = Math.round(canvas.clientWidth * dpr), ch = Math.round(canvas.clientHeight * dpr);
  if (canvas.width !== cw || canvas.height !== ch) { canvas.width = cw; canvas.height = ch; }
  const g = canvas.getContext('2d');
  g.clearRect(0, 0, cw, ch);
  if (!scene) return;
  const r = contentRect(video, canvas);
  const X = (x) => r.x + x * r.w, Y = (y) => r.y + y * r.h;
  const font = Math.max(11, Math.round(r.w / 90));
  g.font = `600 ${font}px system-ui, sans-serif`;
  g.lineJoin = 'round';

  const poly = (pts) => { g.beginPath(); pts.forEach(([x, y], i) => (i ? g.lineTo(X(x), Y(y)) : g.moveTo(X(x), Y(y)))); g.closePath(); };
  g.lineWidth = Math.max(1, dpr);
  g.strokeStyle = 'rgba(160,160,160,.7)';
  for (const p of scene.ignore || []) { poly(p); g.stroke(); }
  g.strokeStyle = 'rgba(255,90,220,.7)';
  for (const p of scene.staff_zones || []) { poly(p); g.stroke(); }

  const age = scene.age + (performance.now() - scene.received) / 1000;
  // Outlines and boxes first, then labels, so nothing crosses a label.
  g.lineWidth = 2.5 * dpr;
  const flash = Math.floor(performance.now() / 500) % 2 === 0;
  for (const t of scene.tables) {
    const [cr, cg, cb] = STATE_RGB[t.state] || [200, 200, 200];
    g.strokeStyle = `rgb(${cr},${cg},${cb})`;
    poly(t.poly); g.stroke();
    if (t.alerts_unacked && flash) {  // unacknowledged alert: flashing red border
      g.save(); g.lineWidth = 6 * dpr; g.strokeStyle = 'rgba(255,40,40,.9)'; poly(t.poly); g.stroke(); g.restore();
    }
  }
  // Person boxes, also below the labels.
  if (showBoxes && scene.tracks) {
    const dt = Math.min(age, 0.5);
    g.lineWidth = 1.5 * dpr;
    for (const [, x, y, w, h, vx, vy, staff] of scene.tracks) {
      g.strokeStyle = staff ? 'rgb(255,90,220)' : 'rgb(80,170,255)';
      g.strokeRect(X(x + vx * dt), Y(y + vy * dt), w * r.w, h * r.h);
    }
  }
  for (const t of scene.tables) {
    const [cr, cg, cb] = STATE_RGB[t.state] || [200, 200, 200];
    let label = `${t.name} · ${STATES[t.state] || t.state}`;
    if (t.state === 'occupied' || t.state === 'vacating') {
      label = `${t.name} · ${countText(t)} ppl · ${hms(t.dwell + age)}`;
      if (t.since_staff !== null) label += ` · staff ${shortDur(t.since_staff + age)}`;
      if (t.state === 'vacating') label += ' · away';
    }
    const xs = t.poly.map((p) => p[0]), ys = t.poly.map((p) => p[1]);
    let lx = X(Math.min(...xs)), ly = Y(Math.min(...ys)) - 6;
    const tw = g.measureText(label).width;
    lx = Math.min(Math.max(lx, r.x + 3), r.x + r.w - tw - 9);
    ly = Math.max(ly, r.y + font + 6);
    // Darkened state colour so white text stays readable on light states.
    g.fillStyle = `rgba(${cr * 0.6 | 0},${cg * 0.6 | 0},${cb * 0.6 | 0},.85)`;
    g.fillRect(lx - 3, ly - font - 2, tw + 6, font + 7);
    g.fillStyle = '#fff';
    g.fillText(label, lx, ly);
  }
}

// ---- tiles ------------------------------------------------------------------
const grid = document.getElementById('grid');
const select = document.getElementById('camera');
const modeMjpeg = document.getElementById('mode-mjpeg');
const modeRaw = document.getElementById('mode-raw');
const boxes = document.getElementById('boxes');
const boxesWrap = document.getElementById('boxes-wrap');
const heatSel = document.getElementById('heat');
const heatWin = document.getElementById('heat-window');
heatSel.value = prefs.get('heat', '');
heatWin.value = prefs.get('heatWindow', 'hour');

// Heatmap layer: a transparent PNG from the server, refreshed every 10 s.
function refreshHeat() {
  heatWin.classList.toggle('hidden', !heatSel.value);
  for (const t of tiles.values()) {
    t.heat.classList.toggle('hidden', !heatSel.value);
    if (heatSel.value)
      t.heat.src = `/api/heatmap/${encodeURIComponent(t.cam.id)}?group=${heatSel.value}&window=${heatWin.value}&t=${Date.now()}`;
  }
}
heatSel.addEventListener('change', () => { prefs.set('heat', heatSel.value); refreshHeat(); });
heatWin.addEventListener('change', () => { prefs.set('heatWindow', heatWin.value); refreshHeat(); });
setInterval(refreshHeat, 10000);

let cameras = [];
let tiles = new Map();   // camera id -> tile state
let feed = null;
let mode = prefs.get('mode', 'mjpeg');
let selected = prefs.get('camera', '*');
boxes.checked = prefs.get('boxes', true);

function makeTile(cam) {
  const status = el('span', { class: `chip ${cam.live ? 'live-dot' : 'down-dot'}` }, cam.live ? 'live' : cam.status);
  const media = el('div', { class: 'media' });
  const msg = el('div', { class: 'msg hidden' });
  const foot = el('div', { class: 'tile-foot' }, el('span', { class: 'muted' }, 'waiting for analysis…'));
  const node = el('section', { class: 'tile card' },
    el('div', { class: 'tile-head' }, el('span', { class: 'name' }, cam.name), status,
      el('span', { class: 'spacer' }), el('span', { class: 'muted num' }, cam.width ? `${cam.width}×${cam.height} ${cam.codec}` : '')),
    media, foot);
  const heat = el('img', { class: 'heat hidden', alt: '' });
  const t = { cam, node, media, msg, foot, heat, scene: null, player: null, img: null, video: null, canvas: null, mode: null };
  media.append(heat, msg);
  return t;
}

function setMessage(t, text) {
  t.msg.textContent = text;
  t.msg.classList.toggle('hidden', !text);
}

function stopMedia(t) {
  if (t.player) t.player.close();
  if (t.img) t.img.src = '';
  for (const n of [t.img, t.video, t.canvas]) n && n.remove();
  Object.assign(t, { player: null, img: null, video: null, canvas: null });
}

function startMjpeg(t, why = '') {
  stopMedia(t);
  t.mode = 'mjpeg';
  t.img = el('img', { alt: `${t.cam.name} live view`, src: `/mjpeg/${encodeURIComponent(t.cam.id)}` });
  t.img.addEventListener('error', () => setTimeout(() => { if (t.img) t.img.src = `/mjpeg/${encodeURIComponent(t.cam.id)}?r=${Date.now()}`; }, 2000));
  t.media.prepend(t.img);
  setMessage(t, why ? `MJPEG: ${why}` : '');
}

function startRaw(t) {
  stopMedia(t);
  if (!t.cam.raw) { startMjpeg(t, `${t.cam.codec || 'this codec'} can't play in the browser`); return; }
  t.mode = 'raw';
  t.video = el('video', { muted: true, autoplay: true, playsinline: true });
  t.video.muted = true;
  t.canvas = el('canvas');
  t.media.prepend(t.video, t.canvas);
  t.player = new RawPlayer(t.video, t.cam.id, {
    onUnsupported: (why) => startMjpeg(t, why),
    onStatus: (s) => setMessage(t, s),
  });
  setMessage(t, 'connecting…');
}

function renderFoot(t) {
  const s = t.scene;
  if (!s) return;
  const busy = s.tables.filter((x) => x.state === 'occupied' || x.state === 'vacating').length;
  t.foot.replaceChildren(
    el('span', {}, el('b', { class: 'num' }, s.people), ' people'),
    el('span', {}, el('b', { class: 'num' }, s.staff), ' staff'),
    el('span', {}, el('b', { class: 'num' }, `${busy}/${s.tables.length}`), ' tables occupied'),
    el('span', { class: 'spacer' }),
    el('span', { class: 'muted' }, `${s.detector} / ${s.tracker} · ${s.fps} fps`));
}

function layout() {
  for (const t of tiles.values()) stopMedia(t);
  tiles = new Map();
  grid.replaceChildren();
  const shown = selected === '*' ? cameras : cameras.filter((c) => c.id === selected);
  grid.classList.toggle('single', shown.length === 1);
  for (const cam of shown) {
    const t = makeTile(cam);
    tiles.set(cam.id, t);
    grid.append(t.node);
    mode === 'raw' ? startRaw(t) : startMjpeg(t);
  }
  modeMjpeg.setAttribute('aria-pressed', String(mode === 'mjpeg'));
  modeRaw.setAttribute('aria-pressed', String(mode === 'raw'));
  boxesWrap.classList.toggle('hidden', mode !== 'raw');
  refreshHeat();
  const ids = shown.map((c) => c.id).join(',');
  const wantTracks = mode === 'raw' && boxes.checked;
  if (feed) feed.resubscribe(ids, wantTracks);
  else feed = sceneFeed(ids, wantTracks, (s) => {
    const t = tiles.get(s.camera);
    if (t) { t.scene = s; renderFoot(t); }
  });
}

function frame() {
  for (const t of tiles.values())
    if (t.mode === 'raw' && t.canvas && t.video) drawOverlay(t.canvas, t.video, t.scene, boxes.checked);
  requestAnimationFrame(frame);
}

modeMjpeg.addEventListener('click', () => { mode = 'mjpeg'; prefs.set('mode', mode); layout(); });
modeRaw.addEventListener('click', () => { mode = 'raw'; prefs.set('mode', mode); layout(); });
boxes.addEventListener('change', () => { prefs.set('boxes', boxes.checked); layout(); });
select.addEventListener('change', () => { selected = select.value; prefs.set('camera', selected); layout(); });

(async () => {
  await initPage('live');
  cameras = await api('/api/cameras');
  select.replaceChildren(
    el('option', { value: '*' }, `All cameras (${cameras.length})`),
    ...cameras.map((c) => el('option', { value: c.id }, c.name)));
  if (selected !== '*' && !cameras.some((c) => c.id === selected)) selected = '*';
  select.value = selected;
  layout();
  requestAnimationFrame(frame);
  // Refresh camera status chips now and then.
  setInterval(async () => {
    try {
      for (const c of await api('/api/cameras')) {
        const t = tiles.get(c.id);
        if (!t) continue;
        const chip = t.node.querySelector('.tile-head .chip');
        chip.className = `chip ${c.live ? 'live-dot' : 'down-dot'}`;
        chip.textContent = c.live ? 'live' : c.status;
      }
    } catch { /* ignore */ }
  }, 5000);
})();
