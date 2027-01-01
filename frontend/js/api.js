// Minimal JSON API client for the OpenKnight backend.

export class ApiError extends Error {
  constructor(message, status, data) {
    super(message);
    this.name = 'ApiError';
    this.status = status;
    this.data = data;
  }
}

export async function api(method, path, body, opts = {}) {
  const { rawBody = false, headers = {} } = opts;
  const init = { method, headers: { ...headers } };
  if (body !== undefined && body !== null) {
    if (rawBody) {
      init.body = body;
      if (!init.headers['Content-Type']) init.headers['Content-Type'] = 'application/octet-stream';
    } else {
      init.body = JSON.stringify(body);
      init.headers['Content-Type'] = 'application/json';
    }
  }
  let res;
  try {
    res = await fetch(path, init);
  } catch {
    throw new ApiError('Cannot reach the OpenKnight server. Is it still running?', 0, null);
  }
  const text = await res.text();
  let data = null;
  if (text) {
    try { data = JSON.parse(text); } catch { data = text; }
  }
  if (!res.ok) {
    const msg = data && typeof data === 'object' && data.error
      ? data.error
      : `Request failed (HTTP ${res.status}${res.statusText ? ' ' + res.statusText : ''})`;
    throw new ApiError(msg, res.status, data);
  }
  return data;
}

export const get = (path) => api('GET', path);
export const post = (path, body = {}) => api('POST', path, body);
export const del = (path) => api('DELETE', path);

export function uploadRaw(path, arrayBuffer, contentType = 'application/octet-stream') {
  return api('POST', path, arrayBuffer, { rawBody: true, headers: { 'Content-Type': contentType } });
}

export function sleep(ms) {
  return new Promise((resolve) => setTimeout(resolve, ms));
}
