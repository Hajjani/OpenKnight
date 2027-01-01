// Chessboard view. All legality data comes from the server (Stockfish); this
// module only renders pieces, highlights, coordinates and keyboard navigation.
import { h, moveIconSymbol } from './dom.js';

export const FILES = 'abcdefgh';
export const SOLID_GLYPHS = { k: '♚', q: '♛', r: '♜', b: '♝', n: '♞', p: '♟' };
export const OUTLINE_GLYPHS = { k: '♔', q: '♕', r: '♖', b: '♗', n: '♘', p: '♙' };
const PIECE_NAMES = { k: 'king', q: 'queen', r: 'rook', b: 'bishop', n: 'knight', p: 'pawn' };
export const MOVE_ANIM_MS = 260;

export function squareIndex(name) {
  if (!name || name.length < 2) return -1;
  const f = name.charCodeAt(0) - 97;
  const r = Number(name[1]) - 1;
  if (f < 0 || f > 7 || r < 0 || r > 7) return -1;
  return r * 8 + f;
}

export function squareName(sq) {
  return FILES[sq & 7] + String((sq >> 3) + 1);
}

// Parses the piece-placement field of a FEN into an Array(64) indexed a1=0..h8=63.
export function parseFenBoard(fen) {
  const board = new Array(64).fill(null);
  const placement = String(fen || '').split(' ')[0];
  let rank = 7, file = 0;
  for (const ch of placement) {
    if (ch === '/') { rank--; file = 0; continue; }
    if (ch >= '1' && ch <= '9') { file += Number(ch); continue; }
    const lower = ch.toLowerCase();
    if (!(lower in SOLID_GLYPHS) || rank < 0 || rank > 7 || file < 0 || file > 7) continue;
    board[rank * 8 + file] = { color: ch === lower ? 'b' : 'w', type: lower };
    file++;
  }
  return board;
}

export function sideToMove(fen) {
  const parts = String(fen || '').split(' ');
  return parts[1] === 'b' ? 'black' : 'white';
}

export function glyphFor(piece, prefPieceSet) {
  const outlineWhite = prefPieceSet === 'outline' && piece.color === 'w';
  return (outlineWhite ? OUTLINE_GLYPHS : SOLID_GLYPHS)[piece.type];
}

export class BoardView {
  constructor(root, { onSquare, onEscape } = {}) {
    this.root = root;
    this.onSquare = onSquare || (() => {});
    this.onEscape = onEscape || (() => {});
    this.state = null;
    this.orientation = 'white';
    this.focusSqName = null;
    root.addEventListener('keydown', (e) => this.handleKey(e));
  }

  focusSquare(name) {
    if (!name) return;
    this.focusSqName = name;
    const btn = this.root.querySelector(`[data-square="${name}"]`);
    if (btn) {
      try { btn.focus({ preventScroll: true }); } catch { btn.focus(); }
    }
  }

