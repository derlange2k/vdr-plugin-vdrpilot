// Tab "Remote": picture of the TV set and the remote control.

import * as i18n from '../i18n.js';
import { t } from '../i18n.js';
import * as store from '../store.js';
import { settings, state } from '../store.js';
import { confirmDialog, h, header, icon, iconButton, render, spinner } from '../ui.js';

/** VDR's names of the keys with symbol and title. */
const keys = {
  Up: ['up', 'Hoch'], Down: ['down', 'Runter'], Left: ['left', 'Links'], Right: ['right', 'Rechts'], Ok: [undefined, 'OK'],
  Menu: ['menu', 'Menü'], Back: ['undo', 'Zurück'], Info: ['info', 'Info'],
  Red: [undefined, 'Rot'], Green: [undefined, 'Grün'], Yellow: [undefined, 'Gelb'], Blue: [undefined, 'Blau'],
  Play: ['play', 'Wiedergabe'], Pause: ['pause', 'Pause'], Stop: ['stop', 'Stopp'], Record: ['record', 'Aufnahme'],
  FastFwd: ['forward', 'Vorspulen'], FastRew: ['rewind', 'Zurückspulen'], Next: ['next', 'Weiter'], Prev: ['previous', 'Zurück springen'],
  'Channel+': ['up', 'Kanal hoch'], 'Channel-': ['down', 'Kanal runter'], PrevChannel: ['swap', 'Letzter Kanal'],
  'Volume+': ['plus', 'Lauter'], 'Volume-': ['minus', 'Leiser'], Mute: ['mute', 'Stumm'],
  Audio: ['waveform', 'Audio'], Subtitles: ['captions', 'Untertitel'],
  Schedule: ['calendar', 'EPG'], Channels: ['list', 'Kanäle'], Timers: ['timer', 'Timer'],
  Recordings: ['film', 'Aufnahmen'], Setup: ['gear', 'Setup'], Commands: ['terminal', 'Befehle'],
};

const pages = { navigation: 'Navigation', numbers: 'Ziffern', playback: 'Wiedergabe', menus: 'Menüs' };

const key = (name, className = '') => iconButton(t(keys[name][1]), keys[name][0], () => store.press(name), `key ${className}`);
const wideKey = (name) => h('button', { type: 'button', class: 'glass labeled', onclick: () => store.press(name) }, icon(keys[name][0]), h('span', null, t(keys[name][1])));
const digit = (name, symbol) => h('button', { type: 'button', class: 'glass digit', 'aria-label': symbol ? t(keys[name][1]) : name, onclick: () => store.press(name) }, symbol ? icon(symbol) : name);
const colour = (name) => h('button', { type: 'button', class: `glass colour ${name.toLowerCase()}`, 'aria-label': t(keys[name][1]), title: t(keys[name][1]), onclick: () => store.press(name) }, h('span'));
const rocker = (title, up, down) => h('div', { class: 'rocker' }, key(up), h('span', { 'aria-hidden': 'true' }, title), key(down));

const sections = {
  navigation: () => h('div', { class: 'keys navigation' },
    h('div', { class: 'spread' }, key('Back'), key('Mute'), key('Info'), key('PrevChannel'), key('Menu')),
    h('div', { class: 'spread' }, rocker('VOL', 'Volume+', 'Volume-'),
      h('div', { class: 'cross' }, key('Up', 'cross-up'), key('Left', 'cross-left'),
        h('button', { type: 'button', class: 'round prominent ok', onclick: () => store.press('Ok') }, 'OK'),
        key('Right', 'cross-right'), key('Down', 'cross-down')),
      rocker('CH', 'Channel+', 'Channel-')),
    h('div', { class: 'four' }, ['Red', 'Green', 'Yellow', 'Blue'].map(colour))),
  numbers: () => h('div', { class: 'keys numbers' },
    ['1', '2', '3', '4', '5', '6', '7', '8', '9'].map((name) => digit(name)), digit('PrevChannel', 'swap'), digit('0'), digit('Ok', 'enter')),
  playback: () => h('div', { class: 'keys playback' },
    h('div', { class: 'center' }, ['FastRew', 'Play', 'Pause', 'Stop', 'FastFwd'].map((name) => key(name))),
    h('div', { class: 'center apart' }, key('Prev'), key('Record', 'big recording'), key('Next')),
    h('div', { class: 'three' }, ['Audio', 'Subtitles', 'Recordings'].map(wideKey))),
  menus: () => h('div', { class: 'keys three' }, ['Schedule', 'Channels', 'Timers', 'Recordings', 'Setup', 'Commands'].map(wideKey)),
};

