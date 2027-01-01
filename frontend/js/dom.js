// Tiny DOM helpers: element builder, modal, confirm dialog, toasts, formatters.

export function $(id) {
  const el = document.getElementById(id);
  if (!el) throw new Error(`Missing element #${id}`);
  return el;
}

export function h(tag, attrs, ...children) {
  const el = document.createElement(tag);
  if (attrs) {
    for (const [k, v] of Object.entries(attrs)) {
      if (v === null || v === undefined || v === false) continue;
      if (k === 'class') el.className = v;
      else if (k === 'dataset') Object.assign(el.dataset, v);
      else if (k === 'text') el.textContent = v;
      else if (k === 'html') el.innerHTML = v; // only for trusted static markup
      else if (k.startsWith('on') && typeof v === 'function') el.addEventListener(k.slice(2).toLowerCase(), v);
      else if (['role', 'for', 'style', 'aria-label', 'aria-live', 'aria-selected', 'aria-controls', 'aria-labelledby', 'aria-hidden', 'aria-checked', 'aria-expanded', 'colspan', 'spellcheck', 'autocomplete', 'inputmode'].includes(k)) {
        el.setAttribute(k, v === true ? '' : String(v));
      } else if (k in el) {
        try { el[k] = v; } catch { el.setAttribute(k, String(v)); }
      } else {
        el.setAttribute(k, v === true ? '' : String(v));
      }
    }
  }
  appendChildren(el, children);
  return el;
}

export function appendChildren(el, children) {
  for (const child of children) {
    if (child === null || child === undefined || child === false || child === true) continue;
    if (Array.isArray(child)) appendChildren(el, child);
    else if (child instanceof Node) el.appendChild(child);
    else el.appendChild(document.createTextNode(String(child)));
  }
  return el;
}

export function clear(el) {
  while (el.firstChild) el.removeChild(el.firstChild);
  return el;
}

export function setChildren(el, ...children) {
  clear(el);
  appendChildren(el, children);
  return el;
}

// Chess.com-style move rating symbols. The readable classification name stays
// in the tooltip/aria-label; the visible badge is the symbol only.
export const MOVE_ICON_SYMBOLS = {
  Brilliant: '!!',
  Great: '!',
  Best: '★',
  Good: '✓',
  Book: '📖',
  Inaccuracy: '?!',
  Mistake: '?',
  Blunder: '??',
  Unclassified: '–',
};

export function moveIconSymbol(label) {
  return MOVE_ICON_SYMBOLS[label] || '–';
}

export function badge(label, extraClass = '', title = '') {
  const symbol = moveIconSymbol(label);
  const readable = title || label;
  return h('span', {
    class: `badge ${label} ${extraClass}`.trim(),
    title: readable,
    'aria-label': label,
    role: 'img',
    text: symbol,
  });
}

// ---------------------------------------------------------------------------
// Modal
// ---------------------------------------------------------------------------
let activeModal = null;

export function openModal({ title, content, actions = [], wide = false, onClose = null }) {
  if (activeModal) activeModal.close(false);
  const root = document.getElementById('modal-root');
  const prevFocus = document.activeElement instanceof HTMLElement ? document.activeElement : null;

  const body = h('div', { class: 'modal-body' });
  appendChildren(body, [content]);

  const foot = h('div', { class: 'modal-foot' });
  const modal = h('div', { class: `modal ${wide ? 'wide' : ''}`.trim(), role: 'dialog', 'aria-modal': 'true', 'aria-label': title || 'Dialog' });
  const backdrop = h('div', { class: 'modal-backdrop' }, modal);

  let closed = false;
  const api = {
    close(result = false) {
      if (closed) return;
      closed = true;
      document.removeEventListener('keydown', onKey, true);
      backdrop.remove();
      if (activeModal === api) activeModal = null;
      if (onClose) onClose(result);
      if (prevFocus && document.contains(prevFocus)) {
        try { prevFocus.focus({ preventScroll: true }); } catch { /* ignore */ }
      }
    },
    body,
    modal,
  };

  const closeBtn = h('button', { class: 'modal-close', type: 'button', 'aria-label': 'Close dialog', text: '×', onClick: () => api.close(false) });
  modal.appendChild(h('div', { class: 'modal-head' }, h('h2', { text: title || '' }), closeBtn));
  modal.appendChild(body);
  if (actions.length) {
    for (const a of actions) {
      const btn = h('button', {
        class: `btn ${a.kind || ''}`.trim(),
        type: 'button',
        text: a.label,
        id: a.id || undefined,
        onClick: async () => {
          if (a.onClick) {
            const keepOpen = await a.onClick(api);
            if (keepOpen === false && !a.closeOnClick) return;
          }
          if (a.closeOnClick !== false) api.close(true);
        },
      });
      if (a.disabled) btn.disabled = true;
      foot.appendChild(btn);
    }
    modal.appendChild(foot);
  }

  function onKey(e) {
    if (e.key === 'Escape') {
      e.preventDefault();
      e.stopPropagation();
      api.close(false);
    } else if (e.key === 'Tab') {
      const focusables = modal.querySelectorAll('button, [href], input, select, textarea, [tabindex]:not([tabindex="-1"])');
      const list = Array.from(focusables).filter((n) => !n.disabled && n.offsetParent !== null);
      if (!list.length) return;
      const first = list[0], last = list[list.length - 1];
      if (e.shiftKey && document.activeElement === first) { e.preventDefault(); last.focus(); }
      else if (!e.shiftKey && document.activeElement === last) { e.preventDefault(); first.focus(); }
    }
  }
  document.addEventListener('keydown', onKey, true);
  backdrop.addEventListener('mousedown', (e) => { if (e.target === backdrop) api.close(false); });

  root.appendChild(backdrop);
  activeModal = api;
  const autofocus = modal.querySelector('[data-autofocus], input:not([type="hidden"]), button.btn.primary, button');
  if (autofocus) { try { autofocus.focus({ preventScroll: true }); } catch { /* ignore */ } }
  return api;
}

