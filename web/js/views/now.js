// Tab "Jetzt": all channels with their present programme, the guide of one channel and
// the details of a programme.

import { channelLogo, hasLogos } from '../logos.js';
import * as i18n from '../i18n.js';
import { t } from '../i18n.js';
import * as store from '../store.js';
import { state } from '../store.js';
import { parseDescription } from '../description.js';
import { button, chip, confirmDialog, contextMenu, h, header, icon, iconButton, parents, placeholder, progress, render, sheet, showMenu, spinner } from '../ui.js';
import { watch } from './player.js';
import { openTeletext } from './teletext.js';

export const channelAddress = (channel) => `#/now/${encodeURIComponent(channel.id)}`;
export const eventAddress = (event, channel) => `${channelAddress(channel)}/${event.id}`;
const dayName = (date) => (i18n.isSameDay(date, new Date()) ? t('Heute') : t('Morgen'));
const isRunning = (event, now) => event.start <= now && now < event.end;

// --- Shared parts ---

/** Explains why there is nothing to show, or undefined if there is no reason. */
export function connectionPlaceholder() {
  switch (state.connection) {
    case 'failed':
      return placeholder('warning', t('Keine Verbindung'), state.connectionError,
        button(t('Erneut versuchen'), { className: 'prominent', onclick: store.connect }));
    case 'connecting':
      return spinner(t('Verbinde …'));
  }
}

export const noResults = (search) => placeholder('search', t('Keine Ergebnisse für „%@“', search), t('Prüfe die Schreibweise oder versuche eine neue Suche.'));

const pendingTimers = new Set();

/** Creates the programme's timer or, after asking, deletes the existing one. */
export async function toggleTimer(event, channel) {
  const timer = store.timerFor(event, channel);
  if (timer) {
    const message = timer.isRecording ? t('Die Aufnahme läuft bereits.') : undefined;
    if (await confirmDialog(t('Timer für „%@“ löschen?', event.title), message, t('Timer löschen'))) await store.deleteTimer(timer);
    return;
  }
  const key = `${channel.id} ${event.id}`;
  if (pendingTimers.has(key)) return; // tapped twice
  pendingTimers.add(key);
  try {
    await store.createTimer(event, channel);
  } finally {
    pendingTimers.delete(key);
  }
}

const timerButton = (event, channel) => {
  const timer = store.timerFor(event, channel);
  return iconButton(timer ? t('Timer löschen') : t('Aufnahme planen'), timer ? 'record-on' : 'record', () => toggleTimer(event, channel),
    timer ? 'recording' : 'quiet', { 'data-key': `timer ${channel.id} ${event.id}` });
};

const repeatsLink = (event, channel, className = '') => h('a', {
  class: `round ${className}`, href: `${eventAddress(event, channel)}/repeats`, title: t('Wiederholungen suchen'), 'aria-label': t('Wiederholungen suchen'),
  'data-key': `repeats ${channel.id} ${event.id}`,
}, icon('search'));

const switchButton = (channel) => iconButton(t('Umschalten'), 'tv-play', () => store.switchTo(channel));

/** Runs `action` every minute, on the minute. Returns a function to stop that. */
function everyMinute(action) {
  let timer;
  const wait = () => {
    timer = setTimeout(() => {
      wait();
      action();
    }, 60000 - (Date.now() % 60000) + 50);
  };
  wait();
  return () => clearTimeout(timer);
}

// --- Overview ---

let search = '';
let searchesDescriptions = false;
/** Only this group of channels is shown, undefined for all. */
let selectedGroup;
/** The programmes found last, kept for the way back from the details. */
let found = { key: undefined, result: undefined };

/** A single letter is part of nearly every programme. */
const MINIMUM_SEARCH = 2;

export const groupNames = () => [...new Set(state.channels.map((channel) => channel.group).filter(Boolean))];

