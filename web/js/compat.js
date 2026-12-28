// What Safari 14 and 15 (macOS 11) don't have yet. Has to be imported first.

if (!Array.prototype.at) {
  const at = function (index) { return this[index < 0 ? this.length + index : index]; };
  for (const type of [Array, String]) Object.defineProperty(type.prototype, 'at', { value: at, writable: true, configurable: true });
}

/** Safari before 15.4 has no <dialog>. These elements then get what this app needs of it,
 * app.css does the rest. */
export function prepareDialog(dialog) {
  if (dialog.showModal) return;
  const backdrop = document.createElement('div');
  let before;

  const onKey = (event) => {
    if (document.querySelector('.dialog-backdrop:last-of-type') !== backdrop) return;
    if (event.key === 'Escape') {
      event.preventDefault();
      event.stopPropagation();
      dialog.close();
    } else if (event.key === 'Tab') {
      const elements = [...dialog.querySelectorAll('button, input, select, a[href]')].filter((element) => !element.disabled && element.offsetParent);
      const index = elements.indexOf(document.activeElement);
      if (index < 0 || index === (event.shiftKey ? 0 : elements.length - 1)) {
        event.preventDefault();
        elements[event.shiftKey ? elements.length - 1 : 0]?.focus();
      }
    }
  };

  dialog.showModal = () => {
    before = document.activeElement;
    backdrop.className = 'dialog-backdrop';
    backdrop.addEventListener('click', () => { if (!('keep' in dialog.dataset)) dialog.close(); });
    dialog.before(backdrop);
    dialog.setAttribute('open', '');
    dialog.setAttribute('aria-modal', 'true');
    if (!dialog.hasAttribute('role')) dialog.setAttribute('role', 'dialog');
    if (!dialog.hasAttribute('tabindex')) dialog.tabIndex = -1;
    document.addEventListener('keydown', onKey, true);
    (dialog.querySelector('[autofocus]') ?? dialog).focus();
  };
  dialog.close = () => {
    if (!dialog.hasAttribute('open')) return;
    dialog.removeAttribute('open');
    backdrop.remove();
    document.removeEventListener('keydown', onKey, true);
    if (before?.isConnected) before.focus();
    setTimeout(() => dialog.dispatchEvent(new Event('close')));
  };
}
