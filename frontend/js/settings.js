// Settings tab: board preferences (localStorage), Stockfish configuration and
// storage / limits details from /api/info.
import { post } from './api.js';
import { $, formatBytes, h, kvRow, setChildren, toast } from './dom.js';
import { prefs, resetPrefs, savePrefs } from './prefs.js';
import { appState } from './state.js';

const THEMES = ['green', 'brown', 'blue', 'slate'];
const COLOR_RE = /^#[0-9a-fA-F]{6}$/;

function safeColor(value, fallback) {
  return COLOR_RE.test(String(value || '')) ? String(value) : fallback;
}

export function applyBodyPrefs() {
  document.body.dataset.theme = THEMES.includes(prefs.theme) ? prefs.theme : 'green';
  document.body.dataset.pieces = prefs.pieceSet === 'outline' ? 'outline' : 'solid';
  document.body.dataset.customBoard = prefs.customColors ? '1' : '0';
  document.body.style.setProperty('--custom-light', safeColor(prefs.customLight, '#eef0d5'));
  document.body.style.setProperty('--custom-dark', safeColor(prefs.customDark, '#74975a'));
}

function syncControls() {
  const theme = $('pref-theme');
  const pieces = $('pref-pieces');
  theme.value = THEMES.includes(prefs.theme) ? prefs.theme : 'green';
  pieces.value = prefs.pieceSet === 'outline' ? 'outline' : 'solid';
  $('pref-custom').checked = !!prefs.customColors;
  $('pref-light').value = safeColor(prefs.customLight, '#eef0d5');
  $('pref-dark').value = safeColor(prefs.customDark, '#74975a');
  $('pref-coords').checked = prefs.showCoordinates !== false;
  $('pref-highlight').checked = prefs.highlightLegal !== false;
  $('pref-sound').checked = !!prefs.sound;
}

export function renderEngineDetail() {
  const box = $('engine-detail');
  const info = appState.info;
  if (!info) {
    setChildren(box, h('div', { class: 'muted small', text: 'Loading…' }));
    return;
  }
  const e = info.engine || {};
  setChildren(
    box,
    kvRow('Status', e.available
      ? h('span', { class: 'chip ok', text: 'Available' })
      : h('span', { class: 'chip bad', text: 'Not available' })),
    kvRow('Engine', e.name || '—'),
    kvRow('Path', e.path || '—'),
    kvRow('Environment', e.envVar || 'OPENKNIGHT_ENGINE'),
    kvRow('Last error', e.error || e.lastError || 'none'),
    kvRow('Role', e.note || 'Supplies legal moves, FEN progression and optional analysis.'),
  );
  const pathInput = $('engine-path');
  if (e.path && !pathInput.value) pathInput.value = e.path;
}

export function renderStorageDetail() {
  const box = $('storage-detail');
  const info = appState.info;
  if (!info) {
    setChildren(box, h('div', { class: 'muted small', text: 'Loading…' }));
    return;
  }
  const lim = info.limits || {};
  const cc = info.chesscom || {};
  setChildren(
    box,
    kvRow('Data folder', info.dataDir || '—'),
    kvRow('App root', info.rootDir || '—'),
    kvRow('Saved datasets', String(appState.datasets.length)),
    kvRow('Style models', String(appState.models.length)),
    kvRow('Checkpoints', String(appState.checkpoints.length)),
    kvRow('Chess.com API', cc.baseUrl || '—'),
    kvRow('Rate limiting', `min interval ${cc.minIntervalMs} ms, max ${cc.maxArchives} archives per fetch`),
    kvRow('Dataset limits', `${formatBytes(lim.maxDatasetBytes)} / ${lim.maxDatasetGames} games per file`),
    kvRow('Model limits', `${formatBytes(lim.maxModelBytes)} per .oknm; hidden size ≤ ${lim.maxHidden}`),
    kvRow('Checkpoint limits', `${formatBytes(lim.maxCheckpointBytes)} per .okck; up to ${lim.maxTrainingExamples} positions per run`),
    kvRow('Sample dataset', info.sample && info.sample.available
      ? `${info.sample.games} synthetic games (${info.sample.player}) at ${info.sample.path}`
      : 'not found'),
  );
}

export function refreshSettingsDetails() {
  renderEngineDetail();
  renderStorageDetail();
  syncControls();
}

export function initSettings() {
  applyBodyPrefs();
  syncControls();

  $('pref-theme').addEventListener('change', (e) => {
    prefs.theme = THEMES.includes(e.target.value) ? e.target.value : 'green';
    savePrefs();
    applyBodyPrefs();
  });
  $('pref-pieces').addEventListener('change', (e) => {
    prefs.pieceSet = e.target.value === 'outline' ? 'outline' : 'solid';
    savePrefs();
    applyBodyPrefs();
  });
  $('pref-custom').addEventListener('change', (e) => {
    prefs.customColors = e.target.checked;
    savePrefs();
    applyBodyPrefs();
  });
  $('pref-light').addEventListener('input', (e) => {
    prefs.customLight = safeColor(e.target.value, '#eef0d5');
    savePrefs();
    applyBodyPrefs();
  });
  $('pref-dark').addEventListener('input', (e) => {
    prefs.customDark = safeColor(e.target.value, '#74975a');
    savePrefs();
    applyBodyPrefs();
  });
  $('pref-coords').addEventListener('change', (e) => { prefs.showCoordinates = e.target.checked; savePrefs(); });
  $('pref-highlight').addEventListener('change', (e) => { prefs.highlightLegal = e.target.checked; savePrefs(); });
  $('pref-sound').addEventListener('change', (e) => { prefs.sound = e.target.checked; savePrefs(); });
  $('pref-reset').addEventListener('click', () => {
    resetPrefs();
    applyBodyPrefs();
    syncControls();
    toast('Interface preferences reset to defaults.', 'ok');
  });

  $('engine-form').addEventListener('submit', async (e) => {
    e.preventDefault();
    const msg = $('engine-config-msg');
    const path = $('engine-path').value.trim();
    msg.className = 'inline-status';
    if (!path) {
      msg.textContent = 'Enter the path to a Stockfish executable.';
      msg.classList.add('error');
      return;
    }
    msg.textContent = 'Starting engine…';
    try {
      const res = await post('/api/engine/configure', { path });
      msg.textContent = res.message || 'Engine configured.';
      msg.classList.add('ok');
      toast(res.message || 'Engine configured.', 'ok');
      window.dispatchEvent(new CustomEvent('ok:engine-changed'));
    } catch (err) {
      msg.textContent = err.message;
      msg.classList.add('error');
      toast(err.message, 'error');
    }
  });

  window.addEventListener('ok:engine-changed', () => {
    refreshSettingsDetails();
  });
  refreshSettingsDetails();
}
