// Train & Data tab: Chess.com lookup + consented download, sample dataset,
// dataset/checkpoint import & management, training job control, checkpoints
// and training history.
import { del, get, post } from './api.js';
import {
  $, confirmDialog, downloadUrl, formatBytes, formatDate, formatDay, formatNumber, formatPercent, h, kvRow,
  openModal, setChildren, toast,
} from './dom.js';
import { importFileFlow } from './importer.js';
import {
  isTerminalState, phaseLabel, progressBarValue, renderJobErrors, renderJobStats, watchJob,
} from './jobs.js';
import { refreshModels } from './models.js';
import { refreshSettingsDetails } from './settings.js';
import { appState, emit } from './state.js';

let activeFetchWatch = null;
let activeTrainWatch = null;
let trainingInFlight = false;
let datasetsCache = [];
let checkpointsCache = [];
let historyCache = [];
let currentResult = null; // summary currently displayed in the "Downloaded / loaded games" card

// ---------------------------------------------------------------------------
// Games preview table (shared with import previews)
// ---------------------------------------------------------------------------
export function gamesTable(games, emptyText = 'No games to preview.') {
  if (!games || !games.length) return h('div', { class: 'empty-inline', text: emptyText });
  const rows = games.map((g, i) => h('tr', {},
    h('td', { class: 'mono', text: String(i + 1) }),
    h('td', { text: g.endedAt || g.ended || '—' }),
    h('td', { text: g.playerColor || '—' }),
    h('td', {}, h('div', { text: g.opponent || '—' }), h('div', { class: 'muted small', text: g.opponentRating ? `rating ${g.opponentRating}` : '' })),
    h('td', { text: g.playerResult || '—' }),
    h('td', { class: 'mono', text: g.timeClass || '—' }),
    h('td', { class: 'mono', text: g.timeControl || '—' }),
    h('td', { class: 'mono', text: g.moves ?? '—' }),
    h('td', {}, g.pgnPreview ? h('button', {
      class: 'btn xs', type: 'button', text: 'PGN',
      onClick: () => openModal({
        title: `Game ${i + 1}: ${g.white || '?'} vs ${g.black || '?'}`,
        wide: true,
        content: [
          h('div', { class: 'kv' },
            kvRow('Result', g.result || '—'),
            kvRow('Player', `${g.player || ''} as ${g.playerColor || '?'} (${g.playerResult || '?'})`),
            kvRow('Date', g.endedAt || '—'),
            kvRow('Time control', `${g.timeClass || '—'} · ${g.timeControl || '—'} · ${g.rated === false ? 'unrated' : 'rated'}`),
          ),
          h('p', { class: 'pgn-preview', text: g.pgnPreview }),
        ],
        actions: [{ label: 'Close', kind: 'primary' }],
      }),
    }) : '—'),
  ));
  return h('div', { class: 'table-wrap' }, h('table', { class: 'data games-table' },
    h('thead', {}, h('tr', {}, ['#', 'Date', 'Colour', 'Opponent', 'Result', 'Time class', 'Control', 'Plies', 'Moves'].map((t) => h('th', { text: t })))),
    h('tbody', {}, rows),
  ));
}

function summaryKv(obj, { showFetchId = false } = {}) {
  const parts = [
    kvRow('Player', obj.player || '—'),
    kvRow('Games', String(obj.gameCount ?? obj.games ?? '—')),
    kvRow('Date range', obj.dateRange ? `${obj.dateRange.from || '?'} → ${obj.dateRange.to || '?'}` : '—'),
    kvRow('Skipped', `${obj.skipped ?? 0}${obj.skipReasons && Object.keys(obj.skipReasons).length ? ` (${Object.entries(obj.skipReasons).filter(([, v]) => v > 0).map(([k, v]) => `${k}: ${v}`).join(', ')})` : ''}`),
  ];
  if (obj.archivesTotal) parts.push(kvRow('Archives', `${obj.archivesProcessed ?? 0}/${obj.archivesTotal} processed${obj.archivesFailed ? `, ${obj.archivesFailed} failed` : ''}`));
  if (obj.truncated) parts.push(kvRow('Truncated', 'yes — the game or archive limit was reached'));
  if (showFetchId) parts.push(kvRow('Temporary id', `${obj.fetchId || '—'} (lost when the server restarts — save it to keep it)`));
  return h('div', { class: 'kv' }, parts);
}

// ---------------------------------------------------------------------------
// Lookup + fetch
// ---------------------------------------------------------------------------
function setStatus(el, text, kind = '') {
  el.textContent = text || '';
  el.className = `inline-status ${kind}`.trim();
}

function updateFetchEnabled() {
  $('btn-fetch').disabled = !(appState.lookup && $('consent-check').checked);
}

