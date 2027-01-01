// Shared inspect -> preview -> confirm import flow for dataset, model and
// checkpoint files. Files are validated by the server before anything is saved.
import { api, uploadRaw } from './api.js';
import { formatBytes, h, openModal, readFileAsArrayBuffer, toast } from './dom.js';

/**
 * @param {object} opts
 * @param {File} opts.file
 * @param {number} opts.maxBytes
 * @param {string} opts.kindLabel        e.g. "Model"
 * @param {string} opts.inspectPath      e.g. "/api/models/import/inspect"
 * @param {string} opts.importPath       e.g. "/api/models/import"
 * @param {(preview:object)=>Node|Node[]} opts.renderPreview
 * @param {(body:object)=>object} [opts.extraBody] optional body builder (may add name field)
 * @param {string} [opts.nameLabel]      when set, show a name input in the preview dialog
 * @param {(result:object)=>void} opts.onImported
 * @param {()=>void} [opts.onCancel]
 */
export async function importFileFlow(opts) {
  const { file, maxBytes, kindLabel, inspectPath, importPath, renderPreview, onImported } = opts;
  if (!file) return;
  if (file.size > maxBytes) {
    toast(`${kindLabel} file is ${formatBytes(file.size)}, which exceeds the ${formatBytes(maxBytes)} import limit.`, 'error', 6500);
    if (opts.onCancel) opts.onCancel();
    return;
  }
  if (file.size === 0) {
    toast('The selected file is empty.', 'error');
    if (opts.onCancel) opts.onCancel();
    return;
  }

  let inspect;
  try {
    const buffer = await readFileAsArrayBuffer(file);
    inspect = await uploadRaw(inspectPath, buffer);
  } catch (err) {
    toast(err.message || 'Could not inspect the file.', 'error', 6500);
    if (opts.onCancel) opts.onCancel();
    return;
  }

  const { token, preview, warnings = [], expiresInSec } = inspect;
  let nameInput = null;
  if (opts.nameLabel) {
    nameInput = h('input', {
      type: 'text', maxLength: 120, placeholder: 'Optional display name',
      value: (preview && preview.name) || '', 'aria-label': opts.nameLabel,
      style: 'width:100%;margin-top:0.4rem;background:#0f1729;color:var(--text);border:1px solid var(--line);border-radius:8px;padding:0.45rem 0.55rem;font:inherit',
    });
  }

  const warningBox = warnings.length
    ? h('div', { class: 'note-box' }, h('strong', { text: 'Warnings' }), h('ul', { style: 'margin:0.25rem 0 0;padding-left:1.1rem' }, warnings.map((w) => h('li', { text: String(w) }))))
    : null;

  const content = [
    h('p', { class: 'muted small', text: `${file.name} · ${formatBytes(file.size)} — the file was validated locally and not saved yet.` }),
    typeof renderPreview === 'function' ? renderPreview(preview) : null,
    warningBox,
    opts.nameLabel ? h('label', { class: 'field' }, h('span', { text: opts.nameLabel }), nameInput) : null,
    h('p', { class: 'muted small', text: `Confirmation expires in ${Math.round((expiresInSec || 900) / 60)} minutes.` }),
  ];

  openModal({
    title: `Preview ${kindLabel.toLowerCase()} import`,
    content,
    wide: true,
    actions: [
      { label: 'Cancel', kind: 'ghost', onClick: () => { if (opts.onCancel) opts.onCancel(); } },
      {
        label: `Import ${kindLabel.toLowerCase()}`,
        kind: 'primary',
        id: 'import-confirm',
        onClick: async () => {
          try {
            let body = opts.extraBody ? opts.extraBody() : {};
            if (nameInput) {
              const n = nameInput.value.trim();
              if (n) body = { ...body, name: n };
            }
            const result = await api('POST', `${importPath}?token=${encodeURIComponent(token)}`, body);
            toast(`${kindLabel} imported.`, 'ok');
            if (onImported) onImported(result);
          } catch (err) {
            toast(err.message || 'Import failed.', 'error', 6500);
            if (opts.onCancel) opts.onCancel();
          }
        },
      },
    ],
  });
}
