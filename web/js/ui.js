// Building blocks shared by all screens.

import { prepareDialog } from './compat.js';
import { t } from './i18n.js';

/** Creates an element. Texts are always inserted as text, never as HTML. */
export function h(tag, attributes, ...children) {
  const element = document.createElement(tag);
  for (const [name, value] of Object.entries(attributes ?? {})) {
    if (value === undefined || value === null || value === false) continue;
    if (name.startsWith('on')) element.addEventListener(name.slice(2), value);
    else if (name === 'value' || name === 'checked' || name === 'disabled') element[name] = value;
    else if (name === 'style') element.style.cssText = value;
    else element.setAttribute(name, value === true ? '' : value);
  }
  element.append(...children.flat(Infinity).filter((child) => child !== undefined && child !== null && child !== false));
  return element;
}

// --- Symbols, 24 × 24, drawn as lines unless they start with "!" (filled) ---

const paths = {
  'tv': 'M3 6h18v12H3zM8 21h8',
  'tv-off': 'M3 6h18v12H3zM8 21h8M3 3l18 18',
  'tv-play': '!M4 4.5h16a2 2 0 0 1 2 2v10a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2v-10a2 2 0 0 1 2-2zM10 8v7l6-3.5zM8 20h8v1.6H8z',
  'film': 'M4 9h16v11H4zM6 6h12M8 3h8M10 12v5l4.5-2.5z',
  'remote': 'M8 2h8a1 1 0 0 1 1 1v18a1 1 0 0 1-1 1H8a1 1 0 0 1-1-1V3a1 1 0 0 1 1-1zM12 6.5a2 2 0 1 0 0 4 2 2 0 0 0 0-4M10 14.5h.01M14 14.5h.01M10 18h.01M14 18h.01',
  'gear': 'M12 8.5a3.5 3.5 0 1 0 0 7 3.5 3.5 0 0 0 0-7M12 2v3M12 19v3M2 12h3M19 12h3M4.9 4.9l2.2 2.2M16.9 16.9l2.2 2.2M4.9 19.1l2.2-2.2M16.9 7.1l2.2-2.2M12 5a7 7 0 1 0 0 14 7 7 0 0 0 0-14',
  'up': 'M5 15l7-7 7 7', 'down': 'M5 9l7 7 7-7', 'left': 'M15 5l-7 7 7 7', 'right': 'M9 5l7 7-7 7',
  'menu': 'M4 7h16M4 12h16M4 17h16',
  'undo': 'M8 4L4 8l4 4M4 8h10a5.5 5.5 0 0 1 0 11H8',
  'info': 'M12 5.5h.01M10 10.5h2.2V18M9.5 18h5.5',
  'play': '!M7 4.5v15l13-7.5z', 'pause': '!M6 5h4v14H6zM14 5h4v14h-4z', 'stop': '!M6 6h12v12H6z',
  'forward': '!M3 5.5v13l9-6.5zM12 5.5v13l9-6.5z', 'rewind': '!M21 5.5v13L12 12zM12 5.5v13L3 12z',
  'next': '!M5 5v14l11-7zM17 5h2.5v14H17z', 'previous': '!M19 5v14L8 12zM4.5 5H7v14H4.5z',
  'record': 'M12 3a9 9 0 1 0 0 18 9 9 0 0 0 0-18M12 8.5a3.5 3.5 0 1 0 0 7 3.5 3.5 0 0 0 0-7',
  'record-on': '!M12 2a10 10 0 1 0 0 20 10 10 0 0 0 0-20zm0 2a8 8 0 1 1 0 16 8 8 0 0 1 0-16zm0 3a5 5 0 1 0 0 10 5 5 0 0 0 0-10z',
  'power': 'M12 3v9M7 5.7a8 8 0 1 0 10 0',
  'swap': 'M8 4L4 8l4 4M4 8h16M16 12l4 4-4 4M20 16H4',
  'sort': 'M7 20V4M3 8l4-4 4 4M17 4v16M13 16l4 4 4-4',
  'plus': 'M12 5v14M5 12h14', 'minus': 'M5 12h14', 'close': 'M6 6l12 12M18 6L6 18', 'check': 'M5 13l5 5L19 7',
  'mute': 'M4 9.5v5h3.5L12 19V5L7.5 9.5zM16 9.5l5 5M21 9.5l-5 5',
  'volume': 'M4 9.5v5h3.5L12 19V5L7.5 9.5zM15.5 9a4 4 0 0 1 0 6M18 6.5a8 8 0 0 1 0 11',
  'waveform': 'M4 10v4M8 6v12M12 9v6M16 4v16M20 10v4',
  'captions': 'M4 5h16v12h-8l-4 4v-4H4zM7.5 10h3M13 10h3.5M7.5 13h5M15 13h1.5',
  'calendar': 'M4 6h16v14H4zM4 10.5h16M8 3v4M16 3v4',
  'list': 'M9 6h11M9 12h11M9 18h11M4.5 6h.01M4.5 12h.01M4.5 18h.01',
  'guide': 'M4 3.5v17M8 5h9v4H8zM8 10.5h12.500v4H8zM8 16h7v4H8z',
  'timer': 'M12 6a7.5 7.5 0 1 0 0 15 7.5 7.5 0 0 0 0-15M12 9.5v4M9.5 2.5h5',
  'terminal': 'M3 5h18v14H3zM7 9.5l3 2.5-3 2.5M12.5 15H17',
  'enter': 'M20 5v7a3 3 0 0 1-3 3H5M9 11l-4 4 4 4',
  'clock': 'M12 3a9 9 0 1 0 0 18 9 9 0 0 0 0-18M12 7v5l3.5 2',
  'hourglass': 'M6 3h12M6 21h12M7.5 3c0 5 3.5 6.5 3.5 9s-3.5 4-3.5 9M16.5 3c0 5-3.5 6.5-3.5 9s3.5 4 3.5 9',
  'live': 'M12 10.5a1.5 1.5 0 1 0 0 3 1.5 1.5 0 0 0 0-3M8 8a5.7 5.7 0 0 0 0 8M16 8a5.7 5.7 0 0 1 0 8M5 5a9.9 9.9 0 0 0 0 14M19 5a9.9 9.9 0 0 1 0 14',
  'number': 'M9.5 4L7.5 20M16.5 4l-2 16M4.5 9h16M3.5 15h16',
  'radio': 'M4 9h16v11H4zM6 9l11-5M9 12.5a2.2 2.2 0 1 0 0 4.4 2.2 2.2 0 0 0 0-4.4M14.5 13H17M14.5 16.5H17',
  'people': 'M9 5a3.200 3.200 0 1 0 0 6.400 3.200 3.200 0 0 0 0-6.400M3 19.500a6 6 0 0 1 12 0M15.500 5.300a3.200 3.200 0 0 1 0 5.800M17.500 14.300a6 6 0 0 1 3.500 5.200',
  'text': 'M4 6h16M4 10h11M4 14h16M4 18h8',
  'teletext': 'M3 5h18v14H3zM6.500 9h6M9.500 9v6.500M15 9h2.500M15 12.200h2.500M15 15.500h2.500',
  'letters': 'M3 18l5-12 5 12M4.7 14h6.6M18 10.5a3.6 3.6 0 1 0 0 7.2 3.6 3.6 0 0 0 0-7.2M21.5 10.5V18',
  'sparkles': '!M10 4l1.8 5.2L17 11l-5.2 1.8L10 18l-1.8-5.2L3 11l5.2-1.8zM18.5 14l.9 2.6 2.6.9-2.6.9-.9 2.6-.9-2.6-2.6-.9 2.6-.9zM18 2.5l.7 1.8 1.8.7-1.8.7-.7 1.8-.7-1.8-1.8-.7 1.8-.7z',
  'scissors': 'M6 4a2.5 2.5 0 1 0 0 5 2.5 2.5 0 0 0 0-5M6 15a2.5 2.5 0 1 0 0 5 2.5 2.5 0 0 0 0-5M8 8l12 10M8 16L20 6',
  'warning': 'M12 3.5L22 20.5H2zM12 10v5M12 17.7h.01',
  'size': 'M3 5.5h18v13H3zM12.5 15H17v-4M7 13V9h4.5',
  'trash': 'M4 6.5h16M9 6.5V4h6v2.5M6 6.5l1 14h10l1-14M10 10.5v6M14 10.5v6',
  'refresh': 'M20 11a8 8 0 1 0-2 6.2M20 4.5V11h-6.5',
  'search': 'M10.5 4a6.5 6.5 0 1 0 0 13 6.5 6.5 0 0 0 0-13M15.5 15.5L21 21',
  'server': 'M4 4h16v7H4zM4 13h16v7H4zM7.5 7.5h.01M7.5 16.5h.01',
  'gauge': 'M4.5 18a9 9 0 1 1 15 0M12 14l4-5M12 14h.01',
  'chip': 'M6.5 6.5h11v11h-11zM10 10h4v4h-4zM9 3v3.500M15 3v3.500M9 17.500V21M15 17.500V21M3 9h3.500M3 15h3.500M17.500 9H21M17.500 15H21',
  'palette': 'M12 3a9 9 0 1 0 0 18c1.5 0 2-1 2-2 0-1.7.8-2.5 2.5-2.5H18a3 3 0 0 0 3-3C21 7 17 3 12 3M7.5 11.5h.01M10 7.5h.01M14.5 7.5h.01M17 11h.01',
  'antenna': 'M12 11a1.5 1.5 0 1 0 0 3 1.5 1.5 0 0 0 0-3M12 14v7M8 8.5a5.7 5.7 0 0 0 0 8M16 8.5a5.7 5.7 0 0 1 0 8M5 5.5a9.9 9.9 0 0 0 0 14M19 5.5a9.9 9.9 0 0 1 0 14',
  'expand': 'M13.5 10.5L20 4M14.5 4H20v5.5M10.5 13.5L4 20M9.5 20H4v-5.5',
  'shrink': 'M20 4l-6.5 6.5M14 5v5.5h5.5M4 20l6.5-6.5M10 19v-5.5H4.5',
  'fullscreen': 'M4 9V4h5M15 4h5v5M20 15v5h-5M9 20H4v-5',
  'fullscreen-exit': 'M9 4v5H4M20 9h-5V4M15 20v-5h5M4 15h5v5',
  'pip': 'M21 11V5H3v14h7M13 13.5h8.5v6H13z',
  'airplay': 'M7 17H3.5V5h17v12H17M12 14l5 6H7z',
  'back10': 'M8 3L5 6l3 3M5 6h7a7.5 7.5 0 1 1-7.5 7.5',
  'ahead30': 'M16 3l3 3-3 3M19 6h-7a7.5 7.5 0 1 0 7.5 7.5',
  'picture': 'M3 5h18v14H3zM3 16l5-5 4 4 3-3 6 5M15.5 9h.01',
  'stack': 'M4 9h16v11H4zM6 6h12M8 3h8',
  'repeat': 'M17 2.5l3.5 3.5L17 9.500M3.500 11.500V9A3 3 0 0 1 6.500 6h14M7 21.500L3.500 18 7 14.500M20.500 12.500V15a3 3 0 0 1-3 3h-14',
  'folder': 'M3 6h6l2 2.500h10V19H3z',
  'disk': 'M4 13.500h16v6H4zM4 13.500L6.500 5h11L20 13.500M16.500 16.500h.01',
  'paused': 'M12 3a9 9 0 1 0 0 18 9 9 0 0 0 0-18M10 9v6M14 9v6',
  'pencil': 'M4 20l1-4.500L16.500 4l3.500 3.500L8.500 19zM14 6.500l3.500 3.500',
  'grip': 'M9 6.5h.01M15 6.5h.01M9 12h.01M15 12h.01M9 17.5h.01M15 17.5h.01',
  'separator': 'M3 12h18M8 6h8M8 18h8',
  'swap-vertical': 'M8 20V5M4.5 8.5L8 5l3.5 3.5M16 4v15M12.5 15.5L16 19l3.5-3.5',
  'export': 'M12 15V3.5M8 7l4-4 4 4M6 11H5v9.5h14V11h-1',
  'import': 'M12 3v11.5M8 11l4 4 4-4M6 9H5v11.5h14V9h-1',
  'copy': 'M8.5 8.5H20V20H8.5zM15.5 8.500V4H4v11.500h4.500',
  'lock': 'M6 10.500h12V20H6zM8.500 10.500V7.500a3.500 3.500 0 0 1 7 0v3',
  'more': 'M5.5 12h.01M12 12h.01M18.5 12h.01',
};

