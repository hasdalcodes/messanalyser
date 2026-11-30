// SPDX-License-Identifier: BSD-2-Clause
// Daily statistics with hand-written SVG charts (single series: no legend;
// hairline grid; 4px rounded data-ends; hover tooltips; table views).
import { api, el, initPage, isoDay, dur } from './common.js';

const NS = 'http://www.w3.org/2000/svg';
const $ = (id) => document.getElementById(id);
const day = $('day');

function svg(tag, attrs = {}, ...kids) {
  const e = document.createElementNS(NS, tag);
  for (const [k, v] of Object.entries(attrs)) if (v !== null && v !== undefined) e.setAttribute(k, v);
  e.append(...kids);
  return e;
}

// Bar with a 4px rounded data-end and a square baseline end.
function barPath(x, y, w, h, horizontal) {
  const r = Math.min(4, horizontal ? h / 2 : w / 2, horizontal ? w : h);
  if (w <= 0 || h <= 0) return '';
  if (horizontal) // grows right from x
    return `M${x},${y}H${x + w - r}Q${x + w},${y} ${x + w},${y + r}V${y + h - r}Q${x + w},${y + h} ${x + w - r},${y + h}H${x}Z`;
  // grows up from y + h
  return `M${x},${y + h}V${y + r}Q${x},${y} ${x + r},${y}H${x + w - r}Q${x + w},${y} ${x + w},${y + r}V${y + h}Z`;
}

function tooltip(host) {
  const tip = el('div', { class: 'tooltip hidden' });
  host.append(tip);
  return {
    show(html, evt) {
      tip.replaceChildren(...html);
      tip.classList.remove('hidden');
      const r = host.getBoundingClientRect();
      let x = evt.clientX - r.left + 12, y = evt.clientY - r.top - 36;
      x = Math.min(x, r.width - tip.offsetWidth - 4);
      tip.style.left = `${Math.max(0, x)}px`;
      tip.style.top = `${Math.max(0, y)}px`;
    },
    hide() { tip.classList.add('hidden'); },
  };
}

const pct = (v) => `${Math.round(v * 100)}%`;

function occupancyChart(host, occ) {
  host.replaceChildren();
  // Real pixel width so text and bars keep their specified sizes.
  const W = Math.max(320, host.clientWidth || 720), H = 220, L = 40, R = 8, T = 10, B = 26;
  const pw = W - L - R, ph = H - T - B;
  const slot = pw / 24, bw = Math.min(24, slot - 2);
  const s = svg('svg', { viewBox: `0 0 ${W} ${H}`, width: W, height: H, role: 'img', 'aria-label': 'Occupancy by hour' });
  for (const v of [0, 0.25, 0.5, 0.75, 1]) {
    const y = T + ph * (1 - v);
    s.append(svg(v === 0 ? 'line' : 'line', { class: v === 0 ? 'baseline' : 'grid-line', x1: L, x2: W - R, y1: y, y2: y }));
    s.append(svg('text', { class: 'tick', x: L - 6, y: y + 4, 'text-anchor': 'end' }, pct(v)));
  }
  const tip = tooltip(host);
  occ.forEach((v, h) => {
    const x = L + h * slot + (slot - bw) / 2;
    if (h % 3 === 0)
      s.append(svg('text', { class: 'tick', x: L + h * slot + slot / 2, y: H - 8, 'text-anchor': 'middle' }, `${String(h).padStart(2, '0')}:00`));
    const hit = svg('rect', { class: 'hit', x: L + h * slot, y: T, width: slot, height: ph });
    const label = `${String(h).padStart(2, '0')}:00–${String(h + 1).padStart(2, '0')}:00`;
    hit.addEventListener('mousemove', (e) => tip.show([el('b', {}, label), el('br'),
      v === null ? 'no data' : `${pct(v)} of tables occupied`], e));
    hit.addEventListener('mouseleave', () => tip.hide());
    s.append(hit);
    if (v !== null && v > 0) {
      const bh = Math.max(1, ph * Math.min(1, v));
      s.append(svg('path', { class: 'bar', d: barPath(x, T + ph - bh, bw, bh, false) }));
    }
  });
  host.prepend(s);
}

function turnsChart(host, tables) {
  host.replaceChildren();
  const rows = [...tables].sort((a, b) => b.turns - a.turns);
  if (!rows.length) { host.append(el('p', { class: 'muted' }, 'No parties seated on this day.')); return; }
  const rowH = 30, L = 150, R = 40, T = 4;
  const W = Math.max(320, host.clientWidth || 720), H = T + rows.length * rowH + 4;
  const max = Math.max(1, ...rows.map((r) => r.turns));
  const pw = W - L - R;
  const s = svg('svg', { viewBox: `0 0 ${W} ${H}`, width: W, height: H, role: 'img', 'aria-label': 'Parties seated per table' });
  s.append(svg('line', { class: 'baseline', x1: L, x2: L, y1: T, y2: H - 4 }));
  const tip = tooltip(host);
  rows.forEach((r, i) => {
    const y = T + i * rowH, bh = Math.min(24, rowH - 8), by = y + (rowH - bh) / 2;
    const w = pw * r.turns / max;
    const name = `${r.table} · ${r.camera}`;
    s.append(svg('text', { class: 'tick', x: L - 8, y: by + bh / 2 + 4, 'text-anchor': 'end' }, name));
    s.append(svg('path', { class: 'bar', d: barPath(L, by, Math.max(w, 0), bh, true) }));
    s.append(svg('text', { class: 'value num', x: L + w + 6, y: by + bh / 2 + 4 }, String(r.turns)));
    const hit = svg('rect', { class: 'hit', x: 0, y, width: W, height: rowH });
    hit.addEventListener('mousemove', (e) => tip.show([el('b', {}, name), el('br'),
      `${r.turns} parties · avg stay ${dur(r.left ? r.avg_dwell : null)}`], e));
    hit.addEventListener('mouseleave', () => tip.hide());
    s.append(hit);
  });
  host.prepend(s);
}