function chooseGroup(event) {
  const names = groupNames();
  const entry = (title, name) => ({ title, checked: name === selectedGroup || (!name && !names.includes(selectedGroup)), action: () => { selectedGroup = name; store.changed(); } });
  showMenu([{ heading: t('Kanalgruppe') }, entry(t('Alle Sender')), ...names.map((name) => entry(name, name))], { anchor: event.currentTarget });
}

/** Successive channels of the same group, in the order of VDR. */
export function split(channels) {
  const groups = [];
  for (const channel of channels) {
    if (groups.length && groups.at(-1).name === channel.group) groups.at(-1).channels.push(channel);
    else groups.push({ name: channel.group, channels: [channel] });
  }
  return groups;
}

export function nowScreen() {
  const bar = h('div');
  const list = h('div');
  const overlay = h('div');
  const scope = h('div', { class: 'picker scope', role: 'group', 'aria-label': t('Suchen in') });
  let abort, delay;
  const field = h('input', {
    type: 'search', value: search, placeholder: t('Kanal oder Sendung'), 'aria-label': t('Kanal oder Sendung'),
    oninput: () => { search = field.value.trim(); update(); },
  });

  /** Looks for the text in all programmes, but not after each single letter. */
  function searchGuide() {
    const key = JSON.stringify([search, searchesDescriptions, state.connection === 'connected']);
    if (found.key === key) return;
    clearTimeout(delay);
    abort?.abort();
    if (search.length < MINIMUM_SEARCH) {
      found = { key, result: { entries: [] } };
      return;
    }
    // The last hits remain visible until there are new ones.
    found = { key, result: found.result?.entries.length ? found.result : undefined, isSearching: true };
    const mine = abort = new AbortController();
    delay = setTimeout(async () => {
      const result = await store.searchGuide(search, searchesDescriptions, mine.signal);
      if (!result || mine.signal.aborted) return;
      found = { key, result };
      update();
    }, 350);
  }

  function showResults() {
    searchGuide();
    const now = Date.now();
    const channels = state.channels.filter((channel) => i18n.contains(channel.name, search) || String(channel.number) === search);
    const { result, isSearching } = found;
    const entries = result?.entries.filter(({ event }) => event.end > now) ?? [];
    render(list, h('div', { class: 'results' },
      channels.length > 0 && h('section', null, h('h2', { class: 'section' }, icon('tv'), t('Sender')), channels.map((channel) =>
        h('div', { class: 'card row' }, h('a', { href: channelAddress(channel), 'data-key': `channel ${channel.id}` },
          h('div', { class: 'when' }, h('b', { class: 'quiet' }, channel.number)), channelLogo(channel), h('div', { class: 'what' }, h('strong', null, channel.name)))))),
      sections(entries, now),
      result?.note && h('p', { class: 'note' }, result.note)));
    if (channels.length || entries.length) return undefined;
    if (isSearching) return spinner(t('Suche im Programm …'));
    if (result?.failure) return placeholder('warning', t('Suche nicht möglich'), result.failure);
    return result?.note ? undefined : noResults(search);
  }

  let wasConnected = false;

  async function load() {
    await store.loadProgramGuide();
    await store.refreshCurrentChannel(true);
    await store.loadTimers();
  }

  function update() {
    const isConnected = state.connection === 'connected';
    if (isConnected && !wasConnected) load();
    wasConnected = isConnected;

    const time = state.guideTime;
    render(bar, header({
      title: time ? t('Was läuft um %@?', i18n.time(time)) : t('Was läuft jetzt?'),
      subtitle: time && dayName(time),
      large: true,
      actions: [
        groupNames().length > 0 && iconButton(t('Kanalgruppe'), 'stack', chooseGroup, groupNames().includes(selectedGroup) ? 'active' : '', { 'data-key': 'group' }),
        iconButton(t('Uhrzeit wählen'), 'clock', chooseTime, time ? 'active' : '', { 'data-key': 'time' }),
        iconButton(t('Aktualisieren'), 'refresh', () => store.loadProgramGuide(true), state.isLoadingChannels ? 'busy' : '', { 'data-key': 'refresh' }),
      ],
    }));

    scope.hidden = !search;
    render(scope, [[t('Titel'), false], [t('Mit Beschreibung'), true]].map(([title, value]) => h('button', {
      type: 'button', 'aria-pressed': String(value === searchesDescriptions), 'data-key': `scope ${value}`,
      onclick: () => { searchesDescriptions = value; update(); },
    }, title)));

    let message;
    if (search && state.channels.length) message = showResults();
    else {
      found = { key: undefined, result: undefined };
      const inGroup = state.channels.filter((channel) => channel.group === selectedGroup);
      const channels = selectedGroup && inGroup.length ? inGroup : state.channels;
      const showsDescription = channels.some((channel) => store.guideEvent(channel)?.description);
      const now = Date.now();
      render(list, split(channels).map((group) => [
        group.name && h('h2', { class: 'section' }, group.name),
        h('div', { class: `tiles now${showsDescription ? ' described' : ''}` }, group.channels.map((channel) => tile(channel, now, showsDescription))),
      ]));
    }
    if (!state.channels.length) {
      message = connectionPlaceholder()
        ?? (state.isLoadingChannels ? spinner(t('Lade Programm …')) : placeholder('tv-off', t('Keine Kanäle')));
    }
    render(overlay, message);
  }

  store.resetGuideTimeIfPassed();
  const stop = everyMinute(() => {
    store.resetGuideTimeIfPassed();
    store.refreshPresentEventsIfNeeded();
    update();
  });
  return {
    element: h('div', { class: 'screen wide' }, bar, h('label', { class: 'search' }, icon('search'), field), scope, list, overlay), update,
    destroy() {
      stop();
      clearTimeout(delay);
      abort?.abort();
      if (found.isSearching) found = { key: undefined, result: undefined };
    },
  };
}