const SVG = 'http://www.w3.org/2000/svg';

export function icon(name, label) {
  const svg = document.createElementNS(SVG, 'svg');
  const path = document.createElementNS(SVG, 'path');
  let line = paths[name] ?? '';
  svg.setAttribute('viewBox', '0 0 24 24');
  svg.setAttribute('class', 'icon' + (line.startsWith('!') ? ' filled' : ''));
  if (line.startsWith('!')) path.setAttribute('fill-rule', 'evenodd');
  path.setAttribute('d', line.replace('!', ''));
  svg.append(path);
  if (name === 'back10' || name === 'ahead30') {
    const text = document.createElementNS(SVG, 'text');
    text.setAttribute('x', '12');
    text.setAttribute('y', '16.5');
    text.textContent = name === 'back10' ? '10' : '30';
    svg.append(text);
  }
  if (label) {
    svg.setAttribute('role', 'img');
    svg.setAttribute('aria-label', label);
  } else svg.setAttribute('aria-hidden', 'true');
  return svg;
}

// --- Buttons and small parts ---

export function button(label, { symbol, className = 'glass', ...attributes } = {}) {
  return h('button', { type: 'button', class: className, ...attributes }, symbol && icon(symbol), h('span', null, label));
}

/** Round button with a symbol only, the title is read out and shown as a tooltip. */
export const iconButton = (label, symbol, onclick, className = '', attributes = {}) =>
  h('button', { type: 'button', class: `round ${className}`, title: label, 'aria-label': label, onclick, ...attributes }, icon(symbol));