function showLookup(data) {
  appState.lookup = data;
  $('lookup-result').hidden = false;
  $('lookup-name').textContent = data.displayName || data.username;
  $('lookup-handle').textContent = `@${data.username}`;
  const metaBits = [];
  if (data.country) metaBits.push(data.country);
  if (data.followers !== undefined && data.followers !== null) metaBits.push(`${data.followers} followers`);
  if (data.joined) metaBits.push(`joined ${new Date(data.joined * 1000).toLocaleDateString()}`);
  if (data.profileUrl) metaBits.push(data.profileUrl);
  $('lookup-meta').textContent = metaBits.join(' · ');
  let avail = `Account: ${data.displayName || data.username} (@${data.username}). Available game count: exact total is not exposed by the public lookup endpoints; ${data.archiveCount} monthly archive(s) are available to download`;
  if (data.firstArchive) avail += ` from ${data.firstArchive} to ${data.lastArchive}`;
  avail += '. ' + (data.availabilityNote || '');
  $('lookup-availability').textContent = avail;

  // Restrict date pickers to the available archive range (inclusive whole months).
  const fromEl = $('f-date-from');
  const toEl = $('f-date-to');
  if (data.firstArchive && /^\d{4}\/\d{2}$/.test(data.firstArchive)) fromEl.min = `${data.firstArchive.replace('/', '-')}-01`;
  else fromEl.removeAttribute('min');
  if (data.lastArchive && /^\d{4}\/\d{2}$/.test(data.lastArchive)) {
    const [y, m] = data.lastArchive.split('/').map(Number);
    const lastDay = new Date(Date.UTC(y, m, 0)).getUTCDate();
    toEl.max = `${data.lastArchive.replace('/', '-')}-${String(lastDay).padStart(2, '0')}`;
  } else toEl.removeAttribute('max');

  $('card-consent').hidden = false;
  $('consent-check').checked = false;
  updateFetchEnabled();
  setStatus($('lookup-status'), `Lookup complete: ${data.archiveCount} monthly archive(s) listed. No games were downloaded.`, 'ok');
}

async function doLookup(e) {
  e.preventDefault();
  const username = $('lookup-username').value.trim();
  const status = $('lookup-status');
  if (!username) {
    setStatus(status, 'Enter a Chess.com username first.', 'error');
    return;
  }
  if (!/^[A-Za-z0-9_-]{1,50}$/.test(username)) {
    setStatus(status, 'Usernames may contain only letters, digits, underscore and hyphen (max 50 characters).', 'error');
    return;
  }
  const btn = $('btn-lookup');
  btn.disabled = true;
  status.className = 'inline-status';
  setStatus(status, `Looking up @${username} on the Chess.com public API (profile and archive list only)…`);
  try {
    const data = await get(`/api/chesscom/lookup?username=${encodeURIComponent(username)}`);
    showLookup(data);
  } catch (err) {
    appState.lookup = null;
    $('lookup-result').hidden = true;
    $('card-consent').hidden = true;
    setStatus(status, err.message || 'Lookup failed.', 'error');
    toast(err.message || 'Lookup failed.', 'error', 6000);
  } finally {
    btn.disabled = false;
  }
}

async function doFetch(e) {
  e.preventDefault();
  const errEl = $('fetch-error');
  errEl.textContent = '';
  if (!appState.lookup) {
    errEl.textContent = 'Look up a Chess.com player first.';
    return;
  }
  if (!$('consent-check').checked) {
    errEl.textContent = 'Explicit consent is required before downloading games.';
    return;
  }
  const maxGames = Number($('f-max-games').value);
  if (!Number.isInteger(maxGames) || maxGames < 1 || maxGames > 2000) {
    errEl.textContent = 'Max games must be an integer between 1 and 2000.';
    return;
  }
  const filters = {
    dateFrom: $('f-date-from').value || '',
    dateTo: $('f-date-to').value || '',
    color: $('f-color').value,
    timeClass: $('f-time-class').value,
    rated: $('f-rated').value,
    result: $('f-result').value,
    opponent: $('f-opponent').value.trim(),
    maxGames,
  };
  if (filters.dateFrom && filters.dateTo && filters.dateFrom > filters.dateTo) {
    errEl.textContent = 'The “from” date must not be after the “to” date.';
    return;
  }
  const btn = $('btn-fetch');
  btn.disabled = true;
  try {
    const res = await post('/api/chesscom/fetch', { username: appState.lookup.username, consent: true, filters });
    startFetchWatch(res.jobId, `Downloading @${appState.lookup.username} (consented)`);
  } catch (err) {
    errEl.textContent = err.message;
    toast(err.message, 'error');
    updateFetchEnabled();
  }
}

async function loadSample() {
  const btn = $('btn-load-sample');
  btn.disabled = true;
  try {
    const res = await post('/api/sample/load', {});
    startFetchWatch(res.jobId, 'Loading bundled sample dataset');
  } catch (err) {
    toast(err.message, 'error');
  } finally {
    btn.disabled = false;
  }
}

