/**
 * HTTP client for the /admin API.
 *
 * The admin token is never stored on the server: the browser keeps it in
 * localStorage and every request sends it in the X-Admin-Token header.
 */
export const TOKEN_STORAGE_KEY = 'bk7258_agent_admin_token';

export class AdminApi {
  /**
   * @param {() => string} tokenProvider Returns the token for the next request.
   */
  constructor(tokenProvider = () => localStorage.getItem(TOKEN_STORAGE_KEY) || '') {
    this.tokenProvider = tokenProvider;
  }

  rememberToken(token) {
    localStorage.setItem(TOKEN_STORAGE_KEY, token);
  }

  forgetToken() {
    localStorage.removeItem(TOKEN_STORAGE_KEY);
  }

  async request(path, { method = 'GET', body } = {}) {
    const headers = new Headers();
    headers.set('X-Admin-Token', this.tokenProvider());
    if (body !== undefined) {
      headers.set('Content-Type', 'application/json');
    }

    const response = await fetch(path, {
      method,
      headers,
      body: body === undefined ? undefined : JSON.stringify(body),
    });
    if (!response.ok) {
      throw await this._toError(response);
    }
    return response;
  }

  async fetchSettings() {
    const response = await this.request('/admin/settings');
    return response.json();
  }

  async updateSettings(payload) {
    const response = await this.request('/admin/settings', {
      method: 'POST',
      body: payload,
    });
    return response.json();
  }

  async synthesizePreview(payload) {
    const response = await this.request('/admin/tts/preview', {
      method: 'POST',
      body: payload,
    });
    return response.blob();
  }

  async _toError(response) {
    let detail = '';
    try {
      const body = await response.json();
      detail = body.detail || '';
    } catch (_) {
      /* Response body is not JSON. */
    }
    if (response.status === 401) return new Error('管理 Token 不正确');
    if (response.status === 403) {
      return new Error('后台未启用：请在 .env 设置 ADMIN_TOKEN 并重启服务');
    }
    return new Error(detail || ('HTTP ' + response.status));
  }
}
