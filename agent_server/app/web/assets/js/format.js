/** Display-only formatting helpers. */

/** Alibaba NLS speech-rate value (-500..500) to a playback multiplier. */
export function rateMultiplier(rate) {
  if (rate >= 0) return 1 / (1 - rate * 0.001);
  return 1 / (1 - rate * 0.002);
}

export function rateHint(rate) {
  if (rate === 0) return '1.00x（正常）';
  return rateMultiplier(rate).toFixed(2) + 'x' + (rate < 0 ? '（更慢）' : '（更快）');
}
