// Tab "Kanäle": the VDR's list of channels with its separators. Changing, ordering, export and import.

import { channelLogo } from '../logos.js';
import { contains, t } from '../i18n.js';
import * as store from '../store.js';
import { state } from '../store.js';
import { button, chip, confirmDialog, contextMenu, h, header, icon, iconButton, placeholder, render, sheet, showMenu, spinner } from '../ui.js';
import { connectionPlaceholder } from './now.js';

const titleOf = (entry) => entry.name || (entry.isGroup ? t('Ohne Namen') : entry.id);

/** The entry after the last channel of this separator, undefined at the end of the list. */
const endOf = (group) => {
  const entries = state.channelEntries;
  return entries.slice(entries.indexOf(group) + 1).find((entry) => entry.isGroup);
};

/** The channel with this number or the next one, undefined after the last one. */
const atNumber = (number) => state.channelEntries.find((entry) => !entry.isGroup && entry.number >= number);

/** A separator together with its channels. */
const membersOf = (group) => {
  const entries = state.channelEntries, end = endOf(group);
  return entries.slice(entries.indexOf(group), end ? entries.indexOf(end) : undefined);
};

export function channelsScreen() {
  const element = h('div', { class: 'screen channels' });
  const head = h('div'), list = h('div'), bar = h('div', { class: 'selection-box' });
  const selected = new Set();
  let isEditing = false, search = '', shown, wasConnected = false, isLoading = false;

  const field = h('input', { type: 'search', placeholder: t('Kanäle durchsuchen'), 'aria-label': t('Kanäle durchsuchen'), oninput: () => { search = field.value.trim(); shown = undefined; update(); } });
  const searchBar = h('label', { class: 'search' }, icon('search'), field);
  element.append(head, searchBar, list, bar);

  async function load() {
    isLoading = true;
    updateHead();
    await store.loadChannelList();
    isLoading = false;
    updateHead();
    update();
  }

  function setEditing(value) {
    isEditing = value;
    selected.clear();
    shown = undefined;
    update();
    updateHead();
  }

  function updateHead() {
    const usable = state.channelEntries.length > 0;
    render(head, header({
      title: t('Kanäle'), isInMore: true, large: true, actions: [
        usable && isEditing && button(t('Fertig'), { 'data-key': 'edit', onclick: () => setEditing(false) }),
        usable && !isEditing && iconButton(t('Bearbeiten'), 'pencil', () => setEditing(true), '', { 'data-key': 'edit' }),
        usable && !isEditing && iconButton(t('Hinzufügen'), 'plus', (event) => showMenu([
          { title: t('Neuer Kanal'), symbol: 'tv', action: () => editChannel() },
          { title: t('Neuer Trenner'), symbol: 'separator', action: () => editGroup() },
        ], { anchor: event.currentTarget }), '', { 'data-key': 'add' }),
        !isEditing && iconButton(t('Weitere Aktionen'), 'more', (event) => showMenu([
          usable && { title: t('Exportieren'), symbol: 'export', action: exportList },
          usable && { title: t('Importieren'), symbol: 'import', action: chooseImport },
          { title: t('Aktualisieren'), symbol: 'refresh', action: load },
        ], { anchor: event.currentTarget }), isLoading ? 'busy' : '', { 'data-key': 'more' }),
      ].filter(Boolean),
    }));
  }

  function updateBar() {
    const entries = state.channelEntries.filter((entry) => selected.has(entry.id));
    render(bar, isEditing && h('div', { class: 'selection card' },
      h('span', { role: 'status' }, entries.length ? t('%@ ausgewählt', entries.length) : t('Auswählen oder am Griff ziehen')),
      iconButton(t('Verschieben'), 'swap-vertical', () => chooseTarget(entries, () => setEditing(true)), '', { disabled: !entries.length }),
      iconButton(t('Löschen'), 'trash', async () => { if (await askAndDelete(entries)) setEditing(true); }, 'recording', { disabled: !entries.length })));
  }

  function select(entry, box, value) {
    if (value) selected.add(entry.id); else selected.delete(entry.id);
    box.checked = value;
    updateBar();
  }

  function row(entry) {
    const actions = () => (entry.isGroup ? groupActions(entry) : channelActions(entry));
    const box = isEditing && h('input', { type: 'checkbox', 'aria-label': titleOf(entry), checked: selected.has(entry.id), onchange: () => select(entry, box, box.checked) });
    const edit = () => (isEditing ? select(entry, box, !box.checked) : entry.isGroup ? editGroup(entry) : editChannel(entry));
    const content = entry.isGroup
      ? [h('strong', null, titleOf(entry)), entry.number > 0 && h('small', null, t('ab Nummer %@', entry.number))]
      : [h('span', { class: 'number' }, entry.number), channelLogo(entry),
         h('div', { class: 'what' }, h('strong', null, titleOf(entry)), h('span', null, [entry.provider, entry.source].filter(Boolean).join(' · '))),
         h('span', { class: 'marks' }, entry.isRadio && icon('radio', t('Radio')), entry.isEncrypted && icon('lock', t('Verschlüsselt')), entry.hasTimer && icon('timer', t('Timer')))];
    const line = h('div', { class: `entry ${entry.isGroup ? 'separator' : 'card'}`, 'data-id': entry.id },
      box, h('button', { type: 'button', class: 'main', onclick: edit, 'data-key': `edit ${entry.id}` }, content),
      isEditing ? !search && grip(entry) : iconButton(t('Weitere Aktionen'), 'more', (event) => showMenu(actions(), { anchor: event.currentTarget }), 'quiet', { 'data-key': `more ${entry.id}` }));
    if (!isEditing) contextMenu(line, actions);
    return line;
  }

  // --- Dragging with mouse or finger ---

  function grip(entry) {
    const handle = h('span', { class: 'grip', title: t('Ziehen zum Verschieben') }, icon('grip'));
    handle.addEventListener('pointerdown', (down) => {
      if (down.button) return;
      down.preventDefault();
      handle.setPointerCapture(down.pointerId);
      const ids = selected.has(entry.id) ? new Set(selected) : new Set([entry.id]);
      const moving = [...list.children].filter((line) => ids.has(line.dataset.id));
      for (const line of moving) line.classList.add('moving');
      let y = down.clientY, target, frame;
      const mark = () => {
        for (const line of list.querySelectorAll('.drop-before, .drop-after')) line.classList.remove('drop-before', 'drop-after');
      };
      const follow = () => {
        // Scroll near the edges, faster the closer it gets.
        const edge = 90, below = innerHeight - 110;
        const speed = y < edge ? (y - edge) / 5 : y > below ? (y - below) / 5 : 0;
        if (speed) scrollBy(0, speed);
        const box = list.getBoundingClientRect();
        const line = document.elementFromPoint(box.left + box.width / 2, Math.min(Math.max(y, 1), innerHeight - 1))?.closest('.entry');
        if (line) {
          const middle = line.getBoundingClientRect();
          target = { line, after: y > middle.top + middle.height / 2 };
        }
        mark();
        target?.line.classList.add(target.after ? 'drop-after' : 'drop-before');
        frame = requestAnimationFrame(follow);
      };
      const end = async (event) => {
        cancelAnimationFrame(frame);
        handle.removeEventListener('pointermove', move);
        mark();
        for (const line of moving) line.classList.remove('moving');
        if (event.type !== 'pointerup' || !target) return;
        const { channelEntries: all } = state;
        let index = all.findIndex((e) => e.id === target.line.dataset.id) + (target.after ? 1 : 0);
        while (index < all.length && ids.has(all[index].id)) index++;
        const chosen = all.filter((e) => ids.has(e.id));
        await store.moveChannelEntries(chosen, all[index]);
        selected.clear();
        updateBar();
      };
      const move = (event) => { y = event.clientY; };
      handle.addEventListener('pointermove', move);
      handle.addEventListener('pointerup', end, { once: true });
      handle.addEventListener('pointercancel', end, { once: true });
      follow();
    });
    return handle;
  }

  function update() {
    const isConnected = state.connection === 'connected';
    const isNew = isConnected && !wasConnected;
    wasConnected = isConnected;
    if (isNew) load();
    const { channelEntries: entries, channelListError: error } = state;
    searchBar.hidden = !entries.length;
    // Thousands of rows, so only after a change that they show.
    const now = entries.length ? entries : `${state.connection} ${error}`;
    if (shown === now) return;
    shown = now;
    updateHead();
    updateBar();
    if (!entries.length) {
      render(list, connectionPlaceholder() ?? (error ? placeholder('list', t('Keine Kanäle'), error) : spinner(t('Lade Kanäle …'))));
      return;
    }
    const found = search ? entries.filter((e) => !e.isGroup && (contains(e.name, search) || contains(e.provider, search) || String(e.number) === search)) : entries;
    render(list, found.length ? found.map(row) : placeholder('search', t('Keine Treffer')));
  }

  updateHead();
  return { element, update };
}

