// OpenKnight frontend entry point: tab navigation, boot sequence and wiring
// between the Play / Train & Data / Models & Stats / Settings modules.
import { get } from './api.js';
import { $, formatNumber, h, setChildren, toast } from './dom.js';
import { initModels, refreshModels, refreshStats } from './models.js';
import { initPlay, refreshPlayModels, syncPlayIdleState } from './play.js';
import { prefs, savePrefs } from './prefs.js';
import { initSettings, refreshSettingsDetails } from './settings.js';
import { appState, emit, on } from './state.js';
import {
  initTrain, refreshCheckpoints, refreshDatasets, refreshTrainSampleInfo, refreshTrainingHistory,
} from './train.js';

const TABS = ['play', 'train', 'models', 'settings'];

function selectTab(name, { save = true, focus = false } = {}) {
  if (!TABS.includes(name)) name = 'play';
  for (const tab of TABS) {
    const btn = $(`tab-${tab}`);
    const panel = $(`panel-${tab}`);
    const selected = tab === name;
    btn.setAttribute('aria-selected', selected ? 'true' : 'false');
    btn.tabIndex = selected ? 0 : -1;
    panel.hidden = !selected;
    if (selected && focus) btn.focus();
  }
  if (save && prefs.lastTab !== name) {
    prefs.lastTab = name;
    savePrefs();
  }
  if (name === 'train') {
    refreshDatasets();
    refreshCheckpoints();
    refreshTrainingHistory();
  } else if (name === 'models') {
    refreshModels();
    refreshStats();
  } else if (name === 'settings') {
    refreshSettingsDetails();
  } else if (name === 'play') {
    // Keep the model list and empty state in sync with the other tabs.
    refreshPlayModels();
  }
}

function initTabs() {
  for (const tab of TABS) {
    $(`tab-${tab}`).addEventListener('click', () => selectTab(tab));
  }
  const tablist = document.querySelector('[role="tablist"]');
  tablist.addEventListener('keydown', (e) => {
    const keys = ['ArrowLeft', 'ArrowRight', 'Home', 'End'];
    if (!keys.includes(e.key)) return;
    const current = TABS.findIndex((t) => $(`tab-${t}`).getAttribute('aria-selected') === 'true');
    let next = current;
    if (e.key === 'ArrowLeft') next = (current - 1 + TABS.length) % TABS.length;
    else if (e.key === 'ArrowRight') next = (current + 1) % TABS.length;
    else if (e.key === 'Home') next = 0;
    else if (e.key === 'End') next = TABS.length - 1;
    e.preventDefault();
    selectTab(TABS[next], { focus: true });
  });
  on('ok:switch-tab', (name) => {
    selectTab(name);
    window.scrollTo({ top: 0, behavior: 'smooth' });
  });
}

function updateEnginePill() {
  const pill = $('engine-pill');
  const info = appState.info;
  if (!info) {
    pill.textContent = 'Server offline';
    pill.className = 'pill bad';
    pill.title = 'Could not reach the OpenKnight server.';
    return;
  }
  const e = info.engine || {};
  if (e.available) {
    pill.textContent = 'Stockfish ready';
    pill.className = 'pill ok';
    pill.title = `${e.name || 'Stockfish'} at ${e.path || '?'} — supplies legal moves, FEN progression and optional analysis.`;
  } else {
    pill.textContent = 'Stockfish missing';
    pill.className = 'pill bad';
    pill.title = 'Stockfish is not available. Open Settings to configure its path. ' + (e.error || '');
  }
}

async function loadInfo() {
  try {
    appState.info = await get('/api/info');
    updateEnginePill();
    refreshSettingsDetails();
    refreshTrainSampleInfo();
    return true;
  } catch (err) {
    appState.info = null;
    updateEnginePill();
    toast(`Could not load server information: ${err.message}`, 'error', 8000);
    return false;
  }
}

async function refreshStatsSafe() {
  try { await refreshStats(); } catch { /* per-section error state handles it */ }
}

async function boot() {
  initSettings();
  initPlay();
  initModels();
  initTrain();
  initTabs();

  $('engine-pill').addEventListener('click', () => selectTab('settings'));
  window.addEventListener('ok:engine-changed', async () => {
    await loadInfo();
    // Refresh the model list and the Play placeholder / Start button state.
    emit('ok:models');
    syncPlayIdleState();
  });

  selectTab(TABS.includes(prefs.lastTab) ? prefs.lastTab : 'play', { save: false });

  const ok = await loadInfo();
  // Initial data lists; refreshModels emits ok:models, which makes the Play tab
  // refresh its model selector and auto-start a game when a model is available.
  refreshDatasets();
  refreshCheckpoints();
  refreshTrainingHistory();
  await refreshModels();
  if (!ok) {
    // Server unreachable: keep the UI in a clear error state.
    $('game-empty').hidden = false;
    $('game-loading').hidden = true;
    $('game-area').hidden = true;
    $('game-empty').querySelector('h2').textContent = 'Cannot reach the OpenKnight server';
    $('game-empty').querySelector('p').textContent = 'The backend did not answer /api/info. Start ./build/openknight-server and reload this page.';
  } else {
    // Reflect the right placeholder / Start button state without starting a
    // game or clock until the player explicitly asks for one.
    syncPlayIdleState();
    if (prefs.lastTab === 'models') await refreshStatsSafe();
  }
}

boot().catch((err) => {
  // Last-resort error surface for startup failures.
  console.error(err);
  try {
    toast(`Startup error: ${err.message || err}`, 'error', 9000);
  } catch { /* ignore */ }
});
