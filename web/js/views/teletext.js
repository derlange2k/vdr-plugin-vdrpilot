// Teletext of a channel. The plugin decodes the pages (since version 0.22), here they are
// drawn as on a TV set: 25 rows of 40 characters or blocks.

import { t } from '../i18n.js';
import { clientID, vdr } from '../api.js';
import { button, h, iconButton, placeholder, render, sheet, spinner } from '../ui.js';

const ROWS = 25, COLUMNS = 40;
/** Pages change and rotate. Asking for them also keeps the plugin receiving them. */
const INTERVAL = 5000;
const COLOURS = ['#000', '#ff2a2a', '#1fe01f', '#ffee00', '#3355ff', '#ff3cff', '#1fe5e5', '#fff'];
const LINK_NAMES = () => [t('Rote Taste'), t('Grüne Taste'), t('Gelbe Taste'), t('Blaue Taste')];
const FLASH = 1, CONCEAL = 2, DOUBLE_HEIGHT = 4;
/** Blocks of 2 × 3 parts: U+E000 and the pattern, from U+E040 with gaps between the parts. */
const MOSAIC = 0xE000;
const FONT = 'ui-monospace, "SF Mono", Menlo, Consolas, "DejaVu Sans Mono", monospace';

/** Where somebody was reading, by channel. */
const lastPages = new Map();

const isMosaic = (character) => character >= '\uE000' && character < '\uE080';

function draw(canvas, page, { cell, isRevealed, isFlashOff }) {
  const [width, height] = cell;
  const context = canvas.getContext('2d');
  canvas.width = width * COLUMNS;
  canvas.height = height * ROWS;
  page.rows.forEach((row, y) => {
    [...row.bg].forEach((colour, x) => {
      context.fillStyle = COLOURS[colour];
      context.fillRect(x * width, y * height, width, height);
    });
  });
  const size = Math.round(height * .82);
  context.font = `600 ${size}px ${FONT}`;
  context.textBaseline = 'middle';
  const stretch = width / context.measureText('M').width;
  page.rows.forEach((row, y) => {
    [...row.text].forEach((character, x) => {
      const style = Number(row.style?.[x] ?? 0);
      if (character === ' ' || (style & CONCEAL && !isRevealed) || (style & FLASH && isFlashOff)) return;
      const lines = style & DOUBLE_HEIGHT ? 2 : 1;
      context.fillStyle = COLOURS[row.fg[x]];
      if (!isMosaic(character)) {
        context.setTransform(stretch, 0, 0, lines, x * width, y * height);
        context.fillText(character, 0, height * .54);
        context.resetTransform();
        return;
      }
      const pattern = character.charCodeAt(0) - MOSAIC;
      const gap = pattern & 64 ? Math.max(1, Math.round(width / 8)) : 0;
      const xs = [0, Math.round(width / 2), width];
      const ys = [0, 1, 2, 3].map((part) => Math.round(part * height * lines / 3));
      for (let part = 0; part < 6; part++) {
        if (!(pattern & 1 << part)) continue;
        const column = part % 2, line = part >> 1;
        context.fillRect(x * width + xs[column] + gap, y * height + ys[line] + gap, xs[column + 1] - xs[column] - gap, ys[line + 1] - ys[line] - gap);
      }
    });
  });
}

/** Opens the teletext above everything else, also above the player. */
export function openTeletext(channel) {
  const view = teletextView(channel, () => dialog.close());
  const dialog = sheet(view.element);
  dialog.className = 'teletext-dialog';
  dialog.addEventListener('close', view.destroy);
  view.element.focus();
}

