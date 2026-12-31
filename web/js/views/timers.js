// Tab "Timer": all timers by day, and changing one of them.

import { channelLogo } from '../logos.js';
import * as i18n from '../i18n.js';
import { t } from '../i18n.js';
import * as store from '../store.js';
import { state } from '../store.js';
import { button, chip, confirmDialog, contextMenu, h, header, icon, iconButton, placeholder, render, sheet, showMenu, spinner } from '../ui.js';
import { connectionPlaceholder, days } from './now.js';

/** Recordings begin and end while the list is visible. */
const INTERVAL = 30000;

const summary = (bits) => ((bits & 127) === 127 ? t('Täglich')
  : i18n.weekdays().filter((bit) => bits & (1 << bit)).map((bit) => i18n.weekday(bit)).join(', '));

async function askAndDelete(timer) {
  const message = timer.isRecording ? t('Die laufende Aufnahme wird beendet. Was bereits aufgenommen ist, bleibt erhalten.') : undefined;
  if (!await confirmDialog(t('Timer für „%@“ löschen?', timer.name), message, t('Timer löschen'))) return false;
  await store.deleteTimer(timer);
  return true;
}

export function timersScreen() {
  const element = h('div', { class: 'screen' });
  let wasConnected = false, isLoading = false;

  async function load() {
    isLoading = true;
    update();
    // The names of the channels are in the channel list.
    if (!state.channels.length) await store.loadProgramGuide();
    await store.loadTimers();
    isLoading = false;
    update();
  }

  function update() {
    const isConnected = state.connection === 'connected';
    const isNew = isConnected && !wasConnected;
    wasConnected = isConnected;
    if (isNew) return load();

    const dated = state.timers.filter((timer) => timer.begin).sort((a, b) => a.begin - b.begin || a.id - b.id);
    // An older plugin doesn't tell when a repeating timer records next.
    const others = state.timers.filter((timer) => !timer.begin);
    const section = (title, symbol, timers) => h('section', null, h('h2', { class: 'section' }, icon(symbol), title), timers.map(row));
    render(element,
      header({ title: t('Timer'), large: true, actions: iconButton(t('Aktualisieren'), 'refresh', load, isLoading ? 'busy' : '', { 'data-key': 'refresh' }) }),
      state.timers.length ? [
        days(dated, (timer) => timer.begin).map(([day, timers]) => section(day, 'calendar', timers)),
        others.length > 0 && section(t('Wiederholend'), 'repeat', others),
      ] : connectionPlaceholder() ?? (state.hasLoadedTimers
        ? placeholder('timer', t('Keine Timer'), t('Tippe bei einer Sendung auf die Aufnahmetaste, um sie aufzunehmen.'))
        : spinner(t('Lade Timer …'))));
  }

  const timer = setInterval(() => { if (!document.hidden && state.connection === 'connected') store.loadTimers(); }, INTERVAL);
  return { element, update, destroy: () => clearInterval(timer) };
}

function row(timer) {
  const channel = state.channels.find((c) => c.id === timer.channel);
  const actions = () => [
    { title: t('Bearbeiten'), symbol: 'pencil', action: () => edit(timer, channel) },
    !timer.isRecording && {
      title: timer.isActive ? t('Ausschalten') : t('Einschalten'), symbol: timer.isActive ? 'paused' : 'play',
      action: () => store.setTimerActive(timer, !timer.isActive),
    },
    { title: t('Löschen'), symbol: 'trash', destructive: true, action: () => askAndDelete(timer) },
  ];
  const element = h('div', { class: `card row timer${timer.isRecording ? ' is-recording' : ''}${timer.isActive ? '' : ' inactive'}` },
    h('button', { type: 'button', class: 'main', onclick: () => edit(timer, channel), 'data-key': `edit ${timer.id}` },
      h('div', { class: 'when' }, timer.begin && timer.end
        ? [h('b', null, i18n.time(timer.begin)), h('span', null, i18n.time(timer.end))]
        : icon('repeat', t('Wiederholend'))),
      h('div', { class: 'what' }, h('strong', null, timer.name), channel && h('span', null, channelLogo(channel, 'small'), channel.name),
        (timer.isRecording || !timer.isActive || timer.isRepeating || timer.folder) && h('div', { class: 'chips' },
          timer.isRecording && chip(t('Nimmt auf'), 'record-on', 'red'),
          !timer.isActive && chip(t('Ausgeschaltet'), 'paused'),
          timer.isRepeating && chip(timer.days ? summary(timer.days) : t('Wiederholend'), 'repeat'),
          timer.folder && chip(timer.folder, 'folder')))),
    iconButton(t('Weitere Aktionen'), 'more', (event) => showMenu(actions(), { anchor: event.currentTarget }), 'quiet', { 'data-key': `more ${timer.id}` }));
  contextMenu(element, actions);
  return element;
}

// --- Editor ---

const two = (value) => String(value).padStart(2, '0');
const clock = (date) => `${two(date.getHours())}:${two(date.getMinutes())}`;
const local = (date) => `${date.getFullYear()}-${two(date.getMonth() + 1)}-${two(date.getDate())}T${clock(date)}`;

