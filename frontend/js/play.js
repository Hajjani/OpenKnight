// Play tab: game lifecycle, board interaction, clocks, hints, draw/resign,
// undo (practice), rematch and post-game summaries. Legality always comes
// from the server (Stockfish); the browser only renders legalMoves.
import { get, post } from './api.js';
import {
  $, badge, clear, confirmDialog, formatClock, formatPercent, h, openModal, setChildren, toast,
} from './dom.js';
import { BoardView, capturedPieces, OUTLINE_GLYPHS, parseFenBoard, SOLID_GLYPHS, squareIndex } from './board.js';
import { prefs, savePrefs } from './prefs.js';
import { appState, emit, on } from './state.js';

let boardView = null;
let game = null;
let selected = '';
let hint = null;
let busy = false;
let starting = false;
let clockBase = null; // { remaining:{white,black}, receivedAt, turn, running, active }
let clockTimer = null;
let timeoutReported = false;
let audioCtx = null;
let lastMoveCount = 0;
let lastStatus = '';
let emptyShown = false;
let transitioning = false;
const START_FEN = 'rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1';

// ---------------------------------------------------------------------------
// Small utilities
// ---------------------------------------------------------------------------
function setMessage(text, kind = '') {
  const el = $('game-message');
  el.textContent = text || '';
  el.className = `game-message ${kind}`.trim();
}

function playerTurn() {
  return !!game && game.status === 'active' && game.turn === game.playerColor;
}

function normalizeMove(m) {
  if (!m || !m.uci) return null;
  return { from: m.uci.slice(0, 2), to: m.uci.slice(2, 4), uci: m.uci, san: m.san };
}

function orientationFor(playerColor) {
  const natural = playerColor === 'black' ? 'black' : 'white';
  if (!prefs.flipped) return natural;
  return natural === 'white' ? 'black' : 'white';
}

function orientation() {
  return orientationFor(game && game.playerColor);
}

function prefersReducedMotion() {
  return !!(window.matchMedia && window.matchMedia('(prefers-reduced-motion: reduce)').matches);
}

function flipBoard() {
  if (transitioning) return;
  prefs.flipped = !prefs.flipped;
  savePrefs();
  if (game) renderState(game);
}

function modelDisplayName() {
  if (!game) return 'Bot';
  return game.model?.name || 'Style bot';
}

function beep(freq = 520, durationMs = 70, type = 'sine', gainValue = 0.045) {
  if (!prefs.sound) return;
  try {
    const Ctx = window.AudioContext || window.webkitAudioContext;
    if (!Ctx) return;
    if (!audioCtx) audioCtx = new Ctx();
    const osc = audioCtx.createOscillator();
    const gain = audioCtx.createGain();
    osc.type = type;
    osc.frequency.value = freq;
    gain.gain.value = gainValue;
    gain.gain.exponentialRampToValueAtTime(0.0001, audioCtx.currentTime + durationMs / 1000);
    osc.connect(gain).connect(audioCtx.destination);
    osc.start();
    osc.stop(audioCtx.currentTime + durationMs / 1000);
  } catch { /* audio unavailable or blocked */ }
}

// ---------------------------------------------------------------------------
// Clocks
// ---------------------------------------------------------------------------
function setupClockBase(state) {
  timeoutReported = false;
  if (!state.clocks || !state.clocks.enabled) {
    clockBase = null;
    return;
  }
  clockBase = {
    remaining: { white: state.clocks.remainingMs.white, black: state.clocks.remainingMs.black },
    receivedAt: performance.now(),
    turn: state.turn,
    running: state.clocks.running && state.status === 'active',
    active: state.status === 'active',
  };
}

function clockRemaining(side) {
  if (!clockBase) return null;
  let ms = clockBase.remaining[side];
  if (clockBase.running && clockBase.turn === side) ms -= (performance.now() - clockBase.receivedAt);
  return Math.max(0, ms);
}

function renderClockElement(el, side) {
  if (!game) {
    el.textContent = '--:--';
    el.className = 'clock';
    return;
  }
  if (!game.clocks || !game.clocks.enabled) {
    el.textContent = '∞';
    el.className = 'clock disabled';
    el.title = 'Unlimited time control';
    el.setAttribute('aria-label', 'No clock (unlimited)');
    return;
  }
  const ms = clockRemaining(side);
  el.textContent = formatClock(ms);
  const active = game.status === 'active' && game.turn === side;
  const low = ms !== null && ms <= Math.max(10000, (game.timeControl?.initialSec || 0) * 100);
  el.className = `clock ${active ? 'active' : ''} ${low ? 'low' : ''}`.trim();
  el.title = `${side === 'white' ? 'White' : 'Black'} clock${active ? ' (running)' : ''}`;
  el.setAttribute('aria-label', `${side} clock ${formatClock(ms)}`);
}

function tickClocks() {
  if (!game) return;
  const playerColor = game.playerColor;
  const oppColor = game.botColor;
  renderClockElement($('clock-player'), playerColor);
  renderClockElement($('clock-opponent'), oppColor);
  if (clockBase && clockBase.active && game.status === 'active' && !timeoutReported && !busy) {
    const white = clockRemaining('white');
    const black = clockRemaining('black');
    if ((white <= 0 || black <= 0) && game.clocks && game.clocks.enabled) {
      timeoutReported = true;
      reportTimeout();
    }
  }
}

async function reportTimeout() {
  if (!game || busy) return;
  busy = true;
  try {
    const st = await post(`/api/game/${game.id}/timeout`, {});
    busy = false;
    handleNewState(st, { sound: true });
  } catch (e) {
    busy = false;
    // Refresh authoritative state; the timeout may already have been applied.
    try {
      const st = await get(`/api/game/${game.id}`);
      handleNewState(st, { sound: false });
    } catch { /* ignore */ }
  }
}

function startClockTicker() {
  if (clockTimer) return;
  clockTimer = setInterval(tickClocks, 200);
}

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------
function classificationBadge(c, extraClass = '') {
  if (!c || !c.classified) return badge('Unclassified', `muted-badge ${extraClass}`.trim(), classificationTitle(c));
  return badge(c.label, extraClass, classificationTitle(c));
}

