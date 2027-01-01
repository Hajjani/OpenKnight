// Models & Stats tab: list/import/export/delete style models and render
// game-result statistics grouped by model version and bot settings.
import { del, get, post } from './api.js';
import {
  $, badge, confirmDialog, downloadUrl, formatBytes, formatDate, formatNumber, formatPercent, h, kvRow, openModal,
  setChildren, toast,
} from './dom.js';
import { importFileFlow } from './importer.js';
import { refreshSettingsDetails } from './settings.js';
import { appState, emit } from './state.js';

function modelRenderPreview(preview) {
  return h('div', { class: 'kv' },
    kvRow('Name', preview.name || '—'),
    kvRow('Player', preview.player || '—'),
    kvRow('Architecture', `${preview.architecture || '—'} · input ${preview.inputDim} → hidden ${preview.hidden} → 1 score per legal move`),
    kvRow('Parameters', String(preview.paramCount ?? '—')),
    kvRow('Created', preview.createdAt ? formatDate(preview.createdAt) : '—'),
    kvRow('Trained on', `${preview.trainingGames ?? 0} game(s), ${preview.trainingExamples ?? 0} positions, ${preview.epochs ?? 0} epoch(s)`),
    kvRow('Training metrics', `train loss ${formatNumber(preview.trainLoss)}, val loss ${formatNumber(preview.valLoss)}, train acc ${formatPercent(preview.trainAccuracy)}, val acc ${formatPercent(preview.valAccuracy)}`),
    kvRow('Dataset', preview.datasetName || '—'),
    kvRow('Checksum (FNV-1a 64)', preview.checksum || '—'),
    kvRow('Notes', preview.notes || '—'),
  );
}

export function renderModelCard(m) {
  const card = h('div', { class: 'item-card model-card' });
  const title = h('div', { class: 'item-title' }, h('span', { text: m.name || 'Unnamed model' }), h('span', { class: 'chip', text: m.id }));
  const meta = h('div', { class: 'item-meta', text: `Player ${m.player || '—'} · created ${formatDate(m.createdAt)} · ${formatBytes(m.sizeBytes)} · hidden ${m.hidden} · ${m.paramCount} parameters` });
  const stats = h('div', { class: 'model-stats' },
    h('span', {}, 'Games: ', h('b', { text: String(m.trainingGames ?? '—') })),
    h('span', {}, 'Positions: ', h('b', { text: String(m.trainingExamples ?? '—') })),
    h('span', {}, 'Epochs: ', h('b', { text: String(m.epochs ?? '—') })),
    h('span', {}, 'Train acc: ', h('b', { text: formatPercent(m.trainAccuracy) })),
    h('span', {}, 'Val acc: ', h('b', { text: formatPercent(m.valAccuracy) })),
    h('span', {}, 'Val loss: ', h('b', { text: formatNumber(m.valLoss, 4) })),
  );
  const dataset = h('div', { class: 'item-meta', text: `Dataset: ${m.datasetName || '—'}${m.datasetSource ? ` (${m.datasetSource})` : ''}` });
  const notes = m.notes ? h('div', { class: 'item-meta', text: m.notes }) : null;
  const actions = h('div', { class: 'item-actions' },
    h('button', { class: 'btn small primary', type: 'button', text: 'Play this model', onClick: () => { emit('ok:play-model', m.id); } }),
    h('button', { class: 'btn small', type: 'button', text: 'Details', onClick: () => showModelDetails(m) }),
    h('button', { class: 'btn small', type: 'button', text: 'Export .oknm', onClick: () => downloadUrl(`/api/models/${encodeURIComponent(m.id)}/export`) }),
    h('button', {
      class: 'btn small danger', type: 'button', text: 'Delete',
      onClick: async () => {
        const ok = await confirmDialog({
          title: 'Delete model?',
          message: `Delete model “${m.name}” (${m.id})? The .oknm file will be removed from your data folder. Saved checkpoints and datasets are not affected.`,
          confirmLabel: 'Delete model', danger: true,
        });
        if (!ok) return;
        try {
          await del(`/api/models/${encodeURIComponent(m.id)}`);
          toast('Model deleted.', 'ok');
          await refreshModels();
        } catch (e) {
          toast(e.message, 'error');
        }
      },
    }),
  );
  card.append(title, meta, stats, dataset, notes, actions);
  return card;
}

