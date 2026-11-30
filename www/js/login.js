// SPDX-License-Identifier: BSD-2-Clause
import { post } from './common.js';

const form = document.getElementById('form');
const error = document.getElementById('error');
const submit = document.getElementById('submit');

form.addEventListener('submit', async (e) => {
  e.preventDefault();
  error.textContent = '';
  submit.disabled = true;
  const body = new URLSearchParams({
    user: document.getElementById('user').value,
    pass: document.getElementById('pass').value,
  }).toString();
  try {
    const r = await post('/api/login', body);
    if (r.ok) {
      location.href = '/';
      return;
    }
    error.textContent = r.data.error || `Sign-in failed (HTTP ${r.status})`;
  } catch {
    error.textContent = 'Cannot reach the server';
  }
  submit.disabled = false;
});