function classificationTitle(c) {
  if (!c) return 'No classification data';
  if (!c.classified) return 'Not classified (engine analysis unavailable or disabled for this game)';
  const parts = [
    `${c.label}`,
    `win% before ${c.winBefore} → after ${c.winAfter} (lost ${c.loss})`,
    `eval before ${c.cpBefore} cp, after ${c.cpAfter} cp${c.mateBefore || c.mateAfter ? ` (mate ${c.mateBefore || 0}/${c.mateAfter || 0})` : ''}`,
    `best move was ${c.bestSan || c.bestUci} at depth ${c.depth}`,
  ];
  if (c.book) parts.push('opening book move');
  if (c.sacrifice) parts.push('sacrifice heuristic triggered');
  return parts.join(' · ');
}

// ---------------------------------------------------------------------------
// Winning-chances stripe (eval bar)
// ---------------------------------------------------------------------------
function clampPct(v) {
  const n = Number(v);
  return Number.isFinite(n) ? Math.max(0, Math.min(100, n)) : 50;
}

function evaluationFromMove(m) {
  if (!m) return null;
  const c = m.classification;
  if (!c || !c.classified) return null;
  const white = m.color === 'white';
  const whiteWin = white ? c.winAfter : 100 - c.winAfter;
  return {
    available: true,
    source: 'move',
    whiteWinPct: whiteWin,
    blackWinPct: 100 - whiteWin,
    whiteCp: white ? c.cpAfter : -c.cpAfter,
    mateForWhite: white ? c.mateAfter : -c.mateAfter,
    depth: c.depth,
  };
}

function evaluationFromState(state) {
  if (state && state.evaluation && typeof state.evaluation === 'object') {
    const e = state.evaluation;
    const white = clampPct(e.whiteWinPct != null ? e.whiteWinPct : (e.blackWinPct != null ? 100 - e.blackWinPct : 50));
    return { ...e, whiteWinPct: white, blackWinPct: 100 - white };
  }
  const moves = (state && state.moves) || [];
  for (let i = moves.length - 1; i >= 0; i--) {
    const ev = evaluationFromMove(moves[i]);
    if (ev) return ev;
  }
  return {
    available: false, source: 'unavailable', whiteWinPct: 50, blackWinPct: 50,
    whiteCp: 0, mateForWhite: 0, depth: 0,
  };
}

function formatEvalScore(ev) {
  if (!ev || !ev.available) return 'off';
  if (ev.mateForWhite) return ev.mateForWhite > 0 ? `M${ev.mateForWhite}` : `-M${Math.abs(ev.mateForWhite)}`;
  const cp = Number(ev.whiteCp) || 0;
  if (Math.abs(cp) < 5) return '0.0';
  const pawns = cp / 100;
  return `${pawns > 0 ? '+' : ''}${pawns.toFixed(1)}`;
}

function renderEvalBar(state, override = null) {
  const widget = $('eval-widget');
  if (!widget) return;
  const ev = override || evaluationFromState(state);
  const whitePct = Math.round(clampPct(ev.whiteWinPct) * 10) / 10;
  const blackPct = Math.round((100 - whitePct) * 10) / 10;
  const available = ev.available !== false;
  widget.classList.toggle('unavailable', !available);

  const orient = state && state.playerColor ? orientationFor(state.playerColor) : 'white';
  const whiteBottom = orient === 'white';
  const track = $('eval-track');
  track.classList.toggle('flipped', !whiteBottom);
  $('eval-black-fill').style.height = `${blackPct}%`;
  $('eval-white-fill').style.height = `${whitePct}%`;

  const topColor = whiteBottom ? 'black' : 'white';
  const bottomColor = whiteBottom ? 'white' : 'black';
  const topPct = whiteBottom ? blackPct : whitePct;
  const bottomPct = whiteBottom ? whitePct : blackPct;
  const playerColor = state && state.playerColor;
  const roleLabel = (c) => (playerColor ? (c === playerColor ? ' · You' : ' · Bot') : '');
  $('eval-top-who').textContent = `${topColor === 'white' ? 'White' : 'Black'}${roleLabel(topColor)}`;
  $('eval-bottom-who').textContent = `${bottomColor === 'white' ? 'White' : 'Black'}${roleLabel(bottomColor)}`;
  $('eval-top-pct').textContent = `${Math.round(topPct)}%`;
  $('eval-bottom-pct').textContent = `${Math.round(bottomPct)}%`;
  const scoreText = formatEvalScore(ev);
  $('eval-score').textContent = scoreText;

  const whiteRole = playerColor === 'white' ? ' (You)' : playerColor === 'black' ? ' (Bot)' : '';
  const blackRole = playerColor === 'black' ? ' (You)' : playerColor === 'white' ? ' (Bot)' : '';
  const detail = available
    ? `White${whiteRole}: ${whitePct.toFixed(1)}% · Black${blackRole}: ${blackPct.toFixed(1)}% · eval ${scoreText}`
    : 'Engine analysis is off or unavailable; winning chances are not available.';
  widget.title = detail;
  track.setAttribute('aria-valuenow', String(Math.round(whitePct)));
  track.setAttribute('aria-valuetext', available
    ? `White ${whitePct.toFixed(1)} percent, Black ${blackPct.toFixed(1)} percent`
    : 'Winning chances unavailable');
  track.setAttribute('aria-label', 'White winning chances');
}

