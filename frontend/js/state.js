// Shared client-side state and a tiny DOM event bus between modules.
export const appState = {
  info: null,
  models: [],
  datasets: [],
  checkpoints: [],
  fetched: [], // temporary fetch/sample results in this server session
  lookup: null,
};

export function emit(name, detail) {
  window.dispatchEvent(new CustomEvent(name, { detail }));
}

export function on(name, fn) {
  const handler = (e) => fn(e.detail);
  window.addEventListener(name, handler);
  return () => window.removeEventListener(name, handler);
}