function startFetchWatch(jobId, label) {
  if (activeFetchWatch) activeFetchWatch.stop = true;
  const card = $('job-card');
  card.hidden = false;
  $('job-title').textContent = label;
  $('btn-cancel-job').hidden = false;
  $('job-actions').hidden = true;
  setChildren($('job-errors'));
  $('job-errors').hidden = true;
  $('job-bar').style.width = '0%';
  $('job-message').textContent = 'Starting…';
  $('job-phase').textContent = '';
  setChildren($('job-stats'));
  const watch = watchJob(jobId, {
    onUpdate(job) {
      $('job-bar').style.width = `${progressBarValue(job.progress)}%`;
      $('job-message').textContent = job.message || job.state;
      $('job-phase').textContent = phaseLabel(job.phase || job.state);
      $('job-phase').className = `chip ${job.state === 'failed' ? 'bad' : isTerminalState(job.state) ? 'ok' : ''}`.trim();
      renderJobStats($('job-stats'), job, job.type || 'fetch');
      renderJobErrors($('job-errors'), job);
      $('btn-cancel-job').hidden = isTerminalState(job.state);
    },
    onDone(job) {
      $('btn-cancel-job').hidden = true;
      renderJobErrors($('job-errors'), job);
      const actions = $('job-actions');
      actions.hidden = false;
      setChildren(actions, h('button', { class: 'btn small ghost', type: 'button', text: 'Dismiss', onClick: () => { card.hidden = true; } }));
      if (job.state === 'completed') {
        const summary = job.result || {};
        if (summary.fetchId) {
          rememberFetched(summary);
          showFetchResult(summary);
        }
        toast(job.message || 'Task completed.', 'ok');
      } else if (job.state === 'cancelled') {
        toast(job.message || 'Task cancelled.', 'warn');
      } else {
        toast(job.error || job.message || 'Task failed.', 'error', 6500);
      }
    },
  });
  activeFetchWatch = watch;
}

// ---------------------------------------------------------------------------
// Temporary fetched results + fetch result card
// ---------------------------------------------------------------------------
function rememberFetched(summary) {
  const i = appState.fetched.findIndex((f) => f.fetchId === summary.fetchId);
  if (i >= 0) appState.fetched[i] = summary;
  else appState.fetched.unshift(summary);
  if (appState.fetched.length > 12) appState.fetched.length = 12;
  refreshFetchedSelect();
}

function refreshFetchedSelect() {
  const sel = $('train-fetched');
  const prev = sel.value;
  setChildren(sel,
    h('option', { value: '', text: appState.fetched.length ? '— choose a temporary result —' : '— none loaded —' }),
    ...appState.fetched.map((f) => h('option', {
      value: f.fetchId,
      text: `${f.player || '?'} · ${f.gameCount} game(s) · ${f.isSample ? 'bundled sample' : 'Chess.com'} · ${f.fetchId}`,
    })),
  );
  if (appState.fetched.some((f) => f.fetchId === prev)) sel.value = prev;
}

function showFetchResult(summary) {
  currentResult = summary;
  const card = $('fetch-result-card');
  card.hidden = false;
  const games = summary.gamesPreview || [];
  const saveBtn = h('button', {
    class: 'btn primary', type: 'button', text: 'Save as dataset…',
    onClick: () => openSaveDatasetDialog(summary),
  });
  const trainBtn = h('button', {
    class: 'btn', type: 'button', text: 'Train on these games',
    onClick: () => {
      $('train-source-kind').value = 'fetched';
      syncTrainSourceUI();
      refreshFetchedSelect();
      $('train-fetched').value = summary.fetchId;
      $('training-card').scrollIntoView({ behavior: 'smooth', block: 'start' });
      $('btn-start-training').focus({ preventScroll: true });
    },
  });
  const discardBtn = h('button', {
    class: 'btn danger', type: 'button', text: 'Discard temporary result',
    onClick: async () => {
      try {
        await del(`/api/fetched/${encodeURIComponent(summary.fetchId)}`);
        appState.fetched = appState.fetched.filter((f) => f.fetchId !== summary.fetchId);
        refreshFetchedSelect();
        if (currentResult && currentResult.fetchId === summary.fetchId) {
          currentResult = appState.fetched[0] || null;
          if (currentResult) showFetchResult(currentResult);
          else card.hidden = true;
        }
        toast('Temporary result discarded (nothing saved on disk was touched).', 'ok');
      } catch (e) {
        toast(e.message, 'error');
      }
    },
  });
  const note = summary.isSample
    ? h('p', { class: 'muted small', text: 'Bundled synthetic sample: no Chess.com lookup or download was made. Use it to explore the pipeline, then train a model from it.' })
    : h('p', { class: 'muted small', text: `${summary.note || ''} This download is held in memory only until you save it as a dataset; it is lost when the server restarts.` });
  setChildren(card,
    h('div', { class: 'card-head' },
      h('h2', { text: `Games: ${summary.player || 'unknown player'} (${summary.gameCount} game${summary.gameCount === 1 ? '' : 's'})` }),
      h('span', { class: 'chip', text: summary.isSample ? 'bundled sample' : 'Chess.com public API' }),
    ),
    note,
    summaryKv(summary, { showFetchId: true }),
    h('div', { class: 'button-row' }, saveBtn, trainBtn, discardBtn),
    h('h3', { text: 'Games preview' }),
    summary.previewLimited ? h('div', { class: 'muted small', text: 'Only the first 50 games are listed here; training and saving use all games.' }) : null,
    gamesTable(games),
  );
}

