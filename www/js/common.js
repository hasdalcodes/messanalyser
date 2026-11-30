// SPDX-License-Identifier: BSD-2-Clause
// Shared helpers for all dashboard pages (ES module, no dependencies).

const HDR = { 'X-Requested-With': 'messanalyser' };

export async function api(path) {
  const r = await fetch(path, { credentials: 'same-origin', headers: HDR });
  if (r.status === 401) {
    location.href = '/login.html';
    throw new Error('login required');
  }
  if (!r.ok) throw new Error(`${path}: HTTP ${r.status}`);
  return r.json();
}

export async function post(path, body = '') {
  const r = await fetch(path, {
    method: 'POST',
    credentials: 'same-origin',
    headers: { ...HDR, 'Content-Type': 'application/x-www-form-urlencoded' },
    body,
  });
  let data = {};
  try { data = await r.json(); } catch { /* empty body */ }
  if (r.status === 401 && path !== '/api/login') location.href = '/login.html';
  return { ok: r.ok, status: r.status, data };
}

// el('div', {class: 'x', onclick: fn}, child, 'text', ...)
export function el(tag, attrs = {}, ...children) {
  const e = document.createElement(tag);
  for (const [k, v] of Object.entries(attrs || {})) {
    if (v === undefined || v === null || v === false) continue;
    if (k.startsWith('on') && typeof v === 'function') e.addEventListener(k.slice(2), v);
    else if (k === 'class') e.className = v;
    else if (k === 'text') e.textContent = v;
    else e.setAttribute(k, v === true ? '' : v);
  }
  for (const c of children.flat()) {
    if (c === null || c === undefined || c === false) continue;
    e.append(c instanceof Node ? c : document.createTextNode(String(c)));
  }
  return e;
}

export const STATES = {
  free: 'Free',
  arriving: 'Arriving',
  occupied: 'Occupied',
  vacating: 'Away',
  needs_cleaning: 'Needs cleaning',
};

export function stateChip(state) {
  return el('span', { class: `chip st-${state}` }, STATES[state] || state);
}

export function hms(s) {
  s = Math.max(0, Math.floor(s));
  const h = Math.floor(s / 3600), m = Math.floor(s / 60) % 60, x = s % 60;
  return `${String(h).padStart(2, '0')}:${String(m).padStart(2, '0')}:${String(x).padStart(2, '0')}`;
}

export function dur(s) {
  if (s === null || s === undefined || !isFinite(s)) return '—';
  s = Math.max(0, Math.round(s));
  if (s < 60) return `${s}s`;
  if (s < 3600) return `${Math.floor(s / 60)}m ${String(s % 60).padStart(2, '0')}s`;
  return `${Math.floor(s / 3600)}h ${String(Math.floor(s / 60) % 60).padStart(2, '0')}m`;
}

export function clock(ms) {
  return new Date(ms).toLocaleTimeString([], { hour: '2-digit', minute: '2-digit', second: '2-digit' });
}

export function isoDay(d = new Date()) {
  const p = (n) => String(n).padStart(2, '0');
  return `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())}`;
}

// localStorage is a convenience only; it may be unavailable.
export const prefs = {
  get(k, d) { try { const v = localStorage.getItem('ma.' + k); return v === null ? d : JSON.parse(v); } catch { return d; } },
  set(k, v) { try { localStorage.setItem('ma.' + k, JSON.stringify(v)); } catch { /* ignore */ } },
};

// Header: brand, navigation, user + role, logout. Returns {user, role}.
export async function initPage(active) {
  const me = await api('/api/me');
  const nav = [
    ['live', '/', 'Live'],
    ['tables', '/tables.html', 'Tables'],
    ['events', '/events.html', 'Events'],
    ['stats', '/stats.html', 'Stats'],
  ];
  const header = el('header', { class: 'topbar' },
    el('div', { class: 'brand' }, el('img', { src: '/favicon.svg', alt: '' }), el('span', {}, 'messanalyser')),
    el('nav', { class: 'nav' }, nav.map(([id, href, label]) =>
      el('a', { href, 'aria-current': id === active ? 'page' : null }, label))),
    el('div', { class: 'spacer' }),
    el('div', { class: 'user' },
      el('span', { class: 'name' }, me.user),
      el('span', { class: 'role' }, me.role),
      el('button', {
        class: 'btn small', onclick: async () => { await post('/api/logout'); location.href = '/login.html'; },
      }, 'Log out')));
  document.body.prepend(header);
  startAlertBanner(header, me);
  return me;
}