function renderMoveList(state) {
  const list = $('move-list');
  const moves = state.moves || [];
  $('moves-count').textContent = moves.length ? `${moves.length} plies · ${Math.ceil(moves.length / 2)} moves` : '';
  if (!moves.length) {
    setChildren(list, h('li', { class: 'empty-row', text: 'No moves yet. Select one of your pieces to see its legal moves.' }));
    return;
  }
  const rows = moves.map((m) => {
    const num = m.color === 'white' ? `${Math.ceil(m.ply / 2)}.` : `${Math.ceil(m.ply / 2)}…`;
    const isLatest = m.ply === moves[moves.length - 1].ply;
    const row = h('li', { class: isLatest ? 'latest' : '' },
      h('span', { class: 'mv-num', text: num }),
      h('span', { class: 'mv-san', text: m.san }),
      h('span', { class: 'mv-who', text: m.by === 'player' ? 'You' : 'Bot' }),
      h('span', { title: classificationTitle(m.classification) }, classificationBadge(m.classification)),
    );
    return row;
  });
  setChildren(list, rows);
  list.scrollTop = list.scrollHeight;
}

function renderBadgeArea(state) {
  const area = $('badge-area');
  const moves = state.moves || [];
  const lastPlayer = [...moves].reverse().find((m) => m.by === 'player');
  const lastBot = [...moves].reverse().find((m) => m.by === 'bot');
  if (!lastPlayer && !lastBot) {
    area.hidden = true;
    clear(area);
    return;
  }
  area.hidden = false;
  const items = [];
  if (lastPlayer) {
    items.push(h('span', { class: 'bridge' }, 'Your last move: ', h('strong', { text: lastPlayer.san }), ' ',
      h('span', { title: classificationTitle(lastPlayer.classification) }, classificationBadge(lastPlayer.classification))));
  }
  if (lastBot) {
    items.push(h('span', { class: 'bridge' }, 'Bot last move: ', h('strong', { text: lastBot.san }), ' ',
      h('span', { title: classificationTitle(lastBot.classification) }, classificationBadge(lastBot.classification))));
  }
  setChildren(area, items);
}

function resultHeadline(state) {
  if (state.winner === 'player') return 'You win!';
  if (state.winner === 'bot') return 'Bot wins';
  return 'Draw';
}

function resultSentence(state) {
  const reason = String(state.reason || '').replace(/-/g, ' ');
  if (state.winner === 'player') return `You won by ${reason}.`;
  if (state.winner === 'bot') return `The bot won by ${reason}.`;
  return `The game was drawn (${reason}).`;
}

function renderResultPanel(state) {
  const panel = $('result-panel');
  if (state.status !== 'finished') {
    panel.hidden = true;
    clear(panel);
    return;
  }
  panel.hidden = false;
  const summary = state.summary || {};
  const tp = Array.isArray(summary.turningPoints) ? summary.turningPoints : [];
  const counts = summary.labelCounts || {};
  const playerCounts = counts.player || {};
  const botCounts = counts.bot || {};
  const labelTags = (obj) => Object.entries(obj).filter(([, v]) => v > 0).map(([k, v]) =>
    h('span', { class: 'chip label-chip' }, badge(k), `× ${v}`));

  const rematchBtn = (swap, label) => h('button', {
    class: `btn small ${swap ? '' : 'primary'}`, type: 'button', text: label,
    onClick: async () => {
      if (busy) return;
      busy = true;
      try {
        const st = await post(`/api/game/${state.id}/rematch`, { swapColors: swap });
        busy = false;
        handleNewState(st, { sound: false, newGame: true });
        toast(swap ? 'Rematch started with colours swapped.' : 'Rematch started.', 'ok');
      } catch (e) {
        busy = false;
        toast(e.message, 'error');
      }
    },
  });

  setChildren(panel,
    h('div', { class: 'result-title', text: resultHeadline(state) }),
    h('div', { text: resultSentence(state) }),
    state.practice ? h('div', { class: 'note-box', text: 'Practice game: undo was used, so this game is excluded from statistics by default.' }) : null,
    h('div', { class: 'muted small', text: summary.note || (state.analysis?.enabled ? 'No analysis note available.' : 'Engine analysis was disabled; move classifications are unavailable.') }),
    tp.length ? h('div', {},
      h('strong', { class: 'small', text: 'Turning points' }),
      h('ul', { class: 'tp-list' }, tp.map((t) => h('li', {},
        `Ply ${t.ply} · ${t.san} by ${t.by === 'player' ? 'you' : 'bot'} — `,
        badge(t.label),
        ` (win% ${t.winBefore} → ${t.winAfter}; best ${t.bestSan || t.bestUci})`,
      ))),
    ) : null,
    (Object.keys(playerCounts).length || Object.keys(botCounts).length) ? h('div', {},
      h('div', { class: 'small' }, h('strong', { text: 'Your move ratings: ' }), labelTags(playerCounts).length ? labelTags(playerCounts) : '—'),
      h('div', { class: 'small', style: 'margin-top:0.25rem' }, h('strong', { text: 'Bot move ratings: ' }), labelTags(botCounts).length ? labelTags(botCounts) : '—'),
    ) : null,
    state.analysis && state.analysis.enabled
      ? h('div', { class: 'muted small', text: `Analysed moves: ${summary.analyzedMoves ?? 0}/${summary.totalMoves ?? (state.moves || []).length} at depth ${state.analysis.depth}.` })
      : null,
    h('div', { class: 'button-row' }, rematchBtn(false, 'Rematch (same colours)'), rematchBtn(true, 'Rematch (swap colours)'),
      h('button', { class: 'btn small ghost', type: 'button', text: 'New game options', onClick: () => {
        $('new-game-card').open = true;
        $('new-game-card').scrollIntoView({ behavior: 'smooth', block: 'nearest' });
        $('ng-model').focus({ preventScroll: true });
      } })),
  );
}

function renderCaptured(state) {
  const { capturedByWhite, capturedByBlack } = capturedPieces(state.fen);
  const playerIsWhite = state.playerColor === 'white';
  // Pieces captured by the player = opponent's missing pieces.
  const byPlayer = playerIsWhite ? capturedByWhite : capturedByBlack;
  const byOpponent = playerIsWhite ? capturedByBlack : capturedByWhite;
  const glyph = (p) => SOLID_GLYPHS[p.type];
  setChildren($('captured-by-player'),
    byPlayer.map((p) => h('span', { class: `cap ${p.color}`, text: glyph(p), title: `${p.color === 'w' ? 'White' : 'Black'} ${p.type}` })));
  setChildren($('captured-by-opponent'),
    byOpponent.map((p) => h('span', { class: `cap ${p.color}`, text: glyph(p), title: `${p.color === 'w' ? 'White' : 'Black'} ${p.type}` })));
}

