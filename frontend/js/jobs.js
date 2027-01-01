// Background job polling helper shared by fetch / sample / training views.
import { get, post } from './api.js';
import { $, clear, formatNumber, h, setChildren } from './dom.js';

export function isTerminalState(state) {
  return state === 'completed' || state === 'failed' || state === 'cancelled';
}

export function jobStatsEntries(job, type) {
  const out = [];
  const add = (label, value) => {
    if (value === null || value === undefined || value === '') return;
    out.push({ label, value });
  };
  if (type === 'training') {
    if (job.epochs !== undefined) add('epoch', `${job.epoch ?? 0}/${job.epochs}`);
    if (job.hidden !== undefined) add('hidden', job.hidden);
    if (job.examples !== undefined) add('positions', job.examples);
    if (job.gamesProcessed !== undefined && job.gamesTotal !== undefined) add('games', `${job.gamesProcessed}/${job.gamesTotal}`);
    if (job.trainLoss !== undefined) add('trainLoss', formatNumber(job.trainLoss, 4));
    if (job.valLoss !== undefined) add('valLoss', formatNumber(job.valLoss, 4));
    if (job.trainAccuracy !== undefined) add('trainAcc', formatNumber(job.trainAccuracy, 3));
    if (job.valAccuracy !== undefined) add('valAcc', formatNumber(job.valAccuracy, 3));
    if (job.trainSeen !== undefined) add('positionsSeen', job.trainSeen);
    if (job.checkpoints && job.checkpoints.length) add('checkpoints', job.checkpoints.length);
  } else {
    if (job.username) add('player', job.username);
    if (job.archivesTotal !== undefined) add('archives', `${job.archivesProcessed ?? 0}/${job.archivesTotal}`);
    if (job.matched !== undefined) add('matched', job.matched);
    if (job.skipped !== undefined) add('skipped', job.skipped);
    if (job.rawGames !== undefined) add('rawGames', job.rawGames);
  }
  return out;
}

export function renderJobStats(container, job, type) {
  const entries = jobStatsEntries(job, type);
  setChildren(container, entries.map((e) => h('span', { class: 'stat' }, `${e.label}: `, h('b', { text: String(e.value) }))));
  if (type !== 'training' && job.skipReasons && typeof job.skipReasons === 'object') {
    const parts = Object.entries(job.skipReasons).filter(([, v]) => v > 0).map(([k, v]) => `${k}: ${v}`);
    if (parts.length) container.appendChild(h('span', { class: 'stat', text: `skip reasons — ${parts.join(', ')}` }));
  }
}

export function renderJobErrors(container, job) {
  const errors = Array.isArray(job.errors) ? job.errors : [];
  container.hidden = errors.length === 0;
  if (!errors.length) {
    clear(container);
    return;
  }
  setChildren(
    container,
    h('strong', { text: `Notes / skipped items (${errors.length})` }),
    h('ul', errors.slice(0, 40).map((e) => h('li', { text: String(e) }))),
    errors.length > 40 ? h('div', { text: `… and ${errors.length - 40} more` }) : null,
  );
}

export function phaseLabel(phase) {
  if (!phase) return '';
  return String(phase).replace(/-/g, ' ');
}

/**
 * Polls /api/jobs/:id until the job reaches a terminal state (or timeout).
 * Returns { promise, cancel } where cancel() asks the server to cancel the job.
 */
export function watchJob(jobId, { intervalMs = 350, onUpdate, onDone, maxMs = 30 * 60 * 1000 } = {}) {
  let stopped = false;
  let timer = null;
  const started = Date.now();
  let cancelledByUser = false;

  const cancel = async () => {
    cancelledByUser = true;
    try {
      const job = await post(`/api/jobs/${encodeURIComponent(jobId)}/cancel`, {});
      if (!stopped && onUpdate) onUpdate(job);
    } catch (e) {
      // The job may have finished in the meantime; the next poll will see it.
    }
  };

  const promise = new Promise((resolve) => {
    const finish = (job) => {
      if (stopped) return;
      stopped = true;
      clearTimeout(timer);
      if (onDone) onDone(job);
      resolve(job);
    };
    const poll = async () => {
      if (stopped) return;
      try {
        const job = await get(`/api/jobs/${encodeURIComponent(jobId)}`);
        if (stopped) return;
        if (onUpdate) onUpdate(job);
        if (isTerminalState(job.state)) return finish(job);
        if (Date.now() - started > maxMs) {
          return finish({ ...job, state: 'failed', message: 'Timed out waiting for the background task in the browser.', error: 'Client-side polling timeout.' });
        }
      } catch (e) {
        if (e.status === 404) {
          return finish({ id: jobId, state: 'failed', message: e.message, error: e.message, errors: [] });
        }
        if (onUpdate) onUpdate({ id: jobId, state: 'running', phase: 'reconnecting', message: `Connection problem: ${e.message}`, progress: 0, errors: [] });
      }
      timer = setTimeout(poll, intervalMs);
    };
    poll();
  });

  return { promise, cancel, get cancelledByUser() { return cancelledByUser; } };
}

export function progressBarValue(progress) {
  const n = Number(progress);
  if (!Number.isFinite(n)) return 0;
  return Math.max(0, Math.min(100, n));
}

// Helper to pick and upload a binary file with inspect -> preview -> import flow.
export function bytesToHexPreview(bytes) {
  const arr = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  return Array.from(arr.slice(0, 8)).map((b) => b.toString(16).padStart(2, '0')).join(' ');
}
