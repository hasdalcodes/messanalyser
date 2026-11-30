// SPDX-License-Identifier: BSD-2-Clause
// Event log: filterable, paged history from SQLite with snapshot thumbnails.
import { api, el, initPage, isoDay, clock, dur } from './common.js';

const PAGE = 50;
const LABELS = {
  arrived: 'Arrived', left: 'Left', staff_visit: 'Staff visit', count_changed: 'Count changed',
  cleaned: 'Cleaned', reset: 'Reset', startup: 'Started', shutdown: 'Stopped',
  reference_captured: 'Reference captured',
  alert_raised: 'Alert', alert_cleared: 'Alert cleared', alert_ack: 'Alert acknowledged',
};

const $ = (id) => document.getElementById(id);
const day = $('day'), camera = $('camera'), type = $('type'), table = $('table');
const tbody = $('rows'), range = $('range'), prev = $('prev'), next = $('next');
let offset = 0;
const camNames = new Map();

function valueText(r) {
  if (r.type === 'left') return `stayed ${dur(r.value)}`;
  if (r.type === 'staff_visit') return `waited ${dur(r.value)}${r.detail === 'first' ? ' (first)' : ''}`;
  if (r.type === 'cleaned') return `after ${dur(r.value)}`;
  if (r.type === 'alert_raised' || r.type === 'alert_ack') return r.detail.replace(/^[a-z_]+: /, '');
  if (r.type === 'alert_cleared') return `${r.detail.replace(/_/g, ' ')} after ${dur(r.value)}`;
  return '';
}

async function load() {
  const start = new Date(`${day.value}T00:00:00`).getTime();
  const q = new URLSearchParams({
    from: start, to: start + 86400000, limit: PAGE, offset,
    camera: camera.value, type: type.value, table: table.value.trim(),
  });
  const data = await api(`/api/events?${q}`);
  tbody.replaceChildren(...data.rows.map((r) => el('tr', {},
    el('td', { class: 'num' }, clock(r.ts)),
    el('td', {}, camNames.get(r.camera) || r.camera || '—'),
    el('td', {}, r.table || '—'),
    el('td', {}, LABELS[r.type] || r.type),
    el('td', { class: 'r num' }, r.count || ''),
    el('td', { class: 'r num' }, valueText(r)),
    el('td', {}, r.snapshot
      ? el('a', { href: r.snapshot, target: '_blank', rel: 'noopener' },
        el('img', { class: 'thumb', src: r.snapshot, loading: 'lazy', alt: `${r.table} ${r.type} snapshot` }))
      : ''))));
  if (!data.rows.length)
    tbody.append(el('tr', {}, el('td', { colspan: 7, class: 'muted' }, 'No events for this selection.')));
  range.textContent = data.total ? `${offset + 1}–${offset + data.rows.length} of ${data.total}` : '';
  prev.disabled = offset === 0;
  next.disabled = offset + PAGE >= data.total;
}

const reload = () => { offset = 0; load(); };
for (const c of [day, camera, type]) c.addEventListener('change', reload);
let typing;
table.addEventListener('input', () => { clearTimeout(typing); typing = setTimeout(reload, 300); });
prev.addEventListener('click', () => { offset = Math.max(0, offset - PAGE); load(); });
next.addEventListener('click', () => { offset += PAGE; load(); });

(async () => {
  await initPage('events');
  day.value = isoDay();
  for (const c of await api('/api/cameras')) {
    camNames.set(c.id, c.name);
    camera.append(el('option', { value: c.id }, c.name));
  }
  load();
  setInterval(() => { if (offset === 0 && day.value === isoDay()) load(); }, 15000);
})();