function renderStatus(state) {
  const dot = $('turn-indicator');
  const title = $('status-title');
  const detail = $('status-detail');
  dot.className = `turn-dot ${state.turn === 'white' ? 'white' : 'black'}`;
  $('practice-flag').hidden = !state.practice;

  if (state.status === 'finished') {
    dot.className = 'turn-dot';
    title.textContent = resultHeadline(state);
    detail.textContent = `${resultSentence(state)} Result ${state.result}.`;
  } else if (playerTurn()) {
    title.textContent = state.inCheck ? 'Your move — check!' : 'Your move';
    detail.textContent = `You are ${state.playerColor}. Click a piece, then a highlighted destination square, or use Tab / arrow keys and Enter.`;
  } else {
    title.textContent = 'Bot is thinking…';
    detail.textContent = `Waiting for ${modelDisplayName()} to choose a legal move.`;
  }
}

function renderHintArea() {
  const box = $('hint-result');
  if (!hint) {
    box.hidden = true;
    clear(box);
    return;
  }
  box.hidden = false;
  const topText = Array.isArray(hint.top) && hint.top.length
    ? hint.top.map((t) => `${t.uci} (${formatPercent(t.probability)})`).join(', ')
    : '';
  setChildren(box,
    h('strong', { text: `Hint: ${hint.san}` }),
    ` (${hint.from}→${hint.to}) · style probability ${formatPercent(hint.probability)}`,
    hint.top && hint.top.length ? h('div', { class: 'muted small', text: `Top style candidates: ${topText}` }) : null,
    hint.fallback ? h('div', { class: 'muted small', text: 'Style scoring was unavailable; this hint is a random legal fallback.' }) : null,
    h('div', { class: 'muted small', text: hint.note || '' }),
  );
}

function renderBoard(state) {
  if (!boardView) return;
  const moves = state.moves || [];
  const last = moves.length ? moves[moves.length - 1] : null;
  // Show the latest Stockfish rating on the board for both the player's last
  // move and the bot's last move (not only the bot's).
  const moveBadges = [];
  const addRatedMove = (m) => {
    if (!m) return;
    const norm = normalizeMove(m);
    const c = m.classification;
    if (norm && c && c.classified) {
      moveBadges.push({ from: norm.from, to: norm.to, label: c.label, title: classificationTitle(c) });
    }
  };
  addRatedMove([...moves].reverse().find((m) => m.by === 'player'));
  addRatedMove([...moves].reverse().find((m) => m.by === 'bot'));

  const show = {
    fen: state.fen,
    orientation: orientation(),
    inCheck: state.inCheck,
    legalMoves: state.legalMoves || [],
    selected,
    lastMove: normalizeMove(last),
    hint: hint ? { from: hint.from, to: hint.to } : null,
    moveBadges,
    prefs,
    disabled: !(playerTurn() && !busy && !transitioning && state.status === 'active'),
    focusSq: null,
  };
  boardView.render(show);
}

function renderButtons(state) {
  const active = state.status === 'active';
  const myTurn = playerTurn();
  const inactive = busy || transitioning;
  $('btn-hint').disabled = !(active && myTurn && !inactive);
  const hasPlayerMove = (state.moves || []).some((m) => m.by === 'player');
  const allowUndo = !!state.settings?.allowUndo;
  const undoBtn = $('btn-undo');
  undoBtn.disabled = !(active && myTurn && allowUndo && hasPlayerMove && !inactive);
  undoBtn.title = allowUndo
    ? 'Undo your last move and the bot reply. Using undo marks this game as practice (excluded from statistics).'
    : 'Undo was disabled for this game. Tick “Allow practice undo” before starting a new game to enable it.';
  $('btn-draw').disabled = !(active && !inactive && !state.pendingDrawOffer);
  $('btn-resign').disabled = !(active && !inactive);
  $('btn-new-game-top').disabled = inactive || starting;
  $('btn-accept-draw').disabled = inactive;
  $('btn-decline-draw').disabled = inactive;
}

function renderState(state, { syncClock = false, deferBoard = false, deferEval = false } = {}) {
  game = state;
  // Drop a selection that is no longer a legal origin.
  if (selected && !(state.legalMoves || []).some((m) => m.startsWith(selected))) selected = '';
  if (!playerTurn()) selected = '';
  emptyShown = false;
  $('game-empty').hidden = true;
  $('game-loading').hidden = true;
  $('game-area').hidden = false;

  $('opponent-name').textContent = modelDisplayName();
  const s = state.settings || {};
  $('opponent-sub').textContent = `Style of ${state.model?.player || '?'} · strength ${s.strength}/10 · randomness ${s.randomness} · analysis depth ${s.analysisDepth || 'off'}`;
  $('player-name').textContent = 'You';
  $('player-sub').textContent = `Playing ${state.playerColor}${state.model?.id ? ` · vs model ${state.model.id}` : ''}`;

  // Clocks: only resynchronise from a freshly received server state. Local
  // re-renders (selecting a piece, showing a hint) must keep the running base,
  // otherwise the displayed clock would jump back by the elapsed time.
  if (syncClock) setupClockBase(state);
  tickClocks();

  renderStatus(state);
  if (!deferBoard) renderBoard(state);
  if (!deferEval) renderEvalBar(state);
  renderMoveList(state);
  renderBadgeArea(state);
  renderCaptured(state);
  renderHintArea();
  renderResultPanel(state);
  renderButtons(state);

  const drawOffer = $('draw-offer');
  drawOffer.hidden = !state.pendingDrawOffer;
  if (state.pendingDrawOffer) {
    drawOffer.querySelector('strong').textContent = `${modelDisplayName()} offers a draw.`;
  }

  const analysisNote = $('analysis-note');
  const errs = state.analysis?.errors || [];
  if (!state.analysis?.enabled) {
    analysisNote.textContent = 'Engine analysis is off (depth 0): moves are labelled Unclassified.';
  } else if (state.status === 'finished' && state.summary?.note) {
    analysisNote.textContent = state.summary.note;
  } else {
    analysisNote.textContent = `Stockfish analysis at depth ${state.analysis.depth} labels your moves and the bot's moves after each move.`;
  }
  if (errs.length) analysisNote.textContent += ` Analysis errors: ${errs.join('; ')}`;

  const banner = $('board-banner');
  banner.hidden = true;
  banner.textContent = '';

  // Sound & message on transitions into a finished game.
  if (state.status !== lastStatus) {
    if (state.status === 'finished' && lastStatus === 'active') {
      beep(state.winner === 'player' ? 740 : 300, 180, 'triangle', 0.05);
    }
    lastStatus = state.status;
  }
  lastMoveCount = (state.moves || []).length;
  if (state.status === 'active') {
    if (playerTurn()) {
      if (!state.pendingDrawOffer) setMessage('');
    } else {
      setMessage(`${modelDisplayName()} is choosing a move…`);
    }
  } else {
    setMessage(resultSentence(state));
  }
  startClockTicker();
}