// --- Actions ---

const channelActions = (entry) => [
  { title: t('Bearbeiten'), symbol: 'pencil', action: () => editChannel(entry) },
  { title: t('Duplizieren'), symbol: 'copy', action: () => editChannel(entry, { isCopy: true }) },
  { title: t('Verschieben'), symbol: 'swap-vertical', action: () => chooseTarget([entry]) },
  { title: t('Trenner davor einfügen'), symbol: 'separator', action: () => editGroup(undefined, entry) },
  { title: t('Löschen'), symbol: 'trash', destructive: true, action: () => askAndDelete([entry]) },
];

const groupActions = (group) => [
  { title: t('Bearbeiten'), symbol: 'pencil', action: () => editGroup(group) },
  { title: t('Kanal hinzufügen'), symbol: 'plus', action: () => editChannel(undefined, { before: endOf(group) }) },
  { title: t('Mit Kanälen verschieben'), symbol: 'swap-vertical', action: () => chooseTarget(membersOf(group)) },
  { title: t('Trenner löschen'), symbol: 'trash', destructive: true, action: () => askAndDelete([group]) },
];

async function askAndDelete(entries) {
  const channels = entries.filter((entry) => !entry.isGroup);
  const title = channels.length === 0 ? t('Trenner löschen?')
    : channels.length === 1 && entries.length === 1 ? t('Kanal „%@“ löschen?', titleOf(channels[0])) : t('%@ Einträge löschen?', entries.length);
  const message = channels.length ? t('Das ändert die Kanalliste des VDR.') : t('Seine Kanäle bleiben erhalten.');
  if (!await confirmDialog(title, message, t('Löschen'))) return false;
  return store.deleteChannelEntries(entries);
}