export const chip = (text, symbol, tint = '') => h('span', { class: `chip ${tint}` }, symbol && icon(symbol), h('span', null, text));

export const spinner = (text) => h('div', { class: 'loading', role: 'status' }, h('span', { class: 'spinner' }), text && h('span', null, text));

export const progress = (event, now) => progressBar(event.duration > 0 ? Math.min(Math.max((now - event.start) / 1000 / event.duration, 0), 1) : 0);

/** `value`: 0 to 1 */
export function progressBar(value) {
  const percent = Math.round(value * 100);
  return h('div', { class: 'progress', role: 'progressbar', 'aria-label': t('Fortschritt'), 'aria-valuenow': percent, 'aria-valuemin': 0, 'aria-valuemax': 100 },
    h('div', { style: `width:${percent}%` }));
}

/** Message in place of a list. */
export const placeholder = (symbol, title, text, action) => h('div', { class: 'placeholder' },
  icon(symbol), h('h2', null, title), text && h('p', null, text), action);

// --- Dialogs ---

function open(dialog, onclose) {
  // The player covers everything in fullscreen, so dialogs have to be inside it.
  (document.fullscreenElement ?? document.body).append(dialog);
  dialog.addEventListener('click', (event) => { if (event.target === dialog && !('keep' in dialog.dataset)) dialog.close(); });
  dialog.addEventListener('close', () => {
    dialog.remove();
    onclose?.();
  });
  prepareDialog(dialog);
  dialog.showModal();
}