// Play one or more new plies in order using the server-provided intermediate
// FENs (a POST /move response contains both the player's move and the bot's
// reply), sliding each moved piece smoothly from source to destination.
async function animateIncomingMoves(moves, state) {
  if (!boardView || !moves.length || prefersReducedMotion()) return;
  for (const m of moves) {
    const norm = normalizeMove(m);
    if (!norm || !m.fenAfter) continue;
    const c = m.classification;
    const ev = evaluationFromMove(m);
    if (ev) renderEvalBar(state, ev);
    await boardView.render({
      fen: m.fenAfter,
      orientation: orientationFor(state.playerColor),
      inCheck: false,
      legalMoves: [],
      selected: '',
      lastMove: norm,
      hint: null,
      moveBadges: c && c.classified ? [{ to: norm.to, label: c.label, title: classificationTitle(c) }] : [],
      prefs,
      disabled: true,
      animateMove: { from: norm.from, to: norm.to },
    });
  }
}

async function handleNewState(state, { sound = false, newGame = false } = {}) {
  const sameGame = !!game && game.id === state.id && !newGame;
  if (!sameGame) {
    selected = '';
    hint = null;
    lastMoveCount = 0;
    lastStatus = '';
  }
  const prevPlies = sameGame ? lastMoveCount : 0;
  const prevStatus = sameGame ? lastStatus : '';
  const nextPlies = (state.moves || []).length;
  const newMoves = sameGame && nextPlies > prevPlies ? state.moves.slice(prevPlies) : [];
  // If the bot opens the game (player chose Black/random as Black), slide its
  // first move in from the initial position as well.
  const openingMoves = !sameGame && nextPlies > 0 ? (state.moves || []).slice(0) : [];
  const movesToAnimate = sameGame ? newMoves : openingMoves;
  const animate = movesToAnimate.length > 0 && !prefersReducedMotion();
  if (animate) transitioning = true;
  renderState(state, { syncClock: true, deferBoard: animate, deferEval: animate });
  if (animate && !sameGame && boardView) {
    renderEvalBar(state, {
      available: true, source: 'start', whiteWinPct: 50, blackWinPct: 50,
      whiteCp: 0, mateForWhite: 0, depth: 0,
    });
    boardView.render({
      fen: START_FEN,
      orientation: orientationFor(state.playerColor),
      inCheck: false,
      legalMoves: [],
      selected: '',
      lastMove: null,
      hint: null,
      moveBadges: [],
      prefs,
      disabled: true,
      focusSq: null,
    });
  }
  if (sound && nextPlies > prevPlies && sameGame) {
    const lastMove = state.moves[nextPlies - 1];
    const isPlayer = lastMove && lastMove.by === 'player';
    beep(isPlayer ? 560 : 420, 60, 'sine', 0.035);
  }
  if (animate) {
    try {
      await animateIncomingMoves(movesToAnimate, state);
    } finally {
      transitioning = false;
    }
    if (game && game.id === state.id) {
      renderBoard(game);
      renderButtons(game);
      renderEvalBar(game);
    }
  }
  if (prevStatus === 'active' && state.status === 'finished') {
    // renderState already handled the game-over tone using lastStatus, which is
    // updated inside renderState; nothing more to do here.
  }
}

// ---------------------------------------------------------------------------
// Empty / loading states
// ---------------------------------------------------------------------------
function showEmptyState() {
  emptyShown = true;
  game = null;
  clockBase = null;
  selected = '';
  hint = null;
  const empty = $('game-empty');
  empty.hidden = false;
  $('game-loading').hidden = true;
  $('game-area').hidden = true;
  $('result-panel').hidden = true;
  $('draw-offer').hidden = true;
  $('opponent-name').textContent = 'Bot';
  $('opponent-sub').textContent = '';
  $('player-name').textContent = 'You';
  $('player-sub').textContent = '';
  $('badge-area').hidden = true;
  $('hint-result').hidden = true;
  clear($('badge-area'));
  clear($('hint-result'));

  // The placeholder adapts to what is actually missing. No game or clock is
  // started until the player explicitly presses Start game.
  const h2 = empty.querySelector('h2');
  const p = empty.querySelector('p');
  const btn = $('btn-empty-go-train');
  const engineOk = !!appState.info?.engine?.available;
  if (appState.info && !engineOk) {
    h2.textContent = 'Stockfish is not available';
    p.textContent = 'OpenKnight delegates all chess rules and legal moves to Stockfish. Install or configure the engine in Settings, then come back to start a game.';
    btn.textContent = 'Open Settings';
    $('status-title').textContent = 'Stockfish missing';
    $('status-detail').textContent = 'Configure a Stockfish executable in the Settings tab to enable play.';
  } else if (!appState.models.length) {
    h2.textContent = 'No style model available yet';
    p.textContent = 'OpenKnight needs a trained style model to play against. Load the bundled sample data and train a model, import a .oknm file, or start with a fresh data folder to use the seeded sample model.';
    btn.textContent = 'Go to Train & Data';
    $('status-title').textContent = 'No style model yet';
    $('status-detail').textContent = 'Train or import a style model, then start a game from the New game form.';
  } else {
    h2.textContent = 'Ready to play';
    p.textContent = 'Pick a style model, colour, time control and settings below, then press Start game. Your clock only starts when you do.';
    btn.textContent = 'Start game';
    $('status-title').textContent = 'No game yet';
    $('status-detail').textContent = 'Choose your settings in the New game form, then press Start game.';
  }
  clear($('move-list'));
  $('moves-count').textContent = '';
  $('analysis-note').textContent = '';
  renderEvalBar(null);
  renderClockElement($('clock-player'), 'white');
  renderClockElement($('clock-opponent'), 'black');
}