/**
 * The head opens the channel's guide, the programme its details. Below are recording,
 * switching, repeats and live TV; a long touch shows the same with names.
 */
function tile(channel, now, showsDescription) {
  const event = store.guideEvent(channel);
  const isCurrent = channel.id === state.currentChannel?.id;
  const excerpt = event?.description?.replace(/\s+/g, ' ');
  const unavailable = (label, symbol) => iconButton(label, symbol, undefined, '', { disabled: true });
  const subtitle = event?.shortText !== event?.title && event?.shortText;
  const element = h('div', { class: 'tile highlighted' },
    h('a', { class: `tile-head${hasLogos(state.channels) ? ' with-logo' : ''}`, href: channelAddress(channel), 'data-key': channel.id, draggable: 'false' },
      channelLogo(channel), h('span', { class: 'number' }, channel.number), h('strong', null, channel.name),
      channel.isRadio && icon('radio', t('Radio')),
      isCurrent && h('span', { class: 'tint' }, icon('tv-play', t('Läuft gerade auf dem VDR')))),
    h('a', { class: 'tile-event', href: event ? eventAddress(event, channel) : channelAddress(channel), 'data-key': `now ${channel.id}`, draggable: 'false' },
      h('div', { class: 'times' }, event && [
        h('b', null, i18n.time(event.start)),
        event.start <= now ? progress(event, now) : '–',
        h('span', null, i18n.time(event.end)),
      ]),
      h('div', { class: `tile-text${subtitle ? ' titled' : ''}` }, event ? [
        h('strong', null, event.title),
        subtitle && h('span', null, subtitle),
        excerpt && h('p', null, excerpt),
      ] : h('span', { class: 'missing' }, t('Keine Programminformation'))),
      showsDescription && h('span', { class: 'more', 'aria-hidden': 'true' }, excerpt && t('mehr …'))),
    h('div', { class: 'tile-actions' },
      event ? timerButton(event, channel) : unavailable(t('Aufnehmen'), 'record'),
      iconButton(t('Umschalten'), 'tv-play', () => store.switchTo(channel), '', { 'data-key': `switch ${channel.id}` }),
      event ? repeatsLink(event, channel) : unavailable(t('Wiederholungen suchen'), 'search'),
      iconButton(t('Live ansehen'), 'play', () => watch({ channel }), '', { 'data-key': `watch ${channel.id}` })));
  contextMenu(element, () => {
    const current = store.guideEvent(channel);
    const timer = current && store.timerFor(current, channel);
    return [
      { title: t('Live ansehen'), symbol: 'play', action: () => watch({ channel }) },
      { title: t('Umschalten'), symbol: 'tv-play', action: () => store.switchTo(channel) },
      channel.hasTeletext && { title: t('Teletext'), symbol: 'teletext', action: () => openTeletext(channel) },
      current && { title: timer ? t('Timer löschen') : t('Aufnehmen'), symbol: timer ? 'record-on' : 'record', action: () => toggleTimer(current, channel) },
      current && { title: t('Wiederholungen suchen'), symbol: 'search', action: () => { location.hash = `${eventAddress(current, channel)}/repeats`; } },
    ];
  });
  return element;
}