function showModelDetails(m) {
  const settings = m.trainingSettings && Object.keys(m.trainingSettings).length
    ? JSON.stringify(m.trainingSettings)
    : '—';
  const filters = m.filters && Object.keys(m.filters).length ? JSON.stringify(m.filters) : '—';
  openModal({
    title: m.name || 'Model details',
    wide: true,
    content: h('div', { class: 'kv' },
      kvRow('Id', m.id),
      kvRow('Format version', String(m.formatVersion ?? 1)),
      kvRow('Architecture', m.architecture || '—'),
      kvRow('Feature spec', m.featureSpec || '—'),
      kvRow('Checksum', m.checksum || '—'),
      kvRow('Training settings', filters === '—' ? settings : `${settings}\n${filters}`),
      kvRow('Notes', m.notes || '—'),
    ),
    actions: [{ label: 'Close', kind: 'primary' }],
  });
}

export async function refreshModels() {
  try {
    const res = await get('/api/models');
    appState.models = res.models || [];
  } catch (e) {
    appState.models = [];
    $('models-list').replaceChildren(h('div', { class: 'empty-inline', text: `Could not load models: ${e.message}` }));
    emit('ok:models');
    return;
  }
  const list = $('models-list');
  if (!appState.models.length) {
    setChildren(list, h('div', { class: 'empty-inline', text: 'No style models yet. Load the bundled sample in Train & Data and train one, import a .oknm file, or restore the samples/sample_model.oknm seed.' }));
  } else {
    setChildren(list, h('div', { class: 'list-stack' }, appState.models.map(renderModelCard)));
  }
  emit('ok:models');
  refreshSettingsDetails();
}

function resultClass(botResult) {
  if (botResult === 'win') return 'bad';
  if (botResult === 'loss') return 'ok';
  return '';
}
function resultLabel(botResult) {
  if (botResult === 'win') return 'Bot win';
  if (botResult === 'loss') return 'Bot loss';
  return 'Draw';
}

function rateBar(g) {
  const w = Math.round((g.winRate || 0) * 1000) / 10;
  const d = Math.round((g.drawRate || 0) * 1000) / 10;
  return h('div', {},
    h('div', { class: 'rate-bar', role: 'img', 'aria-label': `Bot wins ${formatPercent(g.winRate)}, draws ${formatPercent(g.drawRate)}, losses ${formatPercent(g.lossRate)}` },
      h('div', { class: 'w', style: `width:${w}%` }),
      h('div', { class: 'd', style: `width:${d}%` }),
      h('div', { class: 'l', style: 'flex:1' }),
    ),
    h('div', { class: 'rate-text', text: `W ${formatPercent(g.winRate)} · D ${formatPercent(g.drawRate)} · L ${formatPercent(g.lossRate)}` }),
  );
}

function sampleCell(g) {
  return h('div', {},
    h('div', {}, `n = ${g.n}`),
    g.smallSample ? h('span', { class: 'chip warn', text: 'Small sample' }) : null,
  );
}

function rateLegend() {
  return h('p', { class: 'muted small', text: 'Rates use the bot perspective: “Bot win” = the style bot beat you, “Bot loss” = you won. W/D/L bars are green (bot wins), grey (draws), red (bot losses).' });
}

