import { AdminApi, TOKEN_STORAGE_KEY } from './api.js';
import { $, setStatus } from './dom.js';
import { SettingsForm } from './views/settings-form.js';
import { VoicePreview } from './views/voice-preview.js';

const api = new AdminApi(
  () => ($('token').value || localStorage.getItem(TOKEN_STORAGE_KEY) || '').trim(),
);
const form = new SettingsForm();
const preview = new VoicePreview();

/** Last payload returned by GET /admin/settings (kept for save/reset refreshes). */
let current = null;

function render(data) {
  current = data;
  form.render(data);
}

async function load() {
  setStatus('正在读取设置...', 'busy');
  const data = await api.fetchSettings();
  render(data);
  $('main').hidden = false;
  setStatus('已加载当前设置。', 'ok');
}

$('load').addEventListener('click', async () => {
  const token = $('token').value.trim();
  if (!token) {
    setStatus('请输入管理 Token（.env 里的 ADMIN_TOKEN）。', 'err');
    return;
  }
  api.rememberToken(token);
  try {
    await load();
  } catch (error) {
    $('main').hidden = true;
    setStatus(error.message, 'err');
  }
});

$('token').addEventListener('keydown', (event) => {
  if (event.key === 'Enter') $('load').click();
});

$('forget').addEventListener('click', () => {
  api.forgetToken();
  $('token').value = '';
  $('main').hidden = true;
  setStatus('已退出，本机不再保存 Token。');
});

$('save').addEventListener('click', async () => {
  const button = $('save');
  button.disabled = true;
  setStatus('正在保存...', 'busy');
  try {
    const data = await api.updateSettings(form.read());
    current.settings = data.settings;
    render(current);
    setStatus('已保存，下一轮对话生效。', 'ok');
  } catch (error) {
    setStatus(error.message, 'err');
  } finally {
    button.disabled = false;
  }
});

$('reload').addEventListener('click', async () => {
  try {
    await load();
  } catch (error) {
    setStatus(error.message, 'err');
  }
});

$('reset').addEventListener('click', async () => {
  if (!confirm('恢复为 .env 中的默认设置？')) return;
  setStatus('正在恢复默认...', 'busy');
  try {
    const data = await api.updateSettings({ reset: true });
    current.settings = data.settings;
    render(current);
    setStatus('已恢复默认设置。', 'ok');
  } catch (error) {
    setStatus(error.message, 'err');
  }
});

$('preview').addEventListener('click', async () => {
  const button = $('preview');
  button.disabled = true;
  setStatus('正在合成试听音频...', 'busy');
  preview.clearHint();
  try {
    const blob = await api.synthesizePreview(form.voiceSettings());
    await preview.play(blob, form.selectedVoiceLabel());
    setStatus('试听合成完成。', 'ok');
  } catch (error) {
    setStatus('试听失败：' + error.message, 'err');
  } finally {
    button.disabled = false;
  }
});

const saved = localStorage.getItem(TOKEN_STORAGE_KEY);
if (saved) {
  $('token').value = saved;
  load().catch((error) => {
    $('main').hidden = true;
    setStatus(error.message, 'err');
  });
} else {
  setStatus('请输入 .env 中的 ADMIN_TOKEN。');
}