function chooseTime() {
  const two = (value) => String(value).padStart(2, '0');
  const selected = state.guideTime;
  const input = h('input', {
    type: 'time', class: 'time', 'aria-label': t('Uhrzeit wählen'), required: true,
    value: selected ? `${two(selected.getHours())}:${two(selected.getMinutes())}` : '20:15',
    oninput: () => describe(),
  });
  const day = h('p');
  const describe = () => { day.textContent = input.value ? dayName(i18n.nextTime(input.value)) : ' '; };
  describe();
  const form = h('form', {
    onsubmit: (event) => {
      event.preventDefault();
      dialog.close();
      store.showGuide(i18n.nextTime(input.value));
    },
  }, h('h2', null, t('Uhrzeit wählen')), day, input,
    h('button', { class: 'prominent' }, t('Anzeigen')),
    button(t('Jetzt'), { onclick: () => { dialog.close(); store.showGuide(undefined); } }));
  const dialog = sheet(form);
}

// --- Guide of one channel ---

/** Schedules are kept for the way from the list to the details and back. */
const schedules = new Map();

/** Loads what a screen of this channel needs, also if it is the first one shown. */
function channelLoader(channelID, update) {
  const loader = { channel: undefined, events: schedules.get(channelID), isLoading: false, isMissing: false };
  let started = false;
  loader.load = async () => {
    loader.isLoading = true;
    update();
    if (!state.channels.length) await store.loadProgramGuide();
    loader.channel = state.channels.find((c) => c.id === channelID);
    if (loader.channel) {
      loader.events = await store.upcomingEvents(loader.channel);
      schedules.set(channelID, loader.events);
    } else loader.isMissing = state.channels.length > 0;
    loader.isLoading = false;
    update();
    await store.loadTimers();
  };
  loader.check = () => {
    loader.channel ??= state.channels.find((c) => c.id === channelID);
    if (state.connection !== 'connected' || started) return;
    started = true;
    loader.load();
  };
  return loader;
}

export function channelScreen(channelID) {
  const opener = parents.get(`now/${encodeURIComponent(channelID)}`) ?? 'now';
  const element = h('div', { class: 'screen' });
  const loader = channelLoader(channelID, () => update());

  function update() {
    loader.check();
    const { channel, isLoading } = loader;
    const now = Date.now();
    const events = loader.events?.filter((event) => event.end > now);
    let content;
    if (!channel) content = loader.isMissing ? placeholder('tv-off', t('Der VDR kennt diesen Sender nicht.')) : connectionPlaceholder() ?? spinner(t('Lade Programm …'));
    else if (events?.length) content = days(events).map(([day, list]) => h('section', null, h('h2', { class: 'section' }, icon('calendar'), day), list.map((event) => row(event, channel, now))));
    else if (isLoading || !events) content = connectionPlaceholder() ?? spinner(t('Lade Programm …'));
    else content = placeholder('calendar', t('Keine Programminformation'), t('Für %@ liegen keine EPG-Daten vor.', channel.name));

    render(element,
      header({ back: `#/${opener}`, actions: channel && [
        iconButton(t('Aktualisieren'), 'refresh', loader.load, isLoading ? 'busy' : '', { 'data-key': 'refresh' }), switchButton(channel)] }),
      channel && h('div', { class: 'channel-head' },
        channelLogo(channel, 'large'),
        h('div', { class: 'channel-title' }, h('h1', null, channel.name),
          h('div', { class: 'chips' }, chip(t('Kanal %@', channel.number), 'number'), channel.isRadio && chip(t('Radio'), 'radio'))),
        h('div', { class: 'channel-actions' },
          channel.hasTeletext && button(t('Teletext'), { symbol: 'teletext', onclick: () => openTeletext(channel), 'data-key': 'teletext' }),
          button(t('Live ansehen'), { symbol: 'play', className: 'prominent', onclick: () => watch({ channel }), 'data-key': 'watch' }))),
      content);
  }
  return { element, update, destroy: everyMinute(update) };
}