/** Asks where to put the entries: useful in long lists, where dragging takes too long. */
function chooseTarget(entries, done) {
  const ids = new Set(entries.map((entry) => entry.id));
  const all = state.channelEntries;
  const free = (index) => { while (index < all.length && ids.has(all[index].id)) index++; return all[index]; };
  const move = async (before) => {
    dialog.close();
    if (await store.moveChannelEntries(entries, before)) done?.();
  };
  const number = h('input', { type: 'number', min: 1, inputmode: 'numeric', 'aria-label': t('Nummer') });
  const option = (title, symbol, before) => h('button', { type: 'button', class: 'form-row link', onclick: () => move(before()) }, icon(symbol), h('span', null, title));
  const groups = all.filter((entry) => entry.isGroup && !ids.has(entry.id));
  const dialog = sheet(h('form', {
    class: 'editor',
    onsubmit: (event) => {
      event.preventDefault();
      const target = atNumber(Number(number.value));
      if (number.value) move(target && free(all.indexOf(target)));
    },
  },
    h('h2', null, t('Verschieben')),
    h('div', { class: 'rows' }, h('label', { class: 'form-row' }, h('span', null, t('Vor Kanal Nummer')), number, h('button', { class: 'round quiet', 'aria-label': t('Verschieben') }, icon('check')))),
    h('div', { class: 'rows targets' },
      option(t('An den Anfang'), 'up', () => free(0)),
      groups.map((group) => option(t('Ans Ende von „%@“', titleOf(group)), 'separator', () => {
        const end = all.findIndex((entry, index) => index > all.indexOf(group) && entry.isGroup);
        return end < 0 ? undefined : free(end);
      })),
      option(t('Ans Ende'), 'down', () => undefined)),
    h('div', { class: 'actions' }, button(t('Abbrechen'), { onclick: () => dialog.close() }))));
  dialog.classList.add('wide', 'compact');
}

// --- Editors ---

const line = (title, ...content) => h('label', { class: 'form-row' }, h('span', null, title), ...content);

function editor(title, content, save) {
  const submit = h('button', { class: 'prominent' }, t('Sichern'));
  const dialog = sheet(h('form', {
    class: 'editor',
    onsubmit: async (event) => {
      event.preventDefault();
      submit.disabled = true;
      const message = await save();
      submit.disabled = false;
      if (message) store.alert(message);
      else dialog.close();
    },
  }, h('h2', null, title), content, h('div', { class: 'actions' }, button(t('Abbrechen'), { onclick: () => dialog.close() }), submit)));
  dialog.classList.add('wide', 'compact');
  dialog.dataset.keep = ''; // a click next to it must not discard the changes
}

function editGroup(group, before) {
  const position = !group && h('input', { type: 'number', min: 1, value: before?.number ?? '', placeholder: t('am Ende') });
  const name = h('input', { type: 'text', class: 'full', value: group?.name ?? '', placeholder: t('Name'), 'aria-label': t('Name') });
  const number = h('input', { type: 'number', min: 1, max: 999999, value: group?.number || '', placeholder: t('fortlaufend') });
  editor(group ? t('Trenner bearbeiten') : t('Neuer Trenner'), [
    h('div', { class: 'rows' }, h('div', { class: 'form-row' }, name), position && line(t('Vor Kanal Nummer'), position), line(t('Kanäle zählen ab'), number)),
    h('p', { class: 'footer' }, t('Ohne Nummer wird fortlaufend gezählt.')),
  ], () => store.saveChannelEntry(group, { ...(group ? {} : { group: 1 }), name: name.value, number: number.value },
    position?.value ? atNumber(Number(position.value)) : undefined));
}