function onEmptyAction() {
  if (appState.info && !appState.info.engine?.available) {
    emit('ok:switch-tab', 'settings');
    return;
  }
  if (!appState.models.length) {
    emit('ok:switch-tab', 'train');
    return;
  }
  $('new-game-card').open = true;
  $('new-game-card').scrollIntoView({ behavior: 'smooth', block: 'nearest' });
  startNewGame(null);
}

function showLoading(text = 'Starting game…') {
  $('game-empty').hidden = true;
  $('game-area').hidden = true;
  const loading = $('game-loading');
  loading.hidden = false;
  const p = loading.querySelector('p');
  if (p) p.textContent = text;
}

// ---------------------------------------------------------------------------
// Board interactions
// ---------------------------------------------------------------------------
function ownPieceAt(squareName, state) {
  const board = parseFenBoard(state.fen);
  const idx = squareIndex(squareName);
  if (idx < 0) return null;
  const p = board[idx];
  if (!p) return null;
  const myColorChar = state.playerColor === 'white' ? 'w' : 'b';
  return p.color === myColorChar ? p : null;
}

async function sendMove(from, to, promotion = '') {
  if (!game || busy || transitioning) return;
  busy = true;
  selected = '';
  hint = null;
  renderState(game);
  setMessage('Sending move…');
  try {
    const body = { from, to };
    if (promotion) body.promotion = promotion;
    const st = await post(`/api/game/${game.id}/move`, body);
    busy = false;
    await handleNewState(st, { sound: true });
  } catch (err) {
    busy = false;
    selected = '';
    setMessage(err.message, 'error');
    toast(err.message, 'error', 5000);
    try {
      const st = await get(`/api/game/${game.id}`);
      handleNewState(st, { sound: false });
      setMessage(err.message, 'error');
    } catch { /* game may be gone */ }
  }
}

function openPromotionDialog(from, to, candidates) {
  const colorClass = game.playerColor === 'white' ? 'w' : 'b';
  const glyphs = prefs.pieceSet === 'outline' && game.playerColor === 'white' ? OUTLINE_GLYPHS : SOLID_GLYPHS;
  const choices = ['q', 'r', 'b', 'n'];
  const grid = h('div', { class: 'promo-grid' }, choices.map((p) => h('button', {
    type: 'button',
    title: `Promote to ${p === 'q' ? 'queen' : p === 'r' ? 'rook' : p === 'b' ? 'bishop' : 'knight'}`,
    'aria-label': `Promote to ${p}`,
    onClick: () => { modal.close(true); sendMove(from, to, p); },
    style: `color:${colorClass === 'w' ? '#ffffff' : '#10141f'};text-shadow:0 0 2px ${colorClass === 'w' ? '#0b0f18' : '#e7ecf7'}`,
  }, glyphs[p])));
  const modal = openModal({
    title: 'Choose a promotion piece',
    content: [h('p', { class: 'muted small', text: 'Your pawn reaches the last rank. Pick the piece it becomes.' }), grid],
    actions: [{ label: 'Cancel', kind: 'ghost', onClick: () => { selected = ''; renderBoard(game); } }],
    onClose: () => { if (selected) { selected = ''; if (game) renderBoard(game); } },
  });
}

function onSquareClick(name) {
  if (!game || busy || starting || transitioning) return;
  if (game.status !== 'active') {
    setMessage('The game is over. Start a rematch or a new game below.');
    return;
  }
  if (!playerTurn()) {
    setMessage(`It is ${modelDisplayName()}'s turn.`);
    return;
  }
  const state = game;
  if (selected) {
    const candidates = (state.legalMoves || []).filter((m) => m.startsWith(selected + name));
    if (candidates.length) {
      if (candidates.some((m) => m.length === 5)) {
        openPromotionDialog(selected, name, candidates);
        return;
      }
      sendMove(selected, name, '');
      return;
    }
  }
  const own = ownPieceAt(name, state);
  if (own) {
    if ((state.legalMoves || []).some((m) => m.startsWith(name))) {
      selected = name;
      hint = null;
      setMessage('');
      renderState(state);
    } else {
      selected = '';
      renderState(state);
      setMessage('That piece has no legal moves right now.', 'error');
    }
    return;
  }
  if (selected) {
    selected = '';
    renderState(state);
  }
}

function onBoardEscape() {
  if (selected) {
    selected = '';
    if (game) renderState(game);
  }
}

// ---------------------------------------------------------------------------
// New game
// ---------------------------------------------------------------------------
function parseTimeControl(value) {
  const [a, b] = String(value || '0+0').split('+').map((x) => parseInt(x, 10));
  return { initialSec: Number.isFinite(a) ? a : 0, incrementSec: Number.isFinite(b) ? b : 0 };
}