/** Groups a sorted list by days. Returns pairs of the day's name and its entries. */
export function days(events, start = (event) => event.start) {
  const result = new Map();
  for (const event of events) {
    const key = i18n.startOfDay(start(event)).getTime();
    if (!result.has(key)) result.set(key, []);
    result.get(key).push(event);
  }
  return [...result].map(([day, list]) => {
    const date = new Date(day);
    const title = i18n.isSameDay(date, new Date()) ? t('Heute') : i18n.isSameDay(date, i18n.tomorrow()) ? t('Morgen') : i18n.longDay(date);
    return [title, list];
  });
}

/** Programmes of several channels, sorted by time. */
const sections = (entries, now) => days(entries, ({ event }) => event.start).map(([day, list]) =>
  h('section', null, h('h2', { class: 'section' }, icon('calendar'), day), list.map(({ event, channel }) => row(event, channel, now, true))));

function row(event, channel, now, showsChannel = false) {
  const running = isRunning(event, now);
  return h('div', { class: `card row${running ? ' highlighted' : ''}` },
    h('a', { href: eventAddress(event, channel), 'data-key': `event ${channel.id} ${event.id}` },
      h('div', { class: 'when' }, h('b', { class: running ? 'tint' : '' }, i18n.time(event.start)), h('span', null, i18n.time(event.end))),
      h('div', { class: 'what' }, h('strong', null, event.title), showsChannel && h('span', { class: 'tint' }, channelLogo(channel, 'small'), channel.name),
        event.shortText && h('span', null, event.shortText),
        running && h('div', { class: 'running' }, chip(t('Läuft'), 'live', 'tinted'), progress(event, now)))),
    timerButton(event, channel));
}

// --- Programme ---

export function eventScreen(channelID, eventID) {
  const element = h('div', { class: 'screen' });
  const loader = channelLoader(channelID, () => update());
  // Opened from a search or an overview, the programme may be missing in an older schedule.
  if (loader.events?.some((e) => String(e.id) === eventID)) loader.check = () => { loader.channel ??= state.channels.find((c) => c.id === channelID); };
  const opener = parents.get(`now/${encodeURIComponent(channelID)}/${eventID}`);
  let known; // remains visible after its end

  function update() {
    loader.check();
    const { channel } = loader;
    const event = known ??= loader.events?.find((e) => String(e.id) === eventID);
    const back = `#/${opener ?? `now/${encodeURIComponent(channelID)}`}`;
    if (!channel || !event) {
      const isMissing = loader.isMissing || (loader.events && !loader.isLoading);
      return render(element, header({ back }),
        isMissing ? placeholder('calendar', t('Keine Programminformation')) : connectionPlaceholder() ?? spinner(t('Lade Programm …')));
    }
    const now = Date.now();
    const running = isRunning(event, now);
    render(element,
      header({ back, actions: [timerButton(event, channel), repeatsLink(event, channel), switchButton(channel)] }),
      detailHead(event.title, [channelLogo(channel), `${channel.number}  ${channel.name}`], event.shortText),
      h('div', { class: 'card facts' },
        h('div', null, fact(days([event])[0][0], `${i18n.time(event.start)} – ${i18n.time(event.end)}`), fact(t('Dauer'), i18n.duration(event.duration))),
        running && [progress(event, now), h('div', { class: 'state' }, h('span', { class: 'tint' }, icon('live'), t('Läuft')),
          h('span', null, t('noch %@', i18n.duration(Math.max((event.end - now) / 1000, 60)))))]),
      description(event.description, event.shortText),
      h('div', { class: 'bottom-action' }, button(running ? t('Live ansehen') : t('%@ live ansehen', channel.name),
        { symbol: 'play', className: 'prominent', onclick: () => watch({ channel }), 'data-key': 'watch' })));
  }
  return { element, update, destroy: everyMinute(update) };
}