/** Labels of the plugin's fields. */
export const fields = () => ({
  source: t('Quelle'), frequency: t('Frequenz'), parameters: t('Parameter'), symbolRate: t('Symbolrate'),
  video: t('Video-PID'), audio: t('Audio-PIDs'), teletext: t('Teletext-PID'), ca: t('Verschlüsselung (CA)'),
  sid: t('Sender-ID (SID)'), nid: t('Netzwerk-ID (NID)'), tid: t('Transportstrom-ID (TID)'), rid: t('Radio-ID (RID)'),
});

async function editChannel(entry, { isCopy = false, before } = {}) {
  const data = entry ? await store.channelData(entry) : {};
  if (!data) return;
  const isNew = !entry || isCopy;
  if (isCopy) before = state.channelEntries[state.channelEntries.indexOf(entry) + 1];
  const inputs = {};
  const input = (name, attributes) => (inputs[name] = h('input', { type: 'text', value: data[name] ?? '', autocomplete: 'off', autocapitalize: 'off', spellcheck: 'false', ...attributes }));
  const sources = state.channelSources.some((source) => source.id === data.source) || !data.source
    ? state.channelSources : [{ id: data.source, name: '' }, ...state.channelSources];
  const labels = fields();
  const numeric = ['frequency', 'symbolRate', 'sid', 'nid', 'tid', 'rid'];
  const reception = Object.entries(labels).map(([name, label]) => line(label, name === 'source' && sources.length
    ? (inputs.source = h('select', null, sources.map((source) => h('option', { value: source.id, selected: source.id === (data.source ?? state.channelEntries.find((e) => e.source)?.source) }, [source.id, source.name].filter(Boolean).join(' · ')))))
    : input(name, numeric.includes(name) ? { inputmode: 'numeric' } : {})));
  editor(isNew ? t('Neuer Kanal') : t('Kanal bearbeiten'), [
    h('div', { class: 'rows' }, line(t('Name'), input('name')), line(t('Kurzname'), input('shortName')), line(t('Anbieter'), input('provider'))),
    h('details', { class: 'reception', open: isNew }, h('summary', null, t('Empfangsdaten')), h('div', { class: 'rows' }, reception),
      h('p', { class: 'footer' }, isCopy
        ? t('Ein zweiter Kanal muss sich in Quelle, NID, TID oder SID unterscheiden.')
        : t('Schreibweise wie in der channels.conf des VDR.'))),
  ], () => {
    const changes = {};
    for (const [name, { value }] of Object.entries(inputs)) if (isNew || value.trim() !== (data[name] ?? '')) changes[name] = value.trim();
    if (!isNew && !Object.keys(changes).length) return undefined;
    return store.saveChannelEntry(isNew ? undefined : entry, changes, before);
  });
}

// --- Export and import ---

function exportList() {
  h('a', { href: '/api/channels.conf', download: 'channels.conf' }).click();
}

function chooseImport() {
  const input = h('input', { type: 'file', onchange: () => { if (input.files[0]) importFile(input.files[0]); } });
  input.click();
}

/** Shows what would change before anything is replaced. */
async function importFile(file) {
  const result = await store.importChannels(file, { isTest: true });
  if (!result) return;
  const run = async (isAdding) => {
    dialog.close();
    if (await store.importChannels(file, { isAdding })) store.notify(t('Die Kanalliste ist übernommen.'));
  };
  const dialog = sheet(h('form', { class: 'editor', method: 'dialog' }, h('h2', null, t('Kanalliste importieren')),
    h('div', { class: 'chips center' }, chip(t('%@ Kanäle', result.channels), 'list'), chip(t('%@ neu', result.added), 'plus', 'tinted'), chip(t('%@ entfallen', result.removed), 'minus', result.removed ? 'orange' : '')),
    h('p', null, t('„Ersetzen“ übernimmt die Datei mit ihrer Reihenfolge und ihren Trennern. „Nur neue“ hängt fehlende Kanäle an.')),
    result.kept > 0 && h('p', null, t('%@ Kanäle bleiben am Ende der Liste, weil Timer sie verwenden.', result.kept)),
    h('p', { class: 'footer' }, t('Die bisherige Liste sichert der VDR als channels.conf.vdrpilot.')),
    h('div', { class: 'actions' }, button(t('Abbrechen'), { onclick: () => dialog.close() }),
      button(t('Nur neue'), { disabled: !result.added, onclick: () => run(true) }), button(t('Ersetzen'), { className: 'destructive', onclick: () => run(false) }))));
  dialog.classList.add('wide', 'compact');
}