export function confirmDialog({ title, message, confirmLabel = 'Confirm', cancelLabel = 'Cancel', danger = false }) {
  return new Promise((resolve) => {
    let decided = false;
    openModal({
      title,
      content: typeof message === 'string' ? h('p', { text: message, style: 'white-space:pre-wrap;margin:0' }) : message,
      actions: [
        { label: cancelLabel, kind: '', onClick: () => { decided = true; resolve(false); } },
        { label: confirmLabel, kind: danger ? 'danger' : 'primary', onClick: () => { decided = true; resolve(true); }, id: 'confirm-ok' },
      ],
      onClose: () => { if (!decided) resolve(false); },
    });
  });
}

// ---------------------------------------------------------------------------
// Toasts
// ---------------------------------------------------------------------------
export function toast(message, type = 'info', ms = 4200) {
  const root = document.getElementById('toasts');
  if (!root) return;
  const node = h('div', { class: `toast ${type}`, role: type === 'error' ? 'alert' : 'status', text: message });
  root.appendChild(node);
  while (root.children.length > 5) root.removeChild(root.firstChild);
  setTimeout(() => { if (node.parentNode) node.parentNode.removeChild(node); }, ms);
}

// ---------------------------------------------------------------------------
// Formatters / downloads
// ---------------------------------------------------------------------------
export function formatBytes(n) {
  if (n === null || n === undefined || Number.isNaN(Number(n))) return '—';
  n = Number(n);
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KB`;
  return `${(n / (1024 * 1024)).toFixed(2)} MB`;
}

export function formatDate(iso) {
  if (!iso) return '—';
  const d = new Date(iso);
  if (Number.isNaN(d.getTime())) return String(iso);
  return d.toLocaleString(undefined, { year: 'numeric', month: 'short', day: 'numeric', hour: '2-digit', minute: '2-digit' });
}

export function formatDay(iso) {
  if (!iso) return '—';
  return String(iso).slice(0, 10);
}

export function formatClock(ms) {
  if (ms === null || ms === undefined) return '--:--';
  const total = Math.max(0, Math.ceil(Number(ms) / 1000));
  const m = Math.floor(total / 60);
  const s = total % 60;
  if (m >= 60) {
    const hh = Math.floor(m / 60);
    const mm = m % 60;
    return `${hh}:${String(mm).padStart(2, '0')}:${String(s).padStart(2, '0')}`;
  }
  return `${m}:${String(s).padStart(2, '0')}`;
}

export function formatPercent(x, digits = 1) {
  if (x === null || x === undefined || Number.isNaN(Number(x))) return '—';
  return `${(Number(x) * 100).toFixed(digits)}%`;
}

export function formatNumber(x, digits = 4) {
  if (x === null || x === undefined || Number.isNaN(Number(x))) return '—';
  return Number(x).toFixed(digits);
}

export function downloadUrl(url) {
  const a = document.createElement('a');
  a.href = url;
  a.download = '';
  a.style.display = 'none';
  document.body.appendChild(a);
  a.click();
  setTimeout(() => a.remove(), 500);
}

export function readFileAsArrayBuffer(file) {
  return new Promise((resolve, reject) => {
    const reader = new FileReader();
    reader.onload = () => resolve(reader.result);
    reader.onerror = () => reject(new Error('Could not read the selected file.'));
    reader.readAsArrayBuffer(file);
  });
}

export function readFileAsText(file) {
  return new Promise((resolve, reject) => {
    const reader = new FileReader();
    reader.onload = () => resolve(String(reader.result));
    reader.onerror = () => reject(new Error('Could not read the selected file.'));
    reader.readAsText(file);
  });
}

export function kvRow(key, value) {
  return [h('div', { class: 'k', text: key }), h('div', { class: 'v' }, value instanceof Node ? value : String(value ?? '—'))];
}

export function debounce(fn, ms) {
  let t = null;
  return (...args) => { clearTimeout(t); t = setTimeout(() => fn(...args), ms); };
}