function syncPlayInputsFromPrefs() {
  const p = prefs.play;
  if ($('ng-color').querySelector(`option[value="${p.playerColor}"]`)) $('ng-color').value = p.playerColor;
  if ($('ng-time').querySelector(`option[value="${p.timeControl}"]`)) $('ng-time').value = p.timeControl;
  $('ng-strength').value = p.strength;
  $('ng-strength-out').textContent = String(p.strength);
  $('ng-randomness').value = p.randomness;
  $('ng-randomness-out').textContent = String(p.randomness);
  $('ng-delay').value = p.moveDelayMs;
  $('ng-depth').value = p.analysisDepth;
  $('ng-undo').checked = !!p.allowUndo;
  const t = p.thresholds || {};
  $('th-best').value = t.best;
  $('th-great').value = t.great;
  $('th-good').value = t.good;
  $('th-inaccuracy').value = t.inaccuracy;
  $('th-mistake').value = t.mistake;
  $('th-brilliant').value = t.brilliant;
}

function readPlayInputs() {
  const num = (id, label, { int = false, min = -Infinity, max = Infinity } = {}) => {
    const raw = $(id).value.trim();
    const n = Number(raw);
    if (raw === '' || !Number.isFinite(n)) throw new Error(`${label} must be a number.`);
    if (int && !Number.isInteger(n)) throw new Error(`${label} must be a whole number.`);
    if (n < min || n > max) throw new Error(`${label} must be between ${min} and ${max}.`);
    return n;
  };
  const tc = parseTimeControl($('ng-time').value);
  const settings = {
    strength: num('ng-strength', 'Strength', { int: true, min: 1, max: 10 }),
    randomness: num('ng-randomness', 'Randomness', { min: 0, max: 2 }),
    moveDelayMs: num('ng-delay', 'Move delay', { int: true, min: 0, max: 5000 }),
    analysisDepth: num('ng-depth', 'Analysis depth', { int: true, min: 0, max: 20 }),
    allowUndo: $('ng-undo').checked,
    thresholds: {
      best: num('th-best', 'Best threshold', { min: 0, max: 100 }),
      great: num('th-great', 'Great threshold', { min: 0, max: 100 }),
      good: num('th-good', 'Good threshold', { min: 0, max: 100 }),
      inaccuracy: num('th-inaccuracy', 'Inaccuracy threshold', { min: 0, max: 100 }),
      mistake: num('th-mistake', 'Mistake threshold', { min: 0, max: 100 }),
      brilliant: num('th-brilliant', 'Brilliant threshold', { min: 0, max: 100 }),
    },
  };
  return {
    modelId: $('ng-model').value,
    playerColor: $('ng-color').value,
    settings,
    timeControl: tc,
    ui: { playerColor: $('ng-color').value, timeControl: $('ng-time').value, ...settings },
  };
}

async function startNewGame(e, opts = {}) {
  if (e) e.preventDefault();
  if (starting || busy || transitioning) return;
  const errEl = $('ng-error');
  errEl.textContent = '';
  if (!appState.info?.engine?.available) {
    errEl.textContent = 'Stockfish is not available. Install/configure it in the Settings tab before playing.';
    return;
  }
  let body;
  try {
    body = readPlayInputs();
    if (!body.modelId) throw new Error('Choose a style model (train one, load the sample, or import a .nom file).');
    if (opts.modelId) body.modelId = opts.modelId;
    if (opts.auto) {
      // Auto-start from prefs without touching the model select's default order.
      const model = appState.models.find((m) => m.id === body.modelId);
      if (!model) throw new Error('No style model available.');
    }
  } catch (err) {
    if (!opts.auto) {
      errEl.textContent = err.message;
      toast(err.message, 'error');
    }
    return;
  }

  starting = true;
  const btn = $('ng-start');
  btn.disabled = true;
  showLoading('Starting game…');
  try {
    const st = await post('/api/game/new', body);
    starting = false;
    btn.disabled = false;
    selected = '';
    hint = null;
    lastMoveCount = 0;
    lastStatus = '';
    // Remember non-secret UI choices for next time.
    prefs.play = {
      modelId: opts.modelId || body.modelId,
      ...body.ui,
    };
    savePrefs();
    handleNewState(st, { sound: false, newGame: true });
    if (!opts.auto) toast('New game started.', 'ok', 2500);
  } catch (err) {
    starting = false;
    btn.disabled = false;
    showLoading('');
    $('game-loading').hidden = true;
    if (game) {
      $('game-area').hidden = false;
      renderState(game);
    } else {
      $('game-empty').hidden = appState.models.length > 0;
    }
    errEl.textContent = err.message;
    toast(err.message, 'error', 6000);
  }
}

// ---------------------------------------------------------------------------
// Actions: hint, undo, draw, resign
// ---------------------------------------------------------------------------
async function doHint() {
  if (!game || busy || transitioning) return;
  busy = true;
  renderButtons(game);
  try {
    const res = await post(`/api/game/${game.id}/hint`, {});
    busy = false;
    hint = res;
    renderState(game);
    setMessage(`Hint: ${res.san} (${res.from}→${res.to}) — ${res.source === 'style-model' ? 'style model favourite' : 'random legal fallback'}.`);
  } catch (err) {
    busy = false;
    renderButtons(game);
    setMessage(err.message, 'error');
    toast(err.message, 'error');
  }
}

async function doUndo() {
  if (!game || busy || transitioning) return;
  busy = true;
  renderButtons(game);
  try {
    const st = await post(`/api/game/${game.id}/undo`, {});
    busy = false;
    selected = '';
    hint = null;
    renderState(st);
    setMessage('Move undone. This game is now a practice game and is excluded from statistics by default.');
    toast('Move undone — game marked as practice.', 'ok', 3200);
  } catch (err) {
    busy = false;
    renderButtons(game);
    setMessage(err.message, 'error');
    toast(err.message, 'error');
  }
}

async function doDrawOffer() {
  if (!game || busy || transitioning) return;
  busy = true;
  renderButtons(game);
  try {
    const res = await post(`/api/game/${game.id}/draw`, { action: 'offer' });
    busy = false;
    if (res.state) handleNewState(res.state, { sound: res.accepted });
    setMessage(res.message || (res.accepted ? 'Draw agreed.' : 'Draw offer declined.'), res.accepted ? '' : '');
    toast(res.message || 'Draw offer sent.', res.accepted ? 'ok' : 'info', 4500);
  } catch (err) {
    busy = false;
    renderButtons(game);
    setMessage(err.message, 'error');
    toast(err.message, 'error');
  }
}