function openSaveDatasetDialog(summary) {
  const input = h('input', {
    type: 'text', maxLength: 120, value: summary.name || '', placeholder: 'Dataset name',
    style: 'width:100%;background:#0f1729;color:var(--text);border:1px solid var(--line);border-radius:8px;padding:0.45rem 0.55rem;font:inherit',
  });
  openModal({
    title: 'Save dataset to local storage',
    content: [
      h('p', { class: 'muted small', text: `Saves ${summary.gameCount} game(s) for ${summary.player} as a JSON file in the data folder so you can view, export, delete and train from it later.` }),
      h('label', { class: 'field' }, h('span', { text: 'Dataset name' }), input),
    ],
    actions: [
      { label: 'Cancel', kind: 'ghost' },
      {
        label: 'Save dataset', kind: 'primary', id: 'save-dataset-confirm',
        onClick: async () => {
          try {
            const res = await post('/api/datasets/save', { fetchId: summary.fetchId, name: input.value.trim() });
            toast(`Dataset saved as ${res.id} (${res.gameCount} games).`, 'ok');
            await refreshDatasets();
          } catch (e) {
            toast(e.message, 'error', 6000);
          }
        },
      },
    ],
  });
}

// ---------------------------------------------------------------------------
// Saved datasets
// ---------------------------------------------------------------------------
export async function refreshDatasets() {
  let data;
  try {
    data = await get('/api/datasets');
    datasetsCache = data.datasets || [];
  } catch (e) {
    datasetsCache = [];
    setChildren($('datasets-list'), h('div', { class: 'note-box', text: `Could not load saved datasets: ${e.message}` }));
    return;
  }
  appState.datasets = datasetsCache;
  const list = $('datasets-list');
  if (!datasetsCache.length) {
    setChildren(list, h('div', { class: 'empty-inline', text: 'No saved datasets yet. Download/load games above and press “Save as dataset…”, or import a dataset file.' }));
  } else {
    setChildren(list, h('div', { class: 'list-stack' }, datasetsCache.map((d) => h('div', { class: 'item-card' },
      h('div', { class: 'item-head' },
        h('span', { class: 'item-title', text: d.name || 'Unnamed dataset' }),
        h('span', { class: 'chip', text: d.id }),
      ),
      h('div', { class: 'item-meta', text: `Player ${d.player || '—'} · ${d.games} game(s) · skipped ${d.skipped ?? 0} · ${formatBytes(d.sizeBytes)} · saved ${formatDate(d.savedAt)}` }),
      h('div', { class: 'item-meta mono', text: `${d.dateRange?.from || '?'} → ${d.dateRange?.to || '?'} · source: ${d.source || '—'} · ${d.file || ''}` }),
      h('div', { class: 'item-actions' },
        h('button', {
          class: 'btn small primary', type: 'button', text: 'Train on this dataset',
          onClick: () => {
            $('train-source-kind').value = 'dataset';
            syncTrainSourceUI();
            $('train-dataset').value = d.id;
            $('training-card').scrollIntoView({ behavior: 'smooth', block: 'start' });
            $('btn-start-training').focus({ preventScroll: true });
          },
        }),
        h('button', { class: 'btn small', type: 'button', text: 'View', onClick: () => viewDataset(d.id) }),
        h('button', { class: 'btn small', type: 'button', text: 'Export', onClick: () => downloadUrl(`/api/datasets/${encodeURIComponent(d.id)}/export`) }),
        h('button', {
          class: 'btn small danger', type: 'button', text: 'Delete',
          onClick: async () => {
            const ok = await confirmDialog({
              title: 'Delete dataset?',
              message: `Delete saved dataset “${d.name}” (${d.id}, ${d.games} games)? This removes the JSON file from ${d.file || 'the data folder'} and cannot be undone.`,
              confirmLabel: 'Delete dataset', danger: true,
            });
            if (!ok) return;
            try {
              await del(`/api/datasets/${encodeURIComponent(d.id)}`);
              toast('Dataset deleted.', 'ok');
              await refreshDatasets();
            } catch (e) {
              toast(e.message, 'error');
            }
          },
        }),
      ),
    ))));
  }
  refreshDatasetSelect();
  refreshSettingsDetails();
}

function refreshDatasetSelect() {
  const sel = $('train-dataset');
  const prev = sel.value;
  setChildren(sel,
    h('option', { value: '', text: datasetsCache.length ? '— choose a saved dataset —' : '— none saved —' }),
    ...datasetsCache.map((d) => h('option', { value: d.id, text: `${d.name} · ${d.player || '?'} · ${d.games} games` })),
  );
  if (datasetsCache.some((d) => d.id === prev)) sel.value = prev;
}

async function viewDataset(id) {
  let ds;
  try {
    ds = await get(`/api/datasets/${encodeURIComponent(id)}`);
  } catch (e) {
    toast(e.message, 'error');
    return;
  }
  openModal({
    title: `Dataset: ${ds.name || id}`,
    wide: true,
    content: [
      h('div', { class: 'kv' },
        kvRow('Id', ds.id),
        kvRow('Player', ds.player || '—'),
        kvRow('Source', ds.source || '—'),
        kvRow('Games', `${ds.gameCount} (skipped ${ds.skipped ?? 0})`),
        kvRow('Date range', ds.dateRange ? `${ds.dateRange.from || '?'} → ${ds.dateRange.to || '?'}` : '—'),
        kvRow('Filters', JSON.stringify(ds.filters || {})),
        kvRow('Exported at', formatDate(ds.exportedAt)),
      ),
      ds.previewLimited ? h('div', { class: 'muted small', text: 'Only the first 100 games are listed in this preview.' }) : null,
      gamesTable(ds.games || []),
    ],
    actions: [
      { label: 'Train on this dataset', kind: '', closeOnClick: true, onClick: () => {
        $('train-source-kind').value = 'dataset';
        syncTrainSourceUI();
        $('train-dataset').value = ds.id;
        $('training-card').scrollIntoView({ behavior: 'smooth', block: 'start' });
      } },
      { label: 'Close', kind: 'primary' },
    ],
  });
}