function renderGroupsTable(container, groups, includeSettings) {
  if (!groups || !groups.length) {
    setChildren(container, h('div', { class: 'empty-inline', text: 'No games recorded for this grouping yet.' }));
    return;
  }
  const head = includeSettings
    ? h('tr', {}, h('th', { text: 'Model' }), h('th', { text: 'Bot settings' }), h('th', { text: 'Games' }), h('th', { text: 'Bot win / draw / loss' }))
    : h('tr', {}, h('th', { text: 'Model' }), h('th', { text: 'Games' }), h('th', { text: 'Bot win / draw / loss' }));
  const rows = groups.map((g) => {
    const modelCell = h('td', {},
      h('div', {}, h('strong', { text: g.modelName || '—' })),
      h('div', { class: 'mono muted', text: `${g.modelId || ''}${g.modelPlayer ? ` · player ${g.modelPlayer}` : ''}` }),
    );
    const cells = [modelCell];
    if (includeSettings) {
      const s = g.settings || {};
      const tc = s.timeControl || {};
      cells.push(h('td', { class: 'mono' },
        h('div', { text: `strength ${s.strength}/10 · randomness ${s.randomness}` }),
        h('div', { text: `analysis depth ${s.analysisDepth} · ${tc.initialSec ? `${Math.round(tc.initialSec / 60)}+${tc.incrementSec} min` : 'unlimited'}` }),
      ));
    }
    cells.push(h('td', {}, sampleCell(g)));
    cells.push(h('td', {}, rateBar(g)));
    return h('tr', {}, cells);
  });
  setChildren(container, h('div', { class: 'table-wrap' }, h('table', { class: 'data' }, h('thead', {}, head), h('tbody', {}, rows)), rateLegend()));
}

let statsRequest = 0;

export async function refreshStats() {
  const reqId = ++statsRequest;
  const includePractice = $('include-practice').checked;
  let data;
  try {
    data = await get(`/api/stats?includePractice=${includePractice ? '1' : '0'}`);
  } catch (e) {
    setChildren($('stats-overall'), h('div', { class: 'note-box', text: `Could not load statistics: ${e.message}` }));
    return;
  }
  if (reqId !== statsRequest) return;
  const o = data.overall || { n: 0, wins: 0, draws: 0, losses: 0 };
  if (!o.n) {
    setChildren($('stats-overall'), h('div', { class: 'empty-inline', text: includePractice || !o.practiceExcluded
      ? 'No finished games recorded yet. Finish a game in the Play tab to see results here.'
      : `No counted games yet (${o.practiceExcluded} practice game(s) with undo are excluded while the checkbox is off).` }));
  } else {
    const tiles = h('div', { class: 'stats-tiles' },
      h('div', { class: 'stats-tile' }, h('div', { class: 'lbl', text: 'Counted games' }), h('div', { class: 'num', text: String(o.n) })),
      h('div', { class: 'stats-tile' }, h('div', { class: 'lbl', text: 'Bot wins' }), h('div', { class: 'num', text: `${o.wins} · ${formatPercent(o.winRate)}` })),
      h('div', { class: 'stats-tile' }, h('div', { class: 'lbl', text: 'Draws' }), h('div', { class: 'num', text: `${o.draws} · ${formatPercent(o.drawRate)}` })),
      h('div', { class: 'stats-tile' }, h('div', { class: 'lbl', text: 'Bot losses (your wins)' }), h('div', { class: 'num', text: `${o.losses} · ${formatPercent(o.lossRate)}` })),
    );
    const extras = h('div', {},
      h('div', { class: 'muted small', text: `Stored finished games: ${o.totalStored ?? o.n}. Practice games excluded: ${o.practiceExcluded ?? 0}. Small-sample threshold: n < ${data.smallSampleThreshold ?? 20}.` }),
      o.smallSample ? h('div', { class: 'note-box', text: `Small sample warning: only ${o.n} counted game(s). Win/draw/loss rates are statistically weak until you have at least ${data.smallSampleThreshold ?? 20} games.` }) : null,
    );
    setChildren($('stats-overall'), tiles, extras);
  }

  renderGroupsTable($('stats-by-model'), data.byModel, false);
  renderGroupsTable($('stats-by-settings'), data.byModelAndSettings, true);

  const recent = data.recentGames || [];
  if (!recent.length) {
    setChildren($('stats-recent'), h('div', { class: 'empty-inline', text: 'No games to show yet.' }));
  } else {
    const rows = recent.map((g) => h('tr', {},
      h('td', { text: formatDate(g.finishedAt || g.startedAt) }),
      h('td', {}, h('div', { text: g.modelName || '—' }), h('div', { class: 'mono muted', text: g.modelId || '' })),
      h('td', { text: g.playerColor || '—' }),
      h('td', {}, h('span', { class: `chip ${resultClass(g.botResult)}`, text: resultLabel(g.botResult) })),
      h('td', {}, (g.reason || '').replace(/-/g, ' '), g.practice ? h('span', { class: 'chip warn', text: 'practice' }) : null),
      h('td', { text: String(g.plies ?? '—') }),
      h('td', {}, h('button', { class: 'btn xs', type: 'button', text: 'Summary', onClick: () => showGameRecord(g.gameId) })),
    ));
    setChildren($('stats-recent'), h('div', { class: 'table-wrap' }, h('table', { class: 'data' },
      h('thead', {}, h('tr', {}, h('th', { text: 'Finished' }), h('th', { text: 'Model' }), h('th', { text: 'You played' }), h('th', { text: 'Result (bot)' }), h('th', { text: 'Reason' }), h('th', { text: 'Plies' }), h('th', { text: 'Details' }))),
      h('tbody', {}, rows),
    )));
  }
  setChildren($('stats-note'), h('div', {}, `${data.note || ''} Stats file: ${data.dataFile || ''}`));
}