export function alertDialog(message, title = t('Fehler')) {
  const dialog = h('dialog', { class: 'alert', role: 'alertdialog' }, h('h2', null, title), h('p', null, message),
    h('div', { class: 'actions' }, button('OK', { className: 'prominent', onclick: () => dialog.close() })));
  open(dialog);
}

/** Asks before something can't be undone. Resolves to true or false. */
export function confirmDialog(title, message, action) {
  return new Promise((resolve) => {
    let confirmed = false;
    const dialog = h('dialog', { class: 'alert' }, h('h2', null, title), message && h('p', null, message),
      h('div', { class: 'actions' },
        button(t('Abbrechen'), { autofocus: true, onclick: () => dialog.close() }),
        button(action, { className: 'destructive', onclick: () => { confirmed = true; dialog.close(); } })));
    open(dialog, () => resolve(confirmed));
  });
}

export function sheet(...content) {
  const dialog = h('dialog', { class: 'sheet', tabindex: -1, autofocus: true }, ...content);
  open(dialog);
  // Otherwise its first text field opens the keyboard on phones, Chrome ignores autofocus here.
  dialog.focus();
  return dialog;
}

/**
 * Menu with entries { title, symbol, action, destructive, checked } or { heading },
 * next to an element or at a point.
 */
export function showMenu(entries, { anchor, x, y }) {
  const dialog = h('dialog', { class: 'menu' }, entries.filter(Boolean).map((entry) => entry.heading
    ? h('div', { class: 'heading' }, entry.heading)
    : h('button', {
        type: 'button', class: entry.destructive ? 'destructive-text' : '',
        'aria-pressed': entry.checked === undefined ? undefined : String(entry.checked),
        onclick: () => { dialog.close(); entry.action(); },
      }, entry.symbol && icon(entry.symbol), h('span', null, entry.title), entry.checked && icon('check'))));
  open(dialog, () => anchor?.focus({ preventScroll: true }));
  const { width, height } = dialog.getBoundingClientRect();
  if (anchor) {
    const box = anchor.getBoundingClientRect();
    x = box.right - width;
    y = box.bottom + 6 + height > innerHeight ? box.top - 6 - height : box.bottom + 6;
  }
  dialog.style.left = `${Math.max(8, Math.min(x, innerWidth - width - 8))}px`;
  dialog.style.top = `${Math.max(8, Math.min(y, innerHeight - height - 8))}px`;
}

