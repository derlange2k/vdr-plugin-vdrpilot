// "Programmheft": all channels below each other, their programmes of the next days on a timeline.
// The hours and the channels stay in place while scrolling.

import { channelLogo } from '../logos.js';
import * as i18n from '../i18n.js';
import { t } from '../i18n.js';
import * as store from '../store.js';
import { state } from '../store.js';
import { watch } from './player.js';
import { button, contextMenu, h, header, icon, iconButton, isNarrow, placeholder, render, showMenu, spinner } from '../ui.js';
import { channelAddress, connectionPlaceholder, eventAddress, groupNames, split, toggleTimer } from './now.js';

const DAYS = 7;
const HOURS = DAYS * 24;
const HOUR_WIDTH = 200;
/** Only the programmes in steps of so many hours around the visible ones are in the document. */
const STEP = 3;
const TIMES = ['06:00', '12:00', '18:00', '20:15', '22:00'];
const HALF_HOUR = 1800000;
const MAXIMUM_AGE = 30 * 60000;

/** Programmes by channel, without their descriptions, which need much memory with many channels. */
const schedules = new Map();
/** Kept for the way back from the details. */
let position, selectedGroup;

const begin = () => Math.floor(Date.now() / HALF_HOUR) * HALF_HOUR;

export function guideScreen() {
  if (!position || Date.now() - position.origin > 2 * 3600000) position = { origin: begin(), left: 0, top: 0 };
  const { origin } = position;
  const end = origin + HOURS * 3600000;
  const x = (time) => (time - origin) / 3600000 * HOUR_WIDTH;
  const left = (time) => `left:calc(var(--column) + ${Math.round(x(time))}px)`;

  const bar = h('div');
  const axis = h('div', { class: 'guide-axis', 'aria-hidden': 'true' });
  const line = h('div', { class: 'guide-now' });
  const rows = h('div');
  const overlay = h('div');
  const scroller = h('div', { class: 'guide' }, h('div', { class: 'guide-content', style: `width:calc(var(--column) + ${HOURS * HOUR_WIDTH}px)` }, axis, line, rows));
  /** Rows in or near the window with a function to draw them. */
  const visible = new Map();
  let shown, range, day, wasConnected = false, isGone = false;

  // --- Position ---

  const visibleTime = () => origin + Math.max(scroller.scrollLeft, 0) / HOUR_WIDTH * 3600000;

  function jump(time) {
    const behavior = matchMedia('(prefers-reduced-motion: reduce)').matches ? 'auto' : 'smooth';
    scroller.scrollTo({ left: Math.max(x(time), 0), top: scroller.scrollTop, behavior });
  }

  /** On the visible day, or on the next one if it is already over there. */
  const jumpToTime = (time) => jump(i18n.nextTime(time, new Date(Math.max(i18n.startOfDay(visibleTime()).getTime() - 1, Date.now()))).getTime());

  /** The same time on another day. */
  function showDay(date) {
    const time = new Date(visibleTime());
    date.setHours(time.getHours(), time.getMinutes());
    jump(date.getTime());
  }

  function chooseDay(event) {
    showMenu([{ heading: t('Tag wählen') }, ...Array.from({ length: DAYS }, (_, index) => {
      const date = i18n.startOfDay(origin);
      date.setDate(date.getDate() + index);
      return { title: dayName(date), checked: i18n.isSameDay(date, visibleTime()), action: () => showDay(date) };
    })], { anchor: event.currentTarget });
  }

  function chooseGroup(event) {
    const names = groupNames();
    const entry = (title, name) => ({ title, checked: name === selectedGroup || (!name && !names.includes(selectedGroup)), action: () => { selectedGroup = name; scroller.scrollTop = 0; update(); } });
    showMenu([{ heading: t('Kanalgruppe') }, entry(t('Alle Sender')), ...names.map((name) => entry(name, name))], { anchor: event.currentTarget });
  }

  function onScroll() {
    if (isGone) return;
    position.left = scroller.scrollLeft;
    position.top = scroller.scrollTop;
    const first = Math.floor(Math.max(scroller.scrollLeft, 0) / HOUR_WIDTH / STEP) * STEP;
    const length = Math.ceil(scroller.clientWidth / HOUR_WIDTH / STEP) * STEP;
    const next = [Math.max(first - STEP, 0), Math.min(first + length + 2 * STEP, HOURS)];
    if (String(next) !== String(range)) {
      range = next;
      drawAxis();
      for (const draw of visible.values()) draw();
    }
    if (dayName(visibleTime()) !== day) drawBar();
  }

  // --- Drawing ---

  function drawBar() {
    day = dayName(visibleTime());
    const names = groupNames();
    render(bar, header({
      title: t('Programmheft'), subtitle: day, isInMore: true, large: !isNarrow.matches,
      actions: [
        names.length > 0 && iconButton(t('Kanalgruppe'), 'stack', chooseGroup, names.includes(selectedGroup) ? 'active' : '', { 'data-key': 'group' }),
        iconButton(t('Tag wählen'), 'calendar', chooseDay, '', { 'data-key': 'day' }),
        iconButton(t('Aktualisieren'), 'refresh', reload, state.isLoadingChannels ? 'busy' : '', { 'data-key': 'refresh' }),
      ],
    }));
  }

  function drawAxis() {
    const ticks = [];
    for (let half = range[0] * 2; half < range[1] * 2; half++) ticks.push(h('span', { style: left(origin + half * HALF_HOUR) }, i18n.time(origin + half * HALF_HOUR)));
    axis.replaceChildren(h('div'), ...ticks);
  }

  const observer = new IntersectionObserver((entries) => {
    for (const { target, isIntersecting } of entries) {
      if (isIntersecting) enter(target);
      else leave(target);
    }
  }, { root: scroller, rootMargin: '300px 100000px' });

  function drawRows(channels) {
    observer.disconnect();
    for (const row of [...visible.keys()]) leave(row);
    rows.replaceChildren(...split(channels).flatMap((group) => [
      group.name && h('div', { class: 'guide-group' }, h('h2', null, group.name)),
      ...group.channels.map((channel) => {
        const row = h('div', { class: 'guide-row' });
        row.channel = channel;
        observer.observe(row);
        return row;
      }),
    ].filter(Boolean)));
  }

  function enter(row) {
    if (visible.has(row)) return;
    const { channel } = row;
    const abort = row.abort = new AbortController();
    let hasFailed = false;
    const draw = () => render(row, channelCell(channel), content(channel, hasFailed));
    visible.set(row, draw);
    draw();
    const cached = schedules.get(channel.id);
    if (cached && Date.now() - cached.loaded < MAXIMUM_AGE) return;
    // Don't ask for each channel that only passes by.
    setTimeout(async () => {
      if (abort.signal.aborted) return;
      try {
        const events = await store.schedule(channel, abort.signal);
        schedules.set(channel.id, { loaded: Date.now(), events: events.map(({ id, title, start, end }) => ({ id, title, start, end })) });
      } catch {
        hasFailed = true;
      }
      if (!abort.signal.aborted) draw();
    }, 150);
  }

  function leave(row) {
    row.abort?.abort();
    visible.delete(row);
    row.replaceChildren();
  }

  const channelCell = (channel) => h('a', { class: 'guide-channel', href: channelAddress(channel), 'data-key': channel.id, draggable: 'false' },
    h('div', { class: 'guide-logo' }, channelLogo(channel), h('span', { class: 'number' }, channel.number, channel.id === state.currentChannel?.id && h('span', { class: 'tint' }, icon('tv-play', t('Läuft gerade auf dem VDR'))))),
    h('strong', null, channel.name));

  function content(channel, hasFailed) {
    const events = schedules.get(channel.id)?.events;
    const message = !events ? hasFailed && t('Programm nicht geladen') : !events.length && t('Keine Programminformation');
    if (message) return h('div', { class: 'guide-message' }, h('span', null, message));
    if (!events) return undefined;
    const from = origin + range[0] * 3600000, to = Math.min(origin + range[1] * 3600000, end);
    return events.filter((event) => event.end > from && event.start < to).map((event) => cell(event, channel));
  }

  function cell(event, channel) {
    const from = Math.max(event.start, origin);
    // Two pixels between two programmes.
    const width = Math.max(Math.round(x(Math.min(event.end, end))) - Math.round(x(from)) - 2, 2);
    const now = Date.now();
    const timer = store.timerFor(event, channel);
    const times = `${i18n.time(event.start)} – ${i18n.time(event.end)}`;
    const mark = timer && icon('record-on', t('Timer'));
    const element = h('a', {
      class: `guide-event${width < 50 ? ' short' : ''}${event.start <= now && now < event.end ? ' highlighted' : ''}`,
      style: `${left(from)};width:${width}px`, href: eventAddress(event, channel), title: `${event.title}\n${times}`, draggable: 'false', 'data-key': `event ${channel.id} ${event.id}`,
    }, h('div', width < 30 ? { hidden: true } : null, h('strong', null, event.title), width >= 60 ? h('small', null, mark, i18n.time(event.start)) : mark));
    contextMenu(element, () => {
      const current = store.timerFor(event, channel);
      return [
        { title: current ? t('Timer löschen') : t('Aufnehmen'), symbol: current ? 'record-on' : 'record', action: () => toggleTimer(event, channel) },
        { title: t('Wiederholungen suchen'), symbol: 'search', action: () => { location.hash = `${eventAddress(event, channel)}/repeats`; } },
        { title: t('Live ansehen'), symbol: 'play', action: () => watch({ channel }) },
        { title: t('Umschalten'), symbol: 'tv-play', action: () => store.switchTo(channel) },
      ];
    });
    return element;
  }

  // --- Data ---

  async function load() {
    if (!state.channels.length) await store.loadProgramGuide();
    await store.loadTimers();
  }

  async function reload() {
    schedules.clear();
    await store.loadProgramGuide(true);
    if (isGone) return;
    shown = undefined;
    update();
  }

  function update() {
    const isConnected = state.connection === 'connected';
    if (isConnected && !wasConnected) load();
    wasConnected = isConnected;
    drawBar();
    line.setAttribute('style', left(Date.now()));
    const inGroup = state.channels.filter((channel) => channel.group === selectedGroup);
    const channels = selectedGroup && inGroup.length ? inGroup : state.channels;
    const key = channels.map((channel) => `${channel.id} ${channel.name} ${channel.logo}`).join();
    if (key !== shown) {
      const { left: x, top } = position;
      shown = key;
      drawRows(channels);
      scroller.scrollTo(x, top);
    }
    range = undefined;
    onScroll();
    scroller.hidden = !channels.length;
    render(overlay, !channels.length && (connectionPlaceholder() ?? (state.isLoadingChannels ? spinner(t('Lade Programm …')) : placeholder('tv-off', t('Keine Kanäle')))));
  }

  scroller.addEventListener('scroll', onScroll, { passive: true });
  addEventListener('resize', onScroll);
  const timer = setInterval(() => { if (!document.hidden) update(); }, 60000);
  const page = (direction) => scroller.scrollBy({ left: direction * (scroller.clientWidth - 200), behavior: 'smooth' });
  return {
    element: h('div', { class: 'screen guide-screen' }, bar,
      h('div', { class: 'jumps' },
        button(t('Jetzt'), { onclick: () => jump(Date.now() - HALF_HOUR / 6) }),
        TIMES.map((time) => button(i18n.time(i18n.nextTime(time)), { onclick: () => jumpToTime(time) })),
        h('button', { type: 'button', class: 'glass only-wide', title: t('Früher'), 'aria-label': t('Früher'), onclick: () => page(-1) }, icon('left')),
        h('button', { type: 'button', class: 'glass only-wide', title: t('Später'), 'aria-label': t('Später'), onclick: () => page(1) }, icon('right'))),
      scroller, overlay),
    update,
    destroy() {
      isGone = true;
      clearInterval(timer);
      observer.disconnect();
      for (const row of visible.keys()) row.abort.abort();
      removeEventListener('resize', onScroll);
    },
  };
}

function dayName(value) {
  const date = new Date(value);
  if (i18n.isSameDay(date, new Date())) return t('Heute');
  return i18n.isSameDay(date, i18n.tomorrow()) ? t('Morgen') : i18n.longDay(date);
}