/** The teletext as part of a screen or dialog, which has to call destroy() in the end. */
export function teletextView(channel, onclose) {
  let number = lastPages.get(channel.id) ?? 100;
  let subpage; // undefined follows the station, which sends one after the other
  let page, failure, isMissing = false, received = 0;
  let isRevealed = false, isFlashOff = false;
  let typed = '';
  let request, timer;
  const history = [];

  const canvas = h('canvas', { 'aria-hidden': 'true' });
  const text = h('pre', { class: 'read-only' });
  const jumps = h('div');
  const screen = h('div', { class: 'teletext-page', onclick: (event) => {
    if (event.target.closest('button') || !shows()) return;
    // The numbers are small, so the nearest one counts as well.
    const { left, top: up, width, height } = screen.getBoundingClientRect();
    const near = page.jumps.map((jump) => {
      const x = left + (jump.column + 1.5) / COLUMNS * width - event.clientX, y = up + (jump.row + .5) / ROWS * height - event.clientY;
      return { page: jump.page, distance: Math.hypot(Math.max(0, Math.abs(x) - 1.5 / COLUMNS * width), y) };
    }).filter(({ distance }) => distance < 24).sort((a, b) => a.distance - b.distance);
    if (near.length) go(near[0].page);
  } }, canvas, text, jumps);
  const message = h('div', { class: 'teletext-message' });
  const stage = h('div', { class: 'teletext-stage' }, screen, message);
  const links = h('div', { class: 'teletext-links' });
  const field = h('input', {
    inputmode: 'numeric', maxlength: 3, autocomplete: 'off', 'aria-label': t('Seitennummer'),
    onfocus: () => field.select(),
    oninput: () => { typed = field.value = field.value.replace(/\D/g, ''); if (typed.length === 3) enter(); },
    onblur: () => { typed = ''; field.value = number; },
  });
  const keys = h('div', { class: 'teletext-keys' });
  const top = h('div', { class: 'teletext-top' });
  const element = h('section', { class: 'teletext', tabindex: -1, 'aria-label': t('Teletext') }, top, stage, links,
    h('form', { onsubmit: (event) => { event.preventDefault(); enter(); } }, keys));
  let isClosed = false;

  function enter() {
    const wanted = Number(typed);
    typed = '';
    if (wanted >= 100 && wanted < 900) go(wanted);
    field.value = number;
    field.blur();
    element.focus({ preventScroll: true });
  }

  function go(wanted, { isBack = false, sub } = {}) {
    if (!isBack && wanted !== number) history.push(number);
    if (wanted !== number) isRevealed = false;
    number = wanted;
    subpage = sub;
    lastPages.set(channel.id, number);
    isMissing = false;
    failure = undefined;
    update();
    load();
  }

  async function load() {
    request?.abort();
    clearTimeout(timer);
    const mine = request = new AbortController();
    let delay = INTERVAL;
    try {
      const reply = await vdr.teletext(channel, number, subpage, clientID(), mine.signal);
      if (mine.signal.aborted) return;
      failure = undefined;
      received = reply.pages;
      if (reply.missing) {
        isMissing = reply.complete ?? false;
        page = isMissing || page?.page !== number ? undefined : page;
        page ??= { ...reply, rows: undefined };
        delay = isMissing ? INTERVAL : 200;
      } else {
        isMissing = false;
        page = reply;
      }
    } catch (error) {
      if (mine.signal.aborted) return;
      failure = error.message;
      delay = 0;
    }
    update();
    if (delay && !isClosed) timer = setTimeout(load, delay);
  }

  const shows = () => page?.rows && page.page === number;

  function redraw() {
    if (!shows()) return;
    // The characters may be a bit higher or wider to fill the space.
    const { width, height } = stage.getBoundingClientRect();
    const ratio = Math.min(1.9, Math.max(1.5, (height / ROWS) / (width / COLUMNS)));
    const cellWidth = Math.min(width / COLUMNS, height / ROWS / ratio);
    const scale = devicePixelRatio || 1;
    const cell = [Math.max(4, Math.floor(cellWidth * scale)), Math.max(6, Math.floor(cellWidth * ratio * scale))];
    screen.style.width = `${cell[0] * COLUMNS / scale}px`;
    screen.style.height = `${cell[1] * ROWS / scale}px`;
    draw(canvas, page, { cell, isRevealed, isFlashOff });
  }

  function update() {
    const isShown = shows();
    render(top,
      h('div', { class: 'teletext-title' }, h('strong', null, t('Teletext')), h('span', null, channel.name)),
      history.length > 0 && iconButton(t('Vorherige Seite im Verlauf'), 'undo', () => go(history.pop(), { isBack: true }), '', { 'data-key': 'undo' }),
      isShown && page.rows.some((row) => /[2367]/.test(row.style ?? '')) && iconButton(isRevealed ? t('Verdeckten Text ausblenden') : t('Verdeckten Text zeigen'), 'info',
        () => { isRevealed = !isRevealed; update(); }, isRevealed ? 'active' : '', { 'data-key': 'reveal' }),
      iconButton(t('Schließen'), 'close', onclose, '', { 'data-key': 'close' }));

    screen.hidden = !isShown;
    let notice;
    if (failure) {
      notice = placeholder('warning', t('Teletext nicht verfügbar'), failure, button(t('Erneut versuchen'), { className: 'prominent', onclick: () => { failure = undefined; update(); load(); } }));
    } else if (isMissing) notice = placeholder('text', t('Seite %@ gibt es nicht', number));
    else if (!isShown) notice = [spinner(t('Suche Seite %@ …', number)), received > 0 && h('p', null, t('%@ Seiten empfangen', received))];
    render(message, notice);
    if (failure) screen.hidden = true;

    if (isShown) {
      redraw();
      const lines = page.rows.map((row) => [...row.text].map((c, i) => (isMosaic(c) || (Number(row.style?.[i] ?? 0) & CONCEAL && !isRevealed) ? ' ' : c)).join('').trimEnd());
      if (text.textContent !== lines.join('\n')) text.textContent = lines.join('\n');
      render(jumps, page.jumps.map(({ row, column, page: target }) => h('button', {
        type: 'button', 'aria-label': t('Seite %@', target), 'data-key': `jump ${row} ${column}`, onclick: () => go(target),
        style: `left:${(column - .5) / COLUMNS * 100}%;top:${row / ROWS * 100}%;width:${4 / COLUMNS * 100}%;height:${100 / ROWS}%`,
      })));
    }
    render(links, isShown && page.links?.map((target, index) => (target ? h('button', {
      type: 'button', style: `--colour:${COLOURS[[1, 2, 3, 6][index]]}`, 'aria-label': `${LINK_NAMES()[index]}, ${t('Seite %@', target)}`, 'data-key': `link ${index}`, onclick: () => go(target),
    }, String(target)) : h('span'))));

    const hasNeighbours = Boolean(page?.next);
    const subpages = isShown ? page.subpages : undefined;
    const step = (offset) => {
      const index = subpages.indexOf(page.subpage) + offset;
      go(number, { sub: subpages[(index + subpages.length) % subpages.length] });
    };
    if (document.activeElement !== field) field.value = number;
    // The field stays in place, otherwise phones close their keyboard.
    if (!field.isConnected) keys.append(h('div'), field, h('div'));
    render(keys.firstChild, iconButton(t('Vorherige Seite'), 'left', () => go(page.previous), '', { disabled: !hasNeighbours, 'data-key': 'previous' }));
    render(keys.lastChild,
      iconButton(t('Nächste Seite'), 'right', () => go(page.next), '', { disabled: !hasNeighbours, 'data-key': 'next' }),
      subpages?.length > 1 && h('div', { class: 'teletext-subpages' },
        h('button', { type: 'button', 'aria-label': t('Vorherige Unterseite'), 'data-key': 'sub-', onclick: () => step(-1) }, '‹'),
        h('button', { type: 'button', 'aria-pressed': String(subpage !== undefined), title: subpage === undefined ? t('Unterseite anhalten') : t('Unterseiten weiterblättern'), 'data-key': 'sub',
          onclick: () => go(number, { sub: subpage === undefined ? page.subpage : undefined }) }, `${subpages.indexOf(page.subpage) + 1}/${subpages.length}`),
        h('button', { type: 'button', 'aria-label': t('Nächste Unterseite'), 'data-key': 'sub+', onclick: () => step(1) }, '›')));
  }

  element.addEventListener('keydown', (event) => {
    event.stopPropagation(); // the player below has its own keys
    if (event.target === field || event.ctrlKey || event.metaKey || event.altKey) return;
    if (/^\d$/.test(event.key)) {
      typed += event.key;
      field.value = typed;
      if (typed.length === 3) enter();
    } else if (event.key === 'ArrowLeft' && page?.previous) go(page.previous);
    else if (event.key === 'ArrowRight' && page?.next) go(page.next);
    else if (event.key === 'Backspace' && history.length) go(history.pop(), { isBack: true });
    else return;
    event.preventDefault();
  });
  const visibilityChanged = () => {
    clearTimeout(timer);
    if (!document.hidden) load();
  };
  document.addEventListener('visibilitychange', visibilityChanged);
  const sizes = new ResizeObserver(redraw);
  sizes.observe(stage);
  const isStill = matchMedia('(prefers-reduced-motion: reduce)');
  const flashing = setInterval(() => {
    isFlashOff = !isFlashOff && !isStill.matches;
    if (shows() && page.rows.some((row) => /[1357]/.test(row.style ?? ''))) redraw();
  }, 700);
  const destroy = () => {
    isClosed = true;
    request?.abort();
    clearTimeout(timer);
    clearInterval(flashing);
    sizes.disconnect();
    document.removeEventListener('visibilitychange', visibilityChanged);
  };

  update();
  load();
  return { element, destroy };
}