/** Opens a menu on right click, on a long touch and with the keyboard's menu key. */
export function contextMenu(element, entries) {
  let timer, openedAt = 0;
  const show = (x, y) => {
    openedAt = Date.now();
    showMenu(entries(), { x, y });
  };
  const cancel = () => clearTimeout(timer);
  element.addEventListener('contextmenu', (event) => {
    event.preventDefault();
    cancel();
    if (Date.now() - openedAt < 1000) return;
    const box = element.getBoundingClientRect();
    show(event.clientX || box.left + 20, event.clientY || box.top + 20);
  });
  // iOS doesn't send "contextmenu".
  element.addEventListener('touchstart', (event) => {
    const { clientX, clientY } = event.touches[0];
    cancel();
    timer = setTimeout(() => show(clientX, clientY), 500);
  }, { passive: true });
  for (const type of ['touchmove', 'touchcancel']) element.addEventListener(type, cancel, { passive: true });
  element.addEventListener('touchend', (event) => {
    cancel();
    if (Date.now() - openedAt < 5000 && document.querySelector('dialog.menu')) event.preventDefault(); // not a tap as well
  });
}

// --- Rendering ---

/** Replaces the content but keeps the focus on the element with the same data-key. */
export function render(container, ...children) {
  const active = document.activeElement;
  const key = container.contains(active) ? active.dataset.key : undefined;
  container.replaceChildren(...children.flat(Infinity).filter(Boolean));
  if (key) container.querySelector(`[data-key="${CSS.escape(key)}"]`)?.focus({ preventScroll: true });
}

/** Makes `element` look like `next` and keeps what is equal, so that changed values can move. */
export function morph(element, next) {
  if (element.nodeType !== next.nodeType || element.nodeName !== next.nodeName) return element.replaceWith(next);
  if (element.nodeType !== Node.ELEMENT_NODE) {
    if (element.data !== next.data) element.data = next.data;
    return;
  }
  for (const { name } of [...element.attributes]) if (!next.hasAttribute(name)) element.removeAttribute(name);
  for (const { name, value } of next.attributes) if (element.getAttribute(name) !== value) element.setAttribute(name, value);
  const [old, children] = [[...element.childNodes], [...next.childNodes]];
  children.forEach((child, index) => (index < old.length ? morph(old[index], child) : element.append(child)));
  old.slice(children.length).forEach((child) => child.remove());
}

/** Address of the screen that each sub-screen was opened from. */
export const parents = new Map();

/** Same width as for .only-narrow and .only-wide in app.css. */
export const isNarrow = matchMedia('(max-width: 899.98px)');

/** Title bar of a screen, with a link back in sub-screens. With `isInMore` only where the screen
 * has no tab of its own but is reached by "More". */
export function header({ title, subtitle, back, isInMore, actions = [], large = false }) {
  return h('header', { class: `bar${large ? ' large' : ''}` },
    isInMore && h('a', { class: 'round only-narrow', href: '#/settings', title: t('Zurück'), 'aria-label': t('Zurück') }, icon('left')),
    back && h('a', { class: 'round', href: back, title: t('Zurück'), 'aria-label': t('Zurück') }, icon('left')),
    h('div', { class: 'titles' }, title && h('h1', null, title), subtitle && h('p', null, subtitle)),
    h('div', { class: 'bar-actions' }, actions));
}