// --- Repeats ---

/** Other programmes with the same title on all channels. */
export function repeatsScreen(channelID, eventID) {
  const element = h('div', { class: 'screen' });
  const own = `now/${encodeURIComponent(channelID)}/${eventID}`;
  const opener = parents.get(`${own}/repeats`) ?? own;
  let entries, failure, isLoading = false, wasConnected = false, isStopped = false;
  const title = () => schedules.get(channelID)?.find((e) => String(e.id) === eventID)?.title
    ?? [state.presentEvents, state.guideTimeEvents].map((events) => events.get(channelID)).find((e) => String(e?.id) === eventID)?.title
    ?? entries?.[0]?.event.title;

  async function load() {
    isLoading = true;
    update();
    if (!state.channels.length) await store.loadProgramGuide();
    const result = await store.repeats(channelID, eventID);
    if (isStopped) return;
    ({ entries, failure } = result);
    isLoading = false;
    update();
    await store.loadTimers();
  }

  function update() {
    const isConnected = state.connection === 'connected';
    if (isConnected && !wasConnected) {
      wasConnected = true;
      return load();
    }
    wasConnected = isConnected;
    const now = Date.now();
    const visible = entries?.filter(({ event }) => event.end > now) ?? [];
    const name = title();
    render(element,
      header({ title: t('Wiederholungen'), subtitle: name, back: `#/${opener}`, actions: iconButton(t('Aktualisieren'), 'refresh', load, isLoading ? 'busy' : '', { 'data-key': 'refresh' }) }),
      visible.length ? sections(visible, now)
        : isLoading || !entries ? connectionPlaceholder() ?? spinner(t('Suche Wiederholungen …'))
          : failure ? connectionPlaceholder() ?? placeholder('warning', t('Suche nicht möglich'), failure)
            : placeholder('search', t('Keine Wiederholungen'), name && t('„%@“ kommt im Programm der nächsten Tage nicht noch einmal vor.', name)));
  }
  return { element, update, destroy() { isStopped = true; } };
}

export const detailHead = (title, subtitle, shortText) => h('div', { class: 'detail-head' },
  h('h1', null, title), subtitle && h('p', null, subtitle), shortText && shortText !== title && h('p', { class: 'secondary' }, shortText));

const fact = (title, value) => h('div', null, h('span', null, title), h('strong', null, value));

/** The text in paragraphs, the cast and further details in cards of their own. */
export function description(text, known) {
  if (!text) return undefined;
  const { paragraphs, cast, details } = parseDescription(text, known);
  const card = (symbol, title, ...content) => h('div', { class: 'card description' }, h('h2', null, icon(symbol), title), content);
  return [
    paragraphs.length > 0 && card('text', t('Beschreibung'), paragraphs.map((paragraph) => h('p', null, paragraph))),
    cast.length > 0 && card('people', t('Besetzung'), h('ul', { class: 'cast' }, cast.map(({ name, role }) => h('li', null, h('strong', null, name), role && h('span', null, role))))),
    details.length > 0 && card('info', t('Weitere Angaben'), h('dl', { class: 'details' }, details.map(({ label, value }) => h('div', null, h('dt', null, label), h('dd', null, value))))),
  ];
}
