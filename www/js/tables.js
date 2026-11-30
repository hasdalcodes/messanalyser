// SPDX-License-Identifier: BSD-2-Clause
// Tables board: every table across all cameras, live.
import { el, initPage, post, prefs, sceneFeed, stateChip, hms, dur, STATES, ALERT_LABELS, ALERT_BITS, countText } from './common.js';

const board = document.getElementById('board');
const summary = document.getElementById('summary');
const empty = document.getElementById('empty');
const sort = document.getElementById('sort');
sort.value = prefs.get('tables.sort', 'status');

const scenes = new Map();  // camera id -> latest scene message
let me = { role: 'viewer' };

const ORDER = { occupied: 0, vacating: 1, arriving: 2, needs_cleaning: 3, free: 4 };

function rows() {
  const now = performance.now();
  const out = [];
  for (const s of scenes.values()) {
    const age = s.age + (now - s.received) / 1000;
    for (const t of s.tables) {
      const seated = t.state === 'occupied' || t.state === 'vacating';
      out.push({
        ...t, camera: s.camera, camName: s.name,
        dwell: seated ? t.dwell + age : 0,
        since_staff: seated && t.since_staff !== null ? t.since_staff + age : null,
      });
    }
  }
  const by = sort.value;
  out.sort((a, b) => {
    if (by === 'name') return a.name.localeCompare(b.name, undefined, { numeric: true });
    if (by === 'wait') return (b.since_staff ?? -1) - (a.since_staff ?? -1);
    return (ORDER[a.state] - ORDER[b.state]) || (b.dwell - a.dwell);
  });
  return out;
}

async function reset(t) {
  if (!confirm(`End the current session at ${t.name} (${t.camName})?`)) return;
  const r = await post(`/api/tables/${encodeURIComponent(t.camera)}/${encodeURIComponent(t.id)}/reset`);
  if (!r.ok) alert(r.data.error || `Reset failed (HTTP ${r.status})`);
}

function render() {
  const list = rows();
  empty.classList.toggle('hidden', list.length > 0 || scenes.size === 0);
  const counts = {};
  for (const t of list) counts[t.state] = (counts[t.state] || 0) + 1;
  summary.replaceChildren(...Object.keys(STATES).filter((s) => counts[s]).map((s) =>
    el('span', { class: `chip st-${s}` }, `${counts[s]} ${STATES[s].toLowerCase()}`)));

  board.replaceChildren(...list.map((t) => {
    const seated = t.state === 'occupied' || t.state === 'vacating';
    const alerts = Object.keys(ALERT_BITS).filter((k) => t.alerts & ALERT_BITS[k]);
    return el('article', { class: `tcard card st-${t.state}${t.alerts_unacked ? ' alerting' : ''}` },
      el('div', { class: 'top' },
        el('div', {}, el('div', { class: 'tname' }, t.name),
          el('div', { class: 'cam' }, t.camName,
            t.zoom ? el('span', { class: 'chip zoom-chip', title: 'Zoom pass on: extra CNN look at a close-up of this table' }, 'zoom') : null)),
        stateChip(t.state)),
      alerts.length ? el('div', { class: 'alert-list' }, alerts.map((k) => el('span', { class: 'chip alert-chip' }, ALERT_LABELS[k]))) : null,
      el('dl', { class: 'facts' },
        el('dt', {}, 'Guests'), el('dd', { class: 'num big', title: [t.seats ? `capped at ${t.seats} seats` : '', t.dropping ? `may drop to ${t.dropping}: a guest has not been seen for a few seconds` : ''].filter(Boolean).join('; ') }, seated ? countText(t) : t.state === 'arriving' ? countText(t, true) : '—'),
        el('dt', {}, 'Seated for'), el('dd', { class: 'num' }, seated ? hms(t.dwell) : '—'),
        el('dt', {}, 'Since staff'), el('dd', { class: 'num' }, seated ? dur(t.since_staff ?? t.dwell) : '—'),
        t.seats ? el('dt', {}, 'Seats') : null, t.seats ? el('dd', { class: 'num' }, String(t.seats)) : null),
      me.role === 'operator' && seated
        ? el('div', {}, el('button', { class: 'btn small danger', onclick: () => reset(t) }, 'Reset session'))
        : null);
  }));
}

sort.addEventListener('change', () => { prefs.set('tables.sort', sort.value); render(); });

(async () => {
  me = await initPage('tables');
  sceneFeed('*', false, (s) => { scenes.set(s.camera, s); });
  setInterval(render, 1000);  // timers tick locally between updates
  render();
})();