export const ALERT_LABELS = {
  waiting_for_staff: 'Waiting for staff',
  needs_cleaning: 'Needs cleaning',
  long_stay: 'Long stay',
  camera_offline: 'Camera offline',
};
// Bit values in a table's `alerts` / `alerts_unacked` mask.
export const ALERT_BITS = { waiting_for_staff: 1, needs_cleaning: 2, long_stay: 4, camera_offline: 8 };

// Alert banner under the header on every page; operators can acknowledge.
function startAlertBanner(header, me) {
  const bar = el('div', { class: 'alerts hidden', role: 'status', 'aria-live': 'polite' });
  header.after(bar);
  const render = (list) => {
    const open = list.filter((a) => !a.acked);
    bar.classList.toggle('hidden', list.length === 0);
    bar.classList.toggle('quiet', open.length === 0);
    bar.replaceChildren(
      el('strong', {}, open.length ? `${open.length} alert${open.length > 1 ? 's' : ''}` : 'Alerts acknowledged'),
      el('ul', {}, list.map((a) => el('li', { class: a.acked ? 'acked' : '' },
        el('span', { class: 'chip alert-chip' }, ALERT_LABELS[a.type] || a.type),
        el('span', {}, `${a.message}`),
        el('span', { class: 'muted' }, a.table ? ` · ${a.camera_name} · since ${clock(a.raised)}` : ` · since ${clock(a.raised)}`),
        a.acked
          ? el('span', { class: 'muted' }, ` · acknowledged by ${a.acked_by}`)
          : me.role === 'operator'
            ? el('button', {
              class: 'btn small', onclick: async () => {
                const r = await post(`/api/alerts/${a.id}/ack`);
                if (r.ok) poll();
              },
            }, 'Acknowledge')
            : null))));
  };
  const poll = async () => {
    try { render(await api('/api/alerts')); } catch { /* ignore */ }
  };
  poll();
  setInterval(poll, 3000);
}

// Live scene feed over WebSocket ("ma-meta"), reconnecting with backoff.
export function sceneFeed(cams, tracks, onScene, onStatus = () => {}) {
  let ws, delay = 1000, closed = false;
  const connect = () => {
    ws = new WebSocket(`wss://${location.host}/ws`, 'ma-meta');
    ws.onopen = () => {
      delay = 1000;
      onStatus(true);
      ws.send(`cams=${encodeURIComponent(cams)}&tracks=${tracks ? 1 : 0}`);
    };
    ws.onmessage = (e) => {
      try {
        const m = JSON.parse(e.data);
        if (m.type === 'scene') { m.received = performance.now(); onScene(m); }
      } catch { /* ignore */ }
    };
    ws.onclose = () => {
      onStatus(false);
      if (!closed) setTimeout(connect, delay = Math.min(delay * 2, 15000));
    };
  };
  connect();
  return {
    close() { closed = true; ws && ws.close(); },
    resubscribe(c, t) { cams = c; tracks = t; if (ws && ws.readyState === 1) ws.send(`cams=${encodeURIComponent(c)}&tracks=${t ? 1 : 0}`); },
  };
}

// Guest count; "+" marks a count capped at the table's seats, "(3?)" a lower
// count that is waiting out count_drop_s.
export function countText(t, raw = false) {
  let n = raw ? t.raw : t.count;
  const over = raw ? t.seats > 0 && n > t.seats : t.over;
  if (t.seats > 0 && n > t.seats) n = t.seats;
  const hint = !raw && t.dropping > 0 ? ` (${t.dropping}?)` : '';
  return `${n}${over ? '+' : ''}${hint}`;
}
