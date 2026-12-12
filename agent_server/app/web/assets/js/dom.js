/** Small DOM helpers shared by the views. */

export const $ = (id) => document.getElementById(id);

export function setStatus(text, kind = '') {
  const element = $('status');
  element.textContent = text;
  element.className = 'status' + (kind ? ' ' + kind : '');
}