// ---------------------------------------------------------------------------
// Checkpoints + training history
// ---------------------------------------------------------------------------
export async function refreshCheckpoints() {
  try {
    const data = await get('/api/checkpoints');
    checkpointsCache = data.checkpoints || [];
  } catch (e) {
    checkpointsCache = [];
    setChildren($('checkpoints-list'), h('div', { class: 'note-box', text: `Could not load checkpoints: ${e.message}` }));
    return;
  }
  appState.checkpoints = checkpointsCache;
  const list = $('checkpoints-list');
  if (!checkpointsCache.length) {
    setChildren(list, h('div', { class: 'empty-inline', text: 'No checkpoints yet. Training saves one automatically (every N epochs and at the final epoch).' }));
  } else {
    const sorted = [...checkpointsCache].sort((a, b) => String(b.createdAt || '').localeCompare(String(a.createdAt || '')));
    setChildren(list, h('div', { class: 'list-stack' }, sorted.map((c) => h('div', { class: 'item-card' },
      h('div', { class: 'item-head' },
        h('span', { class: 'item-title', text: `${c.name || 'Checkpoint'} — epoch ${c.epochsDone}/${c.targetEpochs || '?'}` }),
        h('span', { class: 'chip', text: c.id }),
      ),
      h('div', { class: 'item-meta', text: `Player ${c.player || '—'} · ${c.examples} position(s) · ${c.games} game(s) · hidden ${c.hidden} · val acc ${formatPercent(c.valAccuracy)} · ${formatBytes(c.sizeBytes)} · ${formatDate(c.createdAt)}` }),
      c.notes ? h('div', { class: 'item-meta', text: c.notes }) : null,
      h('div', { class: 'item-actions' },
        h('button', {
          class: 'btn small primary', type: 'button', text: 'Resume training',
          onClick: () => {
            $('train-source-kind').value = 'resume';
            syncTrainSourceUI();
            $('train-resume').value = c.id;
            syncTrainSourceUI();
            $('training-card').scrollIntoView({ behavior: 'smooth', block: 'start' });
            $('btn-start-training').focus({ preventScroll: true });
          },
        }),
        h('button', { class: 'btn small', type: 'button', text: 'Export .okck', onClick: () => downloadUrl(`/api/checkpoints/${encodeURIComponent(c.id)}/export`) }),
        h('button', {
          class: 'btn small danger', type: 'button', text: 'Delete',
          onClick: async () => {
            const ok = await confirmDialog({
              title: 'Delete checkpoint?',
              message: `Delete checkpoint ${c.id} (“${c.name}”, epoch ${c.epochsDone})? You will no longer be able to resume from it. Trained models are not affected.`,
              confirmLabel: 'Delete checkpoint', danger: true,
            });
            if (!ok) return;
            try {
              await del(`/api/checkpoints/${encodeURIComponent(c.id)}`);
              toast('Checkpoint deleted.', 'ok');
              await refreshCheckpoints();
            } catch (e) {
              toast(e.message, 'error');
            }
          },
        }),
      ),
    ))));
  }
  refreshResumeSelect();
  refreshSettingsDetails();
}

function refreshResumeSelect() {
  const sel = $('train-resume');
  const prev = sel.value;
  const sorted = [...checkpointsCache].sort((a, b) => String(b.createdAt || '').localeCompare(String(a.createdAt || '')));
  setChildren(sel,
    h('option', { value: '', text: sorted.length ? '— choose a checkpoint —' : '— no checkpoints —' }),
    ...sorted.map((c) => h('option', { value: c.id, text: `${c.name || 'Checkpoint'} · epoch ${c.epochsDone}/${c.targetEpochs || '?'} · val acc ${formatPercent(c.valAccuracy)} · ${c.examples} positions` })),
  );
  if (sorted.some((c) => c.id === prev)) sel.value = prev;
  syncTrainSourceUI();
}