/** Only what has been changed is sent. */
function edit(timer, channel) {
  const knowsTimes = timer.begin && timer.end;
  const draft = { title: timer.title, isActive: timer.isActive, days: timer.days };
  const line = (title, ...content) => h('label', { class: 'form-row' }, h('span', null, title), ...content);
  const group = (...rows) => h('div', { class: 'rows' }, ...rows);

  const title = h('input', { type: 'text', class: 'full', value: timer.title, disabled: timer.isRecording, 'aria-label': t('Titel'), oninput: () => { draft.title = title.value.trim(); check(); } });
  const active = h('input', { type: 'checkbox', role: 'switch', checked: timer.isActive, disabled: timer.isRecording, onchange: () => { draft.isActive = active.checked; check(); } });
  const begin = knowsTimes && h('input', {
    type: timer.isRepeating ? 'time' : 'datetime-local', required: true, disabled: timer.isRecording, oninput: () => check(),
    value: timer.isRepeating ? clock(timer.begin) : local(timer.begin),
  });
  const end = knowsTimes && h('input', { type: 'time', required: true, value: clock(timer.end), oninput: () => check() });
  const length = h('em');
  const hint = h('p', { class: 'footer', role: 'status' });
  const weekdays = timer.days !== undefined && i18n.weekdays().map((bit) => h('button', {
    type: 'button', disabled: timer.isRecording, 'aria-label': i18n.weekday(bit, 'long'), 'aria-pressed': String(Boolean(timer.days & (1 << bit))),
    onclick: (event) => {
      draft.days ^= 1 << bit;
      event.currentTarget.setAttribute('aria-pressed', String(Boolean(draft.days & (1 << bit))));
      check();
    },
  }, i18n.weekday(bit)));

  /** The end is only a time of day: the next one after the beginning. */
  function times() {
    if (!knowsTimes || !begin.value || !end.value) return undefined;
    let start = timer.begin;
    if (begin.value !== (timer.isRepeating ? clock(timer.begin) : local(timer.begin))) {
      if (timer.isRepeating) {
        const [hours, minutes] = begin.value.split(':').map(Number);
        start = new Date(timer.begin);
        start.setHours(hours, minutes, 0, 0);
      } else start = new Date(begin.value);
    }
    return { begin: start, end: i18n.nextTime(end.value, start) };
  }

  function changes() {
    const result = {};
    if (draft.title !== timer.title) result.title = draft.title;
    if (draft.isActive !== timer.isActive) result.isActive = draft.isActive;
    if (draft.days !== timer.days) result.days = draft.days;
    const now = times();
    if (now && (now.begin.getTime() !== timer.begin.getTime() || now.end.getTime() !== timer.end.getTime())) Object.assign(result, now);
    return result;
  }

  function check() {
    const now = times();
    const seconds = now && (now.end - now.begin) / 1000;
    const isOver = now && !timer.isRepeating && now.end <= new Date();
    length.textContent = now ? i18n.duration(seconds) : '';
    hint.textContent = isOver ? t('Das Ende liegt in der Vergangenheit.') : '';
    // The same time of day would mean 24 hours, which VDR doesn't accept.
    save.disabled = !draft.title || draft.days === 0 || !Object.keys(changes()).length
      || (Boolean(knowsTimes) && (!now || seconds < 60 || seconds >= 86400 || isOver));
  }

  const save = h('button', { class: 'prominent' }, t('Sichern'));
  const form = h('form', {
    class: 'editor',
    onsubmit: async (event) => {
      event.preventDefault();
      save.disabled = true;
      const message = await store.updateTimer(timer, changes());
      if (!message) return dialog.close();
      store.alert(`${t('Timer konnte nicht geändert werden.')}\n${message}`);
      check();
    },
  },
    h('h2', null, t('Timer bearbeiten')),
    group(h('div', { class: 'form-row' }, title), channel && line(t('Sender'), h('em', null, channelLogo(channel, 'small'), channel.name)), line(t('Eingeschaltet'), active)),
    h('p', { class: 'footer' }, timer.isRecording
      ? t('Die Aufnahme läuft bereits, daher lässt sich nur noch das Ende ändern.')
      : t('Mit ~ legst du die Aufnahme in einen Ordner, z. B. Serien~Titel.')),
    knowsTimes && [group(line(t('Beginn'), begin), line(t('Ende'), end), line(t('Länge'), length)), hint],
    weekdays && h('div', { class: 'weekdays', role: 'group', 'aria-label': t('Wochentage') }, weekdays),
    button(t('Timer löschen'), { className: 'glass destructive-text', onclick: async () => { if (await askAndDelete(timer)) dialog.close(); } }),
    h('div', { class: 'actions' }, button(t('Abbrechen'), { onclick: () => dialog.close() }), save));
  const dialog = sheet(form);
  dialog.classList.add('wide');
  dialog.dataset.keep = ''; // a click next to it must not discard the changes
  check();
}