function perTable(host, tables) {
  const rows = [...tables].sort((a, b) => a.camera.localeCompare(b.camera) || a.table.localeCompare(b.table, undefined, { numeric: true }));
  host.replaceChildren(el('table', { class: 'data' },
    el('thead', {}, el('tr', {},
      el('th', {}, 'Table'), el('th', {}, 'Camera'), el('th', { class: 'r' }, 'Parties'),
      el('th', { class: 'r' }, 'Avg stay'), el('th', { class: 'r' }, 'Largest party'),
      el('th', { class: 'r' }, 'Avg wait for staff'))),
    el('tbody', {}, rows.length ? rows.map((r) => el('tr', {},
      el('td', {}, r.table), el('td', {}, r.camera),
      el('td', { class: 'r num' }, r.turns),
      el('td', { class: 'r num' }, r.left ? dur(r.avg_dwell) : '—'),
      el('td', { class: 'r num' }, r.max_party || '—'),
      el('td', { class: 'r num' }, r.waits ? dur(r.avg_first_wait) : '—')))
      : el('tr', {}, el('td', { colspan: 6, class: 'muted' }, 'No data for this day.')))));
}

function occTable(host, occ) {
  host.replaceChildren(el('table', { class: 'data' },
    el('thead', {}, el('tr', {}, el('th', {}, 'Hour'), el('th', { class: 'r' }, 'Tables occupied'))),
    el('tbody', {}, occ.map((v, h) => el('tr', {},
      el('td', { class: 'num' }, `${String(h).padStart(2, '0')}:00`),
      el('td', { class: 'r num' }, v === null ? '—' : pct(v)))))));
}

async function load() {
  const d = await api(`/api/stats?day=${day.value}`);
  $('k-turns').textContent = d.turns;
  $('k-dwell').textContent = d.avg_dwell ? dur(d.avg_dwell) : '—';
  $('k-wait').textContent = d.avg_first_wait ? dur(d.avg_first_wait) : '—';
  let peak = -1;
  d.occupancy.forEach((v, h) => { if (v !== null && v > 0 && (peak < 0 || v > d.occupancy[peak])) peak = h; });
  $('k-peak').textContent = peak < 0 ? '—' : `${String(peak).padStart(2, '0')}:00`;
  $('k-peak-sub').textContent = peak < 0 ? 'share of tables occupied' : `${pct(d.occupancy[peak])} of tables occupied`;
  last = d;
  occupancyChart($('occ'), d.occupancy);
  occTable($('occ-tab'), d.occupancy);
  turnsChart($('turns'), d.tables);
  perTable($('tables'), d.tables);
  heatmaps();
}

let last = null;
let resizeTimer;
window.addEventListener('resize', () => {
  clearTimeout(resizeTimer);
  resizeTimer = setTimeout(() => {
    if (!last) return;
    occupancyChart($('occ'), last.occupancy);
    turnsChart($('turns'), last.tables);
  }, 150);
});

function shift(n) {
  const t = new Date(`${day.value}T12:00:00`);
  t.setDate(t.getDate() + n);
  day.value = isoDay(t);
  load();
}

$('prev').addEventListener('click', () => shift(-1));
$('next').addEventListener('click', () => shift(1));
day.addEventListener('change', load);
$('occ-table').addEventListener('change', (e) => {
  $('occ').classList.toggle('hidden', e.target.checked);
  $('occ-tab').classList.toggle('hidden', !e.target.checked);
});

(async () => {
  await initPage('stats');
  day.value = isoDay();
  load();
})();

// Per-camera heatmaps of the selected day (server-composited JPEGs).
let cameras = [];
const heatGroup = $('heat-group');
heatGroup.addEventListener('change', heatmaps);
async function heatmaps() {
  if (!cameras.length) cameras = await api('/api/cameras');
  const q = (c) => `/api/heatmap/${encodeURIComponent(c.id)}?group=${heatGroup.value}&window=today&day=${day.value}&background=1&t=${Date.now()}`;
  $('heatmaps').replaceChildren(...cameras.map((c) => el('figure', {},
    el('img', { src: q(c), alt: `${c.name}: where ${heatGroup.value} spent time on ${day.value}`, loading: 'lazy' }),
    el('figcaption', {}, c.name))));
}