export async function refreshTrainingHistory() {
  try {
    const data = await get('/api/training/history');
    historyCache = data.entries || [];
  } catch (e) {
    historyCache = [];
    setChildren($('training-history'), h('div', { class: 'note-box', text: `Could not load training history: ${e.message}` }));
    return;
  }
  const el = $('training-history');
  if (!historyCache.length) {
    setChildren(el, h('div', { class: 'empty-inline', text: 'No training runs recorded yet.' }));
    return;
  }
  const entries = [...historyCache].sort((a, b) => String(b.startedAt || '').localeCompare(String(a.startedAt || '')));
  const rows = entries.slice(0, 40).map((e) => h('tr', {},
    h('td', { text: formatDate(e.startedAt) }),
    h('td', {}, h('span', { class: `chip ${e.state === 'completed' ? 'ok' : e.state === 'failed' ? 'bad' : 'warn'}`, text: e.state })),
    h('td', {}, h('div', { text: e.modelName || '—' }), h('div', { class: 'mono muted', text: e.modelId || e.resumeCheckpointId || '' })),
    h('td', { class: 'mono', text: `${e.epochsDone} ep · ${e.examples} pos` }),
    h('td', { class: 'mono', text: e.valAccuracy ? formatPercent(e.valAccuracy) : '—' }),
    h('td', { class: 'mono', text: e.valLoss ? formatNumber(e.valLoss, 4) : '—' }),
    h('td', { text: e.error || e.source || '' }),
  ));
  setChildren(el, h('div', { class: 'table-wrap' }, h('table', { class: 'data' },
    h('thead', {}, h('tr', {}, ['Started', 'State', 'Model / checkpoint', 'Work', 'Val acc', 'Val loss', 'Note'].map((t) => h('th', { text: t })))),
    h('tbody', {}, rows),
  )));
}

// ---------------------------------------------------------------------------
// Training form
// ---------------------------------------------------------------------------
export function syncTrainSourceUI() {
  const kind = $('train-source-kind').value;
  $('train-fetched-wrap').hidden = kind !== 'fetched';
  $('train-dataset-wrap').hidden = kind !== 'dataset';
  $('train-sample-wrap').hidden = kind !== 'sample';
  $('train-resume-wrap').hidden = kind !== 'resume';
  $('train-additional-wrap').hidden = kind !== 'resume';
  const epochsInput = $('train-epochs');
  epochsInput.disabled = kind === 'resume';
  const sampleDesc = appState.info?.sample;
  $('train-sample-desc').textContent = sampleDesc && sampleDesc.available
    ? `${sampleDesc.path} — ${sampleDesc.games} synthetic games, player ${sampleDesc.player} (no lookup needed)`
    : 'samples/sample_dataset.json not found';
  if (kind === 'resume') {
    const c = checkpointsCache.find((x) => x.id === $('train-resume').value);
    if (c) {
      const maxAdd = Math.max(0, 200 - (c.epochsDone || 0));
      const addEl = $('train-additional');
      addEl.max = String(Math.max(1, maxAdd));
      if (Number(addEl.value) > maxAdd) addEl.value = String(Math.max(1, Math.min(4, maxAdd)));
    }
  }
}

function readNumber(id, label, { integer = false } = {}) {
  const raw = $(id).value.trim();
  const n = Number(raw);
  if (raw === '' || !Number.isFinite(n)) throw new Error(`${label} must be a number.`);
  if (integer && !Number.isInteger(n)) throw new Error(`${label} must be a whole number.`);
  return n;
}

function collectTrainSettings({ resume }) {
  const s = {
    learningRate: readNumber('train-lr', 'Learning rate'),
    batchSize: readNumber('train-batch', 'Batch size', { integer: true }),
    l2: readNumber('train-l2', 'L2 regularisation'),
    valSplit: readNumber('train-val', 'Validation split'),
    seed: readNumber('train-seed', 'Random seed', { integer: true }),
    checkpointEveryEpochs: readNumber('train-ckpt-every', 'Checkpoint interval', { integer: true }),
  };
  if (!resume) {
    s.epochs = readNumber('train-epochs', 'Epochs', { integer: true });
    s.hidden = readNumber('train-hidden', 'Hidden units', { integer: true });
  }
  if (s.epochs !== undefined && (s.epochs < 1 || s.epochs > 200)) throw new Error('Epochs must be between 1 and 200.');
  if (s.hidden !== undefined && (s.hidden < 8 || s.hidden > 128)) throw new Error('Hidden units must be between 8 and 128.');
  if (s.batchSize < 4 || s.batchSize > 512) throw new Error('Batch size must be between 4 and 512.');
  if (s.learningRate < 0.00001 || s.learningRate > 0.1) throw new Error('Learning rate must be between 0.00001 and 0.1.');
  if (s.l2 < 0 || s.l2 > 0.1) throw new Error('L2 regularisation must be between 0 and 0.1.');
  if (s.valSplit < 0 || s.valSplit > 0.4) throw new Error('Validation split must be between 0 and 0.4.');
  if (s.seed < 0 || s.seed > 4294967295) throw new Error('Seed must be between 0 and 4294967295.');
  if (s.checkpointEveryEpochs < 1 || s.checkpointEveryEpochs > 50) throw new Error('Checkpoint interval must be between 1 and 50.');
  return s;
}