export function remoteScreen() {
  const badge = h('span', { class: 'connection', role: 'img' });
  const picture = h('button', { type: 'button', class: 'screenshot', 'aria-label': t('Aktuelles Fernsehbild'), title: t('Tippen zum Aktualisieren'), onclick: store.refreshScreenshot });
  const backdrop = h('div', { class: 'backdrop tv' });

  // Narrow windows show one section at a time, wide ones all of them (see app.css).
  const picker = h('div', { class: 'picker', role: 'tablist' }, Object.entries(pages).map(([name, title]) =>
    h('button', { type: 'button', role: 'tab', 'data-page': name, onclick: () => store.set('remotePage', name) }, t(title))));
  const groups = Object.keys(pages).map((name) => h('section', { 'data-page': name, 'aria-label': t(pages[name]) }, h('h2', null, t(pages[name])), sections[name]()));

  async function switchOff() {
    if (await confirmDialog(t('VDR ausschalten?'), t('Der VDR fährt herunter, sofern keine Aufnahme läuft.'), t('Ausschalten'))) store.press('Power');
  }

  let timer, schedule, shown, isStopped = false;

  async function loop() {
    clearTimeout(timer);
    if (isStopped || document.hidden || state.connection === 'connecting') return;
    await store.refreshScreenshot();
    clearTimeout(timer);
    if (!isStopped && settings.autoRefresh) timer = setTimeout(loop, Math.max(settings.interval, 1) * 1000);
  }

  function update() {
    const titles = { connecting: t('Verbinde'), connected: t('Verbunden'), failed: t('Nicht verbunden') };
    badge.className = `connection ${state.connection}`;
    badge.title = titles[state.connection];
    badge.setAttribute('aria-label', badge.title);

    const page = pages[settings.remotePage] ? settings.remotePage : 'navigation';
    for (const element of picker.children) element.setAttribute('aria-selected', String(element.dataset.page === page));
    for (const element of groups) element.classList.toggle('selected', element.dataset.page === page);

    if (state.screenshot) {
      if (shown !== state.screenshot) {
        shown = state.screenshot;
        picture.replaceChildren(h('img', { src: shown, alt: '' }), h('span', { class: 'stamp' }, i18n.timeWithSeconds(state.screenshotDate)));
        backdrop.style.backgroundImage = `url("${shown}")`;
      }
    } else {
      shown = undefined;
      backdrop.style.backgroundImage = '';
      render(picture, {
        connecting: () => spinner(t('Verbinde …')),
      }[state.connection]?.() ?? [icon('picture'), h('span', null, state.screenshotError ?? t('Noch kein Bild'))]);
    }

    const next = [state.connection === 'connected', settings.autoRefresh, settings.interval].join();
    if (next !== schedule) {
      schedule = next;
      loop();
    }
  }

  document.addEventListener('visibilitychange', loop);
  return {
    element: h('div', { class: 'screen remote' }, backdrop,
      header({ title: t('Remote'), actions: [iconButton(t('Ausschalten'), 'power', switchOff), badge] }),
      h('div', { class: 'remote-layout' }, picture, h('div', { class: 'control' }, picker, groups))),
    update,
    destroy() {
      isStopped = true;
      clearTimeout(timer);
      document.removeEventListener('visibilitychange', loop);
    },
  };
}
