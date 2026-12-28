// Tab "Einstellungen": overview with five sub-screens.

import { t } from '../i18n.js';
import * as store from '../store.js';
import { settings, state } from '../store.js';
import { statusScreen } from './status.js';
import { button, h, header, icon, render, spinner } from '../ui.js';

const accents = { blue: 'Blau', teal: 'Türkis', green: 'Grün', orange: 'Orange', red: 'Rot', pink: 'Pink', purple: 'Violett', indigo: 'Indigo' };

export const settingsScreen = (page) => ({ server: serverScreen, status: statusScreen, appearance, remote, timers }[page] ?? overview)();

const screen = (title, ...content) => h('div', { class: 'screen narrow' }, header({ title, back: '#/settings' }), content);
const group = (title, rows, footer) => h('section', { class: 'group' }, title && h('h2', null, title), h('div', { class: 'rows' }, rows), footer && h('p', { class: 'footer' }, footer));
const row = (title, control) => h('label', { class: 'form-row' }, h('span', null, title), control);
const toggle = (title, checked, onchange) => row(title, h('input', { type: 'checkbox', role: 'switch', checked, onchange: (event) => onchange(event.target.checked) }));

function overview() {
  const element = h('div', { class: 'screen narrow' });
  const link = (title, symbol, page, value) => h('a', { class: 'form-row link', href: `#/settings/${page}`, 'data-key': page }, icon(symbol), h('span', null, title), value && h('em', null, value), icon('right'));
  const update = () => render(element, header({ title: t('Einstellungen'), large: true }), group(undefined, [
    link(t('VDR Server'), 'server', 'server', { connected: t('Verbunden'), failed: t('Keine Verbindung') }[state.connection]),
    link(t('Status'), 'gauge', 'status'),
    link(t('Darstellung'), 'palette', 'appearance', t(accents[settings.accent])),
    link(t('Fernbedienung'), 'remote', 'remote'),
    link(t('Timer'), 'timer', 'timers'),
  ]));
  return { element, update };
}

function appearance() {
  const value = h('em');
  const swatches = Object.entries(accents).map(([name, title]) => h('button', {
    type: 'button', class: 'swatch', 'data-accent': name, title: t(title), 'aria-label': t(title), onclick: () => store.set('accent', name),
  }, icon('check')));
  const update = () => {
    value.textContent = t(accents[settings.accent]);
    for (const swatch of swatches) swatch.setAttribute('aria-pressed', String(swatch.dataset.accent === settings.accent));
  };
  const clips = h('div');
  const updateClips = () => render(clips, group(t('Aufnahmen'),
    [row(t('Vorschau'), select([['false', t('Standbild')], ['true', t('Kurzer Clip')]], settings.showsClips, (choice) => { store.set('showsClips', choice === 'true'); updateClips(); }))],
    settings.showsClips && t('Clips brauchen das Plugin vdrpilot ab Version 0.13 und je einige hundert KB. Bei „Bewegung reduzieren“ erscheint das Standbild.')));
  updateClips();
  return { element: screen(t('Darstellung'), group(undefined, [h('div', { class: 'form-row' }, h('span', null, t('Akzentfarbe')), value), h('div', { class: 'swatches' }, swatches)]), clips), update };
}

const select = (options, selected, onchange) => h('select', { onchange: (event) => onchange(event.target.value) },
  options.map(([value, title]) => h('option', { value, selected: String(value) === String(selected) }, title)));

function remote() {
  const interval = row(t('Intervall'), select([1, 2, 3, 5, 10, 30].map((s) => [s, `${s} s`]), settings.interval, (value) => store.set('interval', Number(value))));
  const quality = h('em', null, settings.quality);
  const update = () => { interval.hidden = !settings.autoRefresh; };
  return {
    element: screen(t('Fernbedienung'),
      group(t('Fernsehbild'), [toggle(t('Automatisch aktualisieren'), settings.autoRefresh, (on) => store.set('autoRefresh', on)), interval],
        t('Das Bild kommt vom Ausgabegerät des VDR (z. B. softhddevice). Hat der VDR keines, empfängt das Plugin vdrpilot den eingestellten Sender selbst.')),
      group(t('Bildqualität'), [
        row(t('Auflösung'), select(Object.entries(store.resolutions).map(([name, [w, height]]) => [name, `${w} × ${height}`]), settings.resolution, (value) => store.set('resolution', value))),
        h('label', { class: 'form-row' }, h('span', null, t('JPEG-Qualität')), quality, h('input', {
          type: 'range', min: 20, max: 100, step: 5, value: settings.quality,
          oninput: (event) => { quality.textContent = event.target.value; },
          onchange: (event) => store.set('quality', Number(event.target.value)),
        })),
      ])),
    update,
  };
}

function timers() {
  const stepper = (title, name, max, step) => {
    const value = h('em', { 'aria-live': 'polite' });
    const change = (by) => {
      store.set(name, Math.min(Math.max(settings[name] + by, 0), max));
      value.textContent = `${settings[name]} min`;
    };
    change(0);
    const key = (symbol, by, sign) => h('button', { type: 'button', 'aria-label': `${title} ${sign}`, onclick: () => change(by) }, icon(symbol));
    return h('div', { class: 'form-row' }, h('span', null, title), value, h('div', { class: 'stepper' }, key('minus', -step, '−'), key('plus', step, '+')));
  };
  return {
    element: screen(t('Timer'), group(undefined, [stepper(t('Vorlauf'), 'marginBefore', 30, 1), stepper(t('Nachlauf'), 'marginAfter', 60, 5)],
      t('Neue Timer beginnen um den Vorlauf früher und enden um den Nachlauf später als die Sendung laut EPG.'))),
  };
}

// --- VDR server ---

function serverScreen() {
  const status = h('div');
  const update = () => render(status, group(t('Status'), [connectionRow(),
    state.serverInfo && h('div', { class: 'form-row' }, h('span', null, t('Server')), h('em', null, state.serverInfo)),
    state.pluginVersion && h('div', { class: 'form-row' }, h('span', null, t('Plugin')), h('em', null, `vdrpilot ${state.pluginVersion}`))]));
  store.refreshServerInfo();
  return { element: screen(t('VDR Server'), status), update };
}

function connectionRow() {
  const host = location.hostname;
  switch (state.connection) {
    case 'connecting': return h('div', { class: 'form-row' }, spinner(t('Verbinde mit %@ …', host)));
    case 'connected': return h('div', { class: 'form-row good' }, icon('check'), h('span', null, t('Verbunden mit %@', host)));
    default: return h('div', { class: 'form-row problem' }, h('strong', null, icon('warning'), t('Keine Verbindung')), h('p', null, state.connectionError),
      button(t('Erneut versuchen'), { onclick: store.connect }));
  }
}