async function startTraining(e) {
  e.preventDefault();
  const errEl = $('train-error');
  errEl.textContent = '';
  if (trainingInFlight) return;
  const kind = $('train-source-kind').value;
  const body = { modelName: $('train-model-name').value.trim() };
  try {
    if (kind === 'resume') {
      const ckptId = $('train-resume').value;
      if (!ckptId) throw new Error('Choose a checkpoint to resume from.');
      const c = checkpointsCache.find((x) => x.id === ckptId);
      const additional = readNumber('train-additional', 'Additional epochs', { integer: true });
      if (additional < 1 || additional > 200) throw new Error('Additional epochs must be between 1 and 200.');
      if (c && (c.epochsDone || 0) + additional > 200) {
        throw new Error(`Checkpoint is already at epoch ${c.epochsDone}; maximum total is 200, so at most ${200 - c.epochsDone} additional epoch(s) are possible.`);
      }
      body.resumeCheckpointId = ckptId;
      body.additionalEpochs = additional;
      body.settings = collectTrainSettings({ resume: true });
    } else {
      const settings = collectTrainSettings({ resume: false });
      let source;
      if (kind === 'fetched') {
        const id = $('train-fetched').value;
        if (!id) throw new Error('Load the sample dataset or download games first, then pick the temporary result.');
        source = { type: 'fetched', id };
      } else if (kind === 'dataset') {
        const id = $('train-dataset').value;
        if (!id) throw new Error('Choose a saved dataset.');
        source = { type: 'dataset', id };
      } else if (kind === 'sample') {
        if (!appState.info?.sample?.available) throw new Error('The bundled sample dataset file was not found in samples/.');
        source = { type: 'sample' };
      } else {
        throw new Error('Choose a training data source.');
      }
      body.source = source;
      body.settings = settings;
    }
  } catch (err) {
    errEl.textContent = err.message;
    return;
  }

  trainingInFlight = true;
  const btn = $('btn-start-training');
  btn.disabled = true;
  $('training-result').hidden = true;
  setChildren($('training-result'));
  const prog = $('training-progress');
  prog.hidden = false;
  $('train-bar').style.width = '0%';
  $('train-message').textContent = 'Submitting training job…';
  $('train-phase').textContent = 'starting';
  setChildren($('train-stats'));
  setChildren($('train-errors'));
  $('train-errors').hidden = true;

  let jobId;
  try {
    const res = await post('/api/training/start', body);
    jobId = res.jobId;
  } catch (err) {
    trainingInFlight = false;
    btn.disabled = false;
    prog.hidden = true;
    errEl.textContent = err.message;
    toast(err.message, 'error', 6500);
    return;
  }

  const watch = watchJob(jobId, {
    intervalMs: 250,
    onUpdate(job) {
      $('train-bar').style.width = `${progressBarValue(job.progress)}%`;
      $('train-message').textContent = job.message || job.state;
      $('train-phase').textContent = phaseLabel(job.phase || job.state);
      $('train-phase').className = `chip ${job.state === 'failed' ? 'bad' : isTerminalState(job.state) ? 'ok' : ''}`.trim();
      renderJobStats($('train-stats'), job, 'training');
      renderJobErrors($('train-errors'), job);
    },
    async onDone(job) {
      trainingInFlight = false;
      btn.disabled = false;
      activeTrainWatch = null;
      renderJobErrors($('train-errors'), job);
      const resultEl = $('training-result');
      resultEl.hidden = false;
      const res = job.result || {};
      if (job.state === 'completed') {
        $('train-bar').style.width = '100%';
        $('train-message').textContent = job.message || 'Training completed.';
        const m = res.model || {};
        const checkpoints = Array.isArray(res.checkpoints) ? res.checkpoints : [];
        const metrics = res.metrics || {};
        setChildren(resultEl,
          h('div', { class: 'note-box', style: 'background:rgba(139,224,176,0.1);border-color:#2f6c51;color:#d5f7e6' },
            h('strong', { text: 'Training completed. ' }),
            `${res.epochsDone} epoch(s), ${res.examples} training positions from ${res.games} game(s).`,
          ),
          h('div', { class: 'summary-grid' },
            h('div', { class: 'stat-tile' }, h('div', { class: 'label', text: 'Model' }), h('div', { class: 'value', text: m.name || res.modelId })),
            h('div', { class: 'stat-tile' }, h('div', { class: 'label', text: 'Model id' }), h('div', { class: 'value mono', text: res.modelId || '—' })),
            h('div', { class: 'stat-tile' }, h('div', { class: 'label', text: 'Train accuracy' }), h('div', { class: 'value', text: formatPercent(metrics.trainAccuracy) })),
            h('div', { class: 'stat-tile' }, h('div', { class: 'label', text: 'Validation accuracy' }), h('div', { class: 'value', text: formatPercent(metrics.valAccuracy) })),
            h('div', { class: 'stat-tile' }, h('div', { class: 'label', text: 'Validation loss' }), h('div', { class: 'value', text: formatNumber(metrics.valLoss, 4) })),
            h('div', { class: 'stat-tile' }, h('div', { class: 'label', text: 'Hidden units' }), h('div', { class: 'value', text: String(m.hidden ?? '—') })),
          ),
          h('div', { class: 'muted small', text: 'Accuracy here is top-1 agreement with the player\'s actual moves among legal candidates on held-out positions (0% would be random choice among legal moves, typically a few percent). It measures move-prediction imitation, not playing strength.' }),
          h('div', { class: 'button-row' },
            h('button', { class: 'btn primary', type: 'button', text: 'Play against this model', onClick: () => emit('ok:play-model', res.modelId) }),
            h('button', { class: 'btn', type: 'button', text: 'View in Models tab', onClick: () => emit('ok:switch-tab', 'models') }),
          ),
          checkpoints.length ? h('div', {},
            h('h3', { text: 'Checkpoints saved' }),
            h('div', { class: 'tag-row' }, checkpoints.map((c) => h('span', { class: 'chip', text: `${c.id} · epoch ${c.epoch}` }))),
          ) : null,
        );
        toast(`Training complete: model ${res.modelId} saved.`, 'ok', 6000);
        await Promise.all([refreshModels(), refreshCheckpoints(), refreshTrainingHistory()]);
      } else if (job.state === 'cancelled') {
        const last = res.lastCheckpointId || (Array.isArray(res.checkpoints) && res.checkpoints.length ? res.checkpoints[res.checkpoints.length - 1].id : null);
        setChildren(resultEl,
          h('div', { class: 'note-box' },
            h('strong', { text: 'Training cancelled. ' }),
            `Epochs completed: ${res.epochsDone ?? 0}. `,
            last ? `You can resume from checkpoint ${last} using “Resume from checkpoint”.` : 'No checkpoint had been written yet.',
          ),
        );
        toast('Training cancelled.', 'warn');
        await Promise.all([refreshCheckpoints(), refreshTrainingHistory()]);
      } else {
        setChildren(resultEl,
          h('div', { class: 'note-box', style: 'background:rgba(229,72,77,0.1);border-color:#7a3340;color:#ffd7d7' },
            h('strong', { text: 'Training failed. ' }),
            job.error || job.message || 'Unknown error.',
          ),
        );
        toast(job.error || job.message || 'Training failed.', 'error', 6500);
        await Promise.all([refreshCheckpoints(), refreshTrainingHistory()]);
      }
    },
  });
  activeTrainWatch = watch;
}