async function answerDraw(accept) {
  if (!game || busy || transitioning) return;
  busy = true;
  renderButtons(game);
  try {
    const res = await post(`/api/game/${game.id}/draw`, { action: accept ? 'accept' : 'decline' });
    busy = false;
    if (res.state) handleNewState(res.state, { sound: res.accepted });
    setMessage(res.message || '');
    toast(res.message || (accept ? 'Draw accepted.' : 'Draw declined.'), accept ? 'ok' : 'info');
  } catch (err) {
    busy = false;
    renderButtons(game);
    toast(err.message, 'error');
  }
}

async function doResign() {
  if (!game || busy || transitioning || game.status !== 'active') return;
  const ok = await confirmDialog({
    title: 'Resign this game?',
    message: `You are playing ${game.playerColor} against ${modelDisplayName()}. Resigning ends the game immediately as a win for the bot and records it in your statistics (unless it is already a practice game).`,
    confirmLabel: 'Resign', cancelLabel: 'Keep playing', danger: true,
  });
  if (!ok || !game || game.status !== 'active') return;
  busy = true;
  renderButtons(game);
  try {
    const st = await post(`/api/game/${game.id}/resign`, { confirm: true });
    busy = false;
    handleNewState(st, { sound: true });
    toast('You resigned. The game is over.', 'info');
  } catch (err) {
    busy = false;
    renderButtons(game);
    toast(err.message, 'error');
  }
}

// ---------------------------------------------------------------------------
// Models / boot helpers
// ---------------------------------------------------------------------------
export function refreshPlayModels() {
  const sel = $('ng-model');
  const models = appState.models;
  const prev = sel.value;
  const preferred = game?.model?.id || prev || prefs.play.modelId;
  setChildren(sel,
    ...models.map((m) => h('option', { value: m.id, text: `${m.name} · ${m.player || '?'} · hidden ${m.hidden}` })),
  );
  if (!models.length) {
    sel.appendChild(h('option', { value: '', text: '— no style models yet —' }));
    sel.value = '';
    setNewGameAvailability(false);
    if (!game || game.status !== 'active') showEmptyState();
    return;
  }
  if (models.some((m) => m.id === preferred)) sel.value = preferred;
  else sel.value = models[0].id;
  setNewGameAvailability(true);
  // With models available but no game yet, show the "Ready to play" placeholder;
  // starting a game (and its clock) is always an explicit user action.
  if (!game && !starting && !busy) showEmptyState();
}

function setNewGameAvailability(ok) {
  const engineOk = !!appState.info?.engine?.available;
  $('ng-start').disabled = !ok || !engineOk || starting;
  $('ng-error').textContent = !engineOk && appState.info
    ? 'Stockfish is not available. Install or configure it in Settings before playing.'
    : (!ok ? 'Train a model or load the bundled sample first.' : '');
}

// Keeps the Play placeholder in sync with model/engine availability without
// ever auto-starting a game (and therefore never starting a clock by itself).
export function syncPlayIdleState() {
  if (game) {
    setNewGameAvailability(appState.models.length > 0);
    return;
  }
  showEmptyState();
}

export async function playWithModel(modelId) {
  emit('ok:switch-tab', 'play');
  if (!appState.models.some((m) => m.id === modelId)) {
    await refreshPlayModels();
  }
  if (!appState.models.some((m) => m.id === modelId)) {
    toast('That model is no longer available.', 'error');
    return;
  }
  $('ng-model').value = modelId;
  emit('ok:switch-tab', 'play');
  startNewGame(null, { modelId });
}

export function initPlay() {
  boardView = new BoardView($('board'), { onSquare: onSquareClick, onEscape: onBoardEscape });

  syncPlayInputsFromPrefs();
  $('ng-strength').addEventListener('input', (e) => { $('ng-strength-out').textContent = e.target.value; });
  $('ng-randomness').addEventListener('input', (e) => { $('ng-randomness-out').textContent = e.target.value; });
  $('new-game-form').addEventListener('submit', (e) => startNewGame(e));
  $('btn-empty-go-train').addEventListener('click', onEmptyAction);
  $('btn-hint').addEventListener('click', doHint);
  $('btn-undo').addEventListener('click', doUndo);
  $('btn-flip').addEventListener('click', flipBoard);
  $('btn-draw').addEventListener('click', doDrawOffer);
  $('btn-accept-draw').addEventListener('click', () => answerDraw(true));
  $('btn-decline-draw').addEventListener('click', () => answerDraw(false));
  $('btn-resign').addEventListener('click', doResign);
  $('btn-new-game-top').addEventListener('click', () => {
    $('new-game-card').open = true;
    $('new-game-card').scrollIntoView({ behavior: 'smooth', block: 'nearest' });
    $('ng-model').focus({ preventScroll: true });
  });

  // Play shortcuts (ignored while typing, when a modal is open, or on other tabs).
  window.addEventListener('keydown', (e) => {
    if (e.defaultPrevented || e.ctrlKey || e.metaKey || e.altKey) return;
    const target = e.target;
    if (target && (target.tagName === 'INPUT' || target.tagName === 'TEXTAREA' || target.tagName === 'SELECT' || target.isContentEditable)) return;
    if ($('panel-play').hidden || transitioning || document.querySelector('.modal-backdrop')) return;
    const key = e.key.length === 1 ? e.key.toLowerCase() : e.key;
    if (key === 'Escape') {
      if (selected) { selected = ''; if (game) renderState(game); }
    } else if (key === 'f') {
      e.preventDefault();
      flipBoard();
    } else if (key === 'h') {
      if (!$('btn-hint').disabled) { e.preventDefault(); doHint(); }
    } else if (key === 'u') {
      if (!$('btn-undo').disabled) { e.preventDefault(); doUndo(); }
    }
  });

  on('ok:prefs', () => { if (game) renderState(game); });
  on('ok:models', () => refreshPlayModels());
  on('ok:play-model', (id) => { playWithModel(id); });

  startClockTicker();
  showEmptyState();
}