  render(state) {
    this.state = state;
    this.orientation = state.orientation === 'black' ? 'black' : 'white';
    const prefs = state.prefs || {};
    const showCoords = prefs.showCoordinates !== false;
    const highlightLegal = prefs.highlightLegal !== false;
    const board = parseFenBoard(state.fen);
    const whiteOrient = this.orientation === 'white';

    if (state.focusSq && squareIndex(state.focusSq) >= 0) this.focusSqName = state.focusSq;
    if (!this.focusSqName || squareIndex(this.focusSqName) < 0) {
      this.focusSqName = whiteOrient ? 'a1' : 'h8';
    }

    // King in check highlight.
    let checkSq = null;
    if (state.inCheck) {
      const stm = sideToMove(state.fen);
      const kingChar = stm === 'white' ? 'w' : 'b';
      for (let i = 0; i < 64; i++) {
        const p = board[i];
        if (p && p.type === 'k' && p.color === kingChar) { checkSq = squareName(i); break; }
      }
    }

    // Legal destinations for the selected square.
    const targets = new Map();
    const selected = state.selected || '';
    if (selected && highlightLegal) {
      for (const mv of state.legalMoves || []) {
        if (mv.length >= 4 && mv.startsWith(selected)) {
          const to = mv.slice(2, 4);
          if (!targets.has(to)) targets.set(to, { capture: !!board[squareIndex(to)], promotes: mv.length === 5 });
        }
      }
    }

    const lastSquares = state.lastMove ? new Set([state.lastMove.from, state.lastMove.to]) : new Set();
    const hintSquares = state.hint ? new Set([state.hint.from, state.hint.to]) : new Set();
    const badgeBySquare = new Map();
    for (const b of state.moveBadges || []) {
      if (b && b.to && b.label) badgeBySquare.set(b.to, b);
    }

    const hadFocus = this.root.contains(document.activeElement);
    this.root.classList.toggle('no-coords', !showCoords);
    this.root.classList.toggle('locked', !!state.disabled);

    const frag = document.createDocumentFragment();
    for (let row = 0; row < 8; row++) {
      for (let col = 0; col < 8; col++) {
        const rank = whiteOrient ? 7 - row : row;
        const file = whiteOrient ? col : 7 - col;
        const sq = rank * 8 + file;
        const name = FILES[file] + String(rank + 1);
        const isLight = (file + rank) % 2 === 1;
        const cls = ['sq', isLight ? 'light' : 'dark'];
        if (selected === name) cls.push('selected');
        if (lastSquares.has(name)) cls.push('last-move');
        if (checkSq === name) cls.push('in-check');
        if (hintSquares.has(name)) cls.push(name === state.hint.from ? 'hint-from' : 'hint-to');
        if (badgeBySquare.has(name)) cls.push('rated-move');
        const target = targets.get(name);
        const piece = board[sq];
        if (target && !piece) cls.push('target-empty');

        const btn = document.createElement('button');
        btn.type = 'button';
        btn.className = cls.join(' ');
        btn.dataset.square = name;
        btn.tabIndex = name === this.focusSqName ? 0 : -1;
        btn.setAttribute('role', 'gridcell');
        btn.setAttribute('aria-label', this.describeSquare(name, piece, selected === name, !!target, checkSq === name));
        if (state.disabled) btn.setAttribute('aria-disabled', 'true');

        if (piece) {
          btn.appendChild(h('span', {
            class: `piece ${piece.color} glyph-${piece.type}`,
            'aria-hidden': 'true',
            text: glyphFor(piece, prefs.pieceSet),
            dataset: { glyph: (piece.color === 'w' && prefs.pieceSet === 'outline' ? OUTLINE_GLYPHS : SOLID_GLYPHS)[piece.type] },
          }));
        }
        if (target) {
          btn.appendChild(h('span', { class: target.capture ? 'ring' : 'dot', 'aria-hidden': 'true' }));
        }
        // Non-obstructive symbol badge next to each player's/bot's latest rated move.
        const moveBadge = badgeBySquare.get(name);
        if (moveBadge) {
          btn.appendChild(h('span', {
            class: `badge move-badge ${moveBadge.label}`,
            'aria-hidden': 'true',
            title: moveBadge.title || moveBadge.label,
            text: moveIconSymbol(moveBadge.label),
          }));
        }
        if (showCoords) {
          if (row === 7) btn.appendChild(h('span', { class: 'coord file', 'aria-hidden': 'true', text: FILES[file] }));
          if (col === 0) btn.appendChild(h('span', { class: 'coord rank', 'aria-hidden': 'true', text: String(rank + 1) }));
        }
        btn.addEventListener('click', () => {
          this.focusSqName = name;
          this.onSquare(name);
        });
        frag.appendChild(btn);
      }
    }
    this.root.replaceChildren(frag);
    if (hadFocus) {
      const btn = this.root.querySelector(`[data-square="${this.focusSqName}"]`);
      if (btn) {
        try { btn.focus({ preventScroll: true }); } catch { /* ignore */ }
      }
    }
    if (state.animateMove) return this.animateMove(state.animateMove);
    return Promise.resolve();
  }

  // Smoothly slides the moved piece from its source square to its destination
  // using a floating overlay above the whole board. Called on a rendered
  // intermediate FEN, so captures/promotions are already reflected and the
  // piece at the destination is the one that moved. Returns a Promise that
  // resolves once the slide finishes.
  async animateMove(move) {
    if (!move || !move.from || !move.to) return;
    if (window.matchMedia && window.matchMedia('(prefers-reduced-motion: reduce)').matches) return;
    const dest = this.root.querySelector(`[data-square="${move.to}"]`);
    const piece = dest && dest.querySelector('.piece');
    if (!dest || !piece) return;

    piece.style.visibility = 'hidden';
    const jobs = [this.animateGhostMove(move.from, move.to, piece)];

    // Castling: the king slides two files; move the corresponding rook too.
    const fromFile = move.from.charCodeAt(0) - 97;
    const toFile = move.to.charCodeAt(0) - 97;
    if (Math.abs(fromFile - toFile) === 2 && piece.classList.contains('glyph-k')) {
      const rank = move.from[1];
      const rookFrom = (toFile > fromFile ? 'h' : 'a') + rank;
      const rookTo = (toFile > fromFile ? 'f' : 'd') + rank;
      const rookDest = this.root.querySelector(`[data-square="${rookTo}"]`);
      const rookPiece = rookDest && rookDest.querySelector('.piece');
      if (rookPiece) {
        rookPiece.style.visibility = 'hidden';
        jobs.push(this.animateGhostMove(rookFrom, rookTo, rookPiece));
      }
    }

    await Promise.all(jobs);
    piece.style.visibility = '';
  }