// ---------------------------------------------------------------------------
// Init
// ---------------------------------------------------------------------------
export function initTrain() {
  $('lookup-form').addEventListener('submit', doLookup);
  $('consent-check').addEventListener('change', updateFetchEnabled);
  $('fetch-form').addEventListener('submit', doFetch);
  $('btn-load-sample').addEventListener('click', loadSample);
  $('btn-refresh-datasets').addEventListener('click', () => refreshDatasets());
  $('btn-cancel-job').addEventListener('click', () => { if (activeFetchWatch) activeFetchWatch.cancel(); });
  $('btn-cancel-training').addEventListener('click', () => { if (activeTrainWatch) activeTrainWatch.cancel(); });
  $('train-source-kind').addEventListener('change', syncTrainSourceUI);
  $('train-resume').addEventListener('change', syncTrainSourceUI);
  $('train-form').addEventListener('submit', startTraining);

  $('dataset-file').addEventListener('change', async (e) => {
    const file = e.target.files && e.target.files[0];
    e.target.value = '';
    const status = $('dataset-file-status');
    status.textContent = '';
    const maxBytes = appState.info?.limits?.maxDatasetBytes ?? 32 * 1024 * 1024;
    await importFileFlow({
      file,
      maxBytes,
      kindLabel: 'Dataset',
      inspectPath: '/api/datasets/import/inspect',
      importPath: '/api/datasets/import',
      renderPreview: (p) => [
        summaryKv({ ...p, gameCount: p.gameCount, games: p.gameCount }),
        p.warnings && p.warnings.length ? null : null,
        p.previewLimited ? h('div', { class: 'muted small', text: 'Only the first 100 games are shown in this preview.' }) : null,
        gamesTable(p.games || []),
      ],
      onImported: async (res) => {
        status.textContent = `Imported ${res.name} (${res.id}, ${res.gameCount} games).`;
        await refreshDatasets();
      },
      onCancel: () => { status.textContent = 'Import cancelled.'; },
    });
  });

  $('checkpoint-file').addEventListener('change', async (e) => {
    const file = e.target.files && e.target.files[0];
    e.target.value = '';
    const maxBytes = appState.info?.limits?.maxCheckpointBytes ?? 64 * 1024 * 1024;
    await importFileFlow({
      file,
      maxBytes,
      kindLabel: 'Checkpoint',
      inspectPath: '/api/checkpoints/import/inspect',
      importPath: '/api/checkpoints/import',
      renderPreview: (p) => h('div', { class: 'kv' },
        kvRow('Name', p.name || '—'),
        kvRow('Player', p.player || '—'),
        kvRow('Progress', `epoch ${p.epochsDone}/${p.targetEpochs} · ${p.examples} positions · ${p.datasetGames} game(s)`),
        kvRow('Model', `hidden ${p.hidden}`),
        kvRow('Validation accuracy', formatPercent(p.valAccuracy)),
        kvRow('Train loss', formatNumber(p.trainLoss, 4)),
        kvRow('Created', formatDate(p.createdAt)),
        kvRow('Checksum', `${p.checksum || '—'} (valid)`),
        kvRow('Notes', p.notes || '—'),
      ),
      onImported: async () => { await refreshCheckpoints(); },
    });
  });

  // Initial selects/UI state.
  syncTrainSourceUI();
  refreshFetchedSelect();
  refreshTrainingHistory();
}

export function refreshTrainSampleInfo() {
  syncTrainSourceUI();
}

// Expose for app-level lookups if needed.
export { formatDay, formatBytes, activeFetchWatch };
