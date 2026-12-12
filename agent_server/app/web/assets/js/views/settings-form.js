import { $ } from '../dom.js';
import { rateHint } from '../format.js';

/**
 * Voice / speech-rate / volume / persona / model form.
 *
 * Owns all form DOM access and the local-only updates (rate label, prompt
 * counter, voice description). Server interaction stays in main.js.
 */
export class SettingsForm {
  constructor() {
    this.voiceSelect = $('voice');
    this.rateInput = $('rate');
    this.volumeInput = $('volume');
    this.promptInput = $('prompt');
    this.modelInput = $('model');
    this.thinkingInput = $('thinking');

    this.voiceDesc = $('voiceDesc');
    this.rateValue = $('rateVal');
    this.rateHint = $('rateHint');
    this.volumeValue = $('volumeVal');
    this.promptCount = $('promptCount');
    this.providerHint = $('providerHint');

    this.voicesById = new Map();

    this.voiceSelect.addEventListener('change', () => this.updateVoiceDesc());
    this.rateInput.addEventListener('input', () => this.updateRate());
    this.volumeInput.addEventListener('input', () => this.updateVolume());
    this.promptInput.addEventListener('input', () => this.updatePromptCount());
  }

  /** @param {{settings: object, voices?: Array, provider?: string}} data */
  render({ settings, voices = [], provider }) {
    this._fillVoices(voices, settings.voice);
    this.rateInput.value = String(settings.speech_rate);
    this.volumeInput.value = String(settings.volume);
    this.promptInput.value = settings.system_prompt || '';
    this.modelInput.value = settings.llm_model || '';
    this.thinkingInput.checked = Boolean(settings.thinking);
    this.providerHint.textContent = '当前服务端 LLM：' + (provider || '-') +
      (provider === 'deepseek' ? '（DeepSeek 默认开启思考，建议保持关闭）' : '');
    this.updateRate();
    this.updateVolume();
    this.updatePromptCount();
  }

  /** Full payload for POST /admin/settings. */
  read() {
    return {
      ...this.voiceSettings(),
      system_prompt: this.promptInput.value.trim(),
      llm_model: this.modelInput.value.trim(),
      thinking: this.thinkingInput.checked,
    };
  }

  /** Payload for the TTS preview endpoint. */
  voiceSettings() {
    return {
      voice: this.voiceSelect.value,
      speech_rate: Number(this.rateInput.value),
      volume: Number(this.volumeInput.value),
    };
  }

  selectedVoiceLabel() {
    const option = this.voiceSelect.selectedOptions[0];
    return option ? option.textContent : '';
  }

  updateRate() {
    const rate = Number(this.rateInput.value);
    this.rateValue.textContent = String(rate);
    this.rateHint.textContent = rateHint(rate);
  }

  updateVolume() {
    this.volumeValue.textContent = this.volumeInput.value;
  }

  updateVoiceDesc() {
    const selected = this.voicesById.get(this.voiceSelect.value);
    this.voiceDesc.textContent = selected ? selected.desc : '';
  }

  updatePromptCount() {
    this.promptCount.textContent = String(this.promptInput.value.length);
  }

  _fillVoices(voices, selected) {
    this.voicesById = new Map(voices.map((voice) => [voice.id, voice]));
    this.voiceSelect.innerHTML = '';
    for (const voice of voices) {
      const option = document.createElement('option');
      option.value = voice.id;
      option.textContent = voice.name + ' · ' + voice.desc;
      this.voiceSelect.appendChild(option);
    }
    this.voiceSelect.value = selected || (voices[0] && voices[0].id) || '';
    this.updateVoiceDesc();
  }
}
