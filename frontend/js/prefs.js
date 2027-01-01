// User interface preferences persisted in localStorage.

const KEY = 'openknight.prefs.v1';

export const DEFAULT_PREFS = {
  theme: 'green',
  customColors: false,
  customLight: '#eef0d5',
  customDark: '#74975a',
  flipped: false,
  pieceSet: 'solid',
  showCoordinates: true,
  highlightLegal: true,
  sound: false,
  lastTab: 'play',
  play: {
    modelId: '',
    playerColor: 'white',
    timeControl: '300+0',
    strength: 7,
    randomness: 0.6,
    moveDelayMs: 350,
    analysisDepth: 8,
    allowUndo: false,
    thresholds: { best: 0.5, great: 2, good: 5, inaccuracy: 10, mistake: 20, brilliant: 2 },
  },
  train: {
    modelName: '',
    epochs: 10,
    hidden: 48,
    learningRate: 0.003,
    batchSize: 64,
    l2: 0.0001,
    valSplit: 0.15,
    seed: 1337,
    checkpointEveryEpochs: 1,
  },
};

function mergeDeep(base, extra) {
  if (extra === null || typeof extra !== 'object' || Array.isArray(extra)) return base;
  const out = Array.isArray(base) ? [...base] : { ...base };
  for (const [k, v] of Object.entries(extra)) {
    if (v && typeof v === 'object' && !Array.isArray(v) && base && typeof base[k] === 'object' && base[k] !== null) {
      out[k] = mergeDeep(base[k], v);
    } else if (v !== undefined) {
      out[k] = v;
    }
  }
  return out;
}

export function loadPrefs() {
  try {
    const raw = localStorage.getItem(KEY);
    if (!raw) return structuredClone(DEFAULT_PREFS);
    const parsed = JSON.parse(raw);
    return mergeDeep(structuredClone(DEFAULT_PREFS), parsed);
  } catch {
    return structuredClone(DEFAULT_PREFS);
  }
}

export const prefs = loadPrefs();

export function savePrefs() {
  try { localStorage.setItem(KEY, JSON.stringify(prefs)); } catch { /* storage might be unavailable */ }
  window.dispatchEvent(new CustomEvent('ok:prefs'));
}

export function resetPrefs() {
  try { localStorage.removeItem(KEY); } catch { /* ignore */ }
  const fresh = structuredClone(DEFAULT_PREFS);
  for (const k of Object.keys(prefs)) delete prefs[k];
  Object.assign(prefs, fresh);
  savePrefs();
}