  animateGhostMove(fromName, toName, pieceNode) {
    const fromBtn = this.root.querySelector(`[data-square="${fromName}"]`);
    const toBtn = this.root.querySelector(`[data-square="${toName}"]`);
    if (!fromBtn || !toBtn || !pieceNode) return Promise.resolve();
    const rootRect = this.root.getBoundingClientRect();
    const originX = rootRect.left + this.root.clientLeft;
    const originY = rootRect.top + this.root.clientTop;
    const fromRect = fromBtn.getBoundingClientRect();
    const toRect = toBtn.getBoundingClientRect();
    const dx = toRect.left - fromRect.left;
    const dy = toRect.top - fromRect.top;

    const ghost = document.createElement('div');
    ghost.className = 'sq board-ghost';
    ghost.setAttribute('aria-hidden', 'true');
    ghost.style.left = `${fromRect.left - originX}px`;
    ghost.style.top = `${fromRect.top - originY}px`;
    ghost.style.width = `${fromRect.width}px`;
    ghost.style.height = `${fromRect.height}px`;
    const clone = pieceNode.cloneNode(true);
    clone.style.visibility = 'visible';
    ghost.appendChild(clone);
    this.root.appendChild(ghost);

    const cleanup = () => {
      if (ghost.parentNode === this.root) this.root.removeChild(ghost);
    };
    const duration = MOVE_ANIM_MS;
    if (typeof ghost.animate === 'function') {
      const anim = ghost.animate(
        [{ transform: 'translate(0px, 0px)' }, { transform: `translate(${dx}px, ${dy}px)` }],
        { duration, easing: 'cubic-bezier(0.22, 0.8, 0.28, 1)', fill: 'forwards' },
      );
      return new Promise((resolve) => {
        let done = false;
        const finish = () => {
          if (done) return;
          done = true;
          cleanup();
          resolve();
        };
        if (anim && anim.finished && anim.finished.then) anim.finished.then(finish, finish);
        setTimeout(finish, duration + 60);
      });
    }
    ghost.style.transition = `transform ${duration}ms cubic-bezier(0.22, 0.8, 0.28, 1)`;
    ghost.style.transform = 'translate(0px, 0px)';
    requestAnimationFrame(() => { ghost.style.transform = `translate(${dx}px, ${dy}px)`; });
    return new Promise((resolve) => setTimeout(() => { cleanup(); resolve(); }, duration + 30));
  }

  describeSquare(name, piece, isSelected, isTarget, isCheck) {
    let desc = `${name}, `;
    if (piece) desc += `${piece.color === 'w' ? 'white' : 'black'} ${PIECE_NAMES[piece.type]}`;
    else desc += 'empty';
    if (isSelected) desc += ', selected';
    if (isTarget) desc += ', legal move target';
    if (isCheck) desc += ', king in check';
    return desc;
  }

  handleKey(e) {
    if (!this.state) return;
    const name = this.focusSqName || (this.orientation === 'white' ? 'a1' : 'h8');
    let file = name.charCodeAt(0) - 97;
    let rank = Number(name[1]) - 1;
    const white = this.orientation === 'white';
    let handled = true;
    switch (e.key) {
      case 'ArrowUp': rank += white ? 1 : -1; break;
      case 'ArrowDown': rank += white ? -1 : 1; break;
      case 'ArrowRight': file += white ? 1 : -1; break;
      case 'ArrowLeft': file += white ? -1 : 1; break;
      case 'Home': file = white ? 0 : 7; rank = white ? 0 : 7; break;
      case 'End': file = white ? 7 : 0; rank = white ? 7 : 0; break;
      case 'Escape':
        e.preventDefault();
        this.onEscape();
        return;
      default: handled = false;
    }
    if (!handled) return;
    e.preventDefault();
    file = Math.max(0, Math.min(7, file));
    rank = Math.max(0, Math.min(7, rank));
    this.focusSqName = FILES[file] + String(rank + 1);
    const btn = this.root.querySelector(`[data-square="${this.focusSqName}"]`);
    if (btn) {
      // Update roving tabindex immediately.
      for (const other of this.root.querySelectorAll('.sq')) other.tabIndex = -1;
      btn.tabIndex = 0;
      try { btn.focus({ preventScroll: true }); } catch { btn.focus(); }
    }
  }
}

// Counts pieces captured by each side from a FEN compared to the initial army.
// Promotions can make this approximate (missing pawns may be displayed as
// captured); it is a light UI helper only.
const START_COUNTS = { p: 8, n: 2, b: 2, r: 2, q: 1 };
export function capturedPieces(fen) {
  const board = parseFenBoard(fen);
  const counts = { w: { p: 0, n: 0, b: 0, r: 0, q: 0 }, b: { p: 0, n: 0, b: 0, r: 0, q: 0 } };
  for (const p of board) {
    if (p && p.type !== 'k') counts[p.color][p.type]++;
  }
  const capturedByWhite = [];  // black pieces missing
  const capturedByBlack = [];  // white pieces missing
  for (const t of ['q', 'r', 'b', 'n', 'p']) {
    for (let i = 0; i < Math.max(0, START_COUNTS[t] - counts.b[t]); i++) capturedByWhite.push({ color: 'b', type: t });
    for (let i = 0; i < Math.max(0, START_COUNTS[t] - counts.w[t]); i++) capturedByBlack.push({ color: 'w', type: t });
  }
  return { capturedByWhite, capturedByBlack };
}