async function showGameRecord(gameId) {
  let rec;
  try {
    rec = await get(`/api/stats/games/${encodeURIComponent(gameId)}`);
  } catch (e) {
    toast(e.message, 'error');
    return;
  }
  const s = rec.summary || {};
  const tp = Array.isArray(s.turningPoints) ? s.turningPoints : [];
  const content = [
    h('div', { class: 'kv' },
      kvRow('Game', rec.gameId),
      kvRow('Model', `${rec.modelName || ''} (${rec.modelId || ''}) · player ${rec.modelPlayer || '—'}`),
      kvRow('Result (bot)', `${resultLabel(rec.botResult)} — ${rec.result || ''} (${rec.reason || ''})`),
      kvRow('You played', rec.playerColor || '—'),
      kvRow('Practice', rec.practice ? 'yes (excluded from stats by default)' : 'no'),
      kvRow('Settings', JSON.stringify(rec.settings || {})),
      kvRow('Time control', JSON.stringify(rec.timeControl || {})),
      kvRow('PGN', rec.pgn || '—'),
    ),
    h('h3', { text: 'Turning points' }),
    tp.length
      ? h('ul', { class: 'tp-list' }, tp.map((t) => h('li', {},
          `Ply ${t.ply} · ${t.san} by ${t.by === 'player' ? 'you' : 'bot'} — `,
          badge(t.label),
          ` (win% ${t.winBefore} → ${t.winAfter}, best ${t.bestSan || t.bestUci})`,
        )))
      : h('div', { class: 'empty-inline', text: s.note || 'No turning points (analysis disabled or no large swings).' }),
    h('div', { class: 'muted small', text: s.note || '' }),
  ];
  openModal({ title: 'Game summary', wide: true, content, actions: [{ label: 'Close', kind: 'primary' }] });
}

export function initModels() {
  $('btn-refresh-models').addEventListener('click', () => refreshModels());
  $('btn-refresh-stats').addEventListener('click', () => refreshStats());
  $('include-practice').addEventListener('change', () => refreshStats());
  $('model-file').addEventListener('change', async (e) => {
    const file = e.target.files && e.target.files[0];
    e.target.value = '';
    const maxBytes = appState.info?.limits?.maxModelBytes ?? 8 * 1024 * 1024;
    await importFileFlow({
      file,
      maxBytes,
      kindLabel: 'Model',
      inspectPath: '/api/models/import/inspect',
      importPath: '/api/models/import',
      renderPreview: modelRenderPreview,
      onImported: async () => { await refreshModels(); },
    });
  });
}
