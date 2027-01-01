// Tab "Einstellungen": overview with five sub-screens.

import { t } from '../i18n.js';
import * as store from '../store.js';
import { settings, state } from '../store.js';
import { button, h, header, icon, render, spinner } from '../ui.js';

const accents = { blue: 'Blau', teal: 'Türkis', green: 'Grün', orange: 'Orange', red: 'Rot', pink: 'Pink', purple: 'Violett', indigo: 'Indigo' };

export const settingsScreen = (page) => ({ server: serverScreen, appearance, remote, recordings, timers }[page] ?? overview)();

const screen = (title, ...content) => h('div', { class: 'screen narrow' }, header({ title, back: '#/settings' }), content);
const group = (title, rows, footer) => h('section', { class: 'group' }, title && h('h2', null, title), h('div', { class: 'rows' }, rows), footer && h('p', { class: 'footer' }, footer));
const row = (title, control) => h('label', { class: 'form-row' }, h('span', null, title), control);
const toggle = (title, checked, onchange) => row(title, h('input', { type: 'checkbox', role: 'switch', checked, onchange: (event) => onchange(event.target.checked) }));

/** In narrow windows this is the tab "More", with the screens that have no tab there. */
function overview() {
  const element = h('div', { class: 'screen narrow' });
  const link = (title, symbol, path, detail) => h('a', { class: 'form-row link large', href: `#/${path}`, 'data-key': path }, icon(symbol), h('span', null, title, h('small', null, detail)), icon('right'));
  const update = () => render(element,
    header({ title: [h('span', { class: 'only-narrow' }, t('Mehr')), h('span', { class: 'only-wide' }, t('Einstellungen'))], large: true }),
    h('section', { class: 'group only-narrow' }, h('div', { class: 'rows' },
      link(t('Programmheft'), 'guide', 'guide', t('Alle Sender auf einer Zeitachse')),
      link(t('Kanäle'), 'list', 'channels', t('Sortieren und bearbeiten')),
      link(t('Teletext'), 'teletext', 'teletext', t('Nachrichten, Wetter und mehr')),
      link(t('Status'), 'gauge', 'status', t('Tuner, Signal und Auslastung')))),
    h('section', { class: 'group' }, h('h2', { class: 'only-narrow' }, t('Einstellungen')), h('div', { class: 'rows' },
      link(t('VDR Server'), 'server', 'settings/server', { connected: t('Verbunden'), failed: t('Keine Verbindung') }[state.connection] ?? t('Verbinde …')),
      link(t('Darstellung'), 'palette', 'settings/appearance', t('Akzentfarbe und Vorschau')),
      link(t('Fernbedienung'), 'picture', 'settings/remote', t('Aktualisierung und Bildqualität')),
      link(t('Aufnahmen'), 'film', 'settings/recordings', t('Export als MKV oder DVD')),
      link(t('Timer'), 'timer', 'settings/timers', t('Vorlauf und Nachlauf')))));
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

function recordings() {
  const format = h('div');
  const codecNames = { h264: 'H.264/MPEG-4-AVC', h265: 'H.265/HEVC' };
  const formatNames = { mkv: t('MKV-Datei'), dvd: t('DVD (ISO-Image)') };
  const encoderNames = { software: t('Software'), hardware: t('Hardware') };
  const choose = (name) => (value) => { store.set(name, value); update(); };
  let shown;
  const update = () => {
    const { formats, format: chosen, encoders, encoder, codecs, codec } = store.exportChoices();
    const key = JSON.stringify([formats, chosen, encoders, encoder, codecs, codec]);
    if (key === shown) return; // don't close an open menu
    shown = key;
    const formatGroup = group(t('Export'), [
      row(t('Format'), select(formats.map((name) => [name, formatNames[name]]), chosen, choose('exportFormat'))),
    ], chosen === 'dvd'
      ? t('Der VDR erstellt ein Image für eine DVD mit 4,7 GB, ohne Menü. Das Bild wird auf 720 × 576 Punkte verkleinert und nutzt den Platz so gut wie möglich aus. Je länger die Aufnahme, desto schlechter die Qualität, mehr als 4 Stunden sind nicht möglich.')
      : formats.includes('dvd') ? undefined : t('Für DVDs braucht der VDR die Programme dvdauthor und genisoimage und das Plugin vdrpilot ab Version 0.37.'));
    if (chosen === 'dvd') return render(format, formatGroup);
    render(format, formatGroup, group(undefined, [
      row(t('Encoder'), select(encoders.map((name) => [name, encoderNames[name]]), encoder, choose('exportEncoder'))),
    ], !encoders.length ? t('Auf dem VDR fehlt ein passender Video-Encoder.') : encoders.includes('hardware')
      ? t('Mit Hardware kodiert die Grafikkarte des VDR das Bild. Das ist meist schneller, bei gleicher Dateigröße ist das Bild aber etwas schlechter. Zur Wahl steht nur, was der VDR kann.')
      : t('Der VDR kann nur per Software kodieren. Für Hardware braucht er eine passende Grafikkarte und das Plugin vdrpilot ab Version 0.29. Was es erkannt hat, steht im Log des VDR.')),
    group(undefined, [
      row(t('Videoformat'), select(codecs.map((name) => [name, codecNames[name]]), codec, choose('exportCodec'))),
      row(t('Qualität'), select([['low', t('Niedrig')], ['medium', t('Mittel')], ['high', t('Qualität: Hoch')]], settings.exportQuality, (value) => store.set('exportQuality', value))),
    ], codec === 'h265'
      ? t('Der VDR begrenzt die MKV-Datei auf einen Teil der Bitrate der Aufnahme: niedrig auf etwa 28 %, mittel auf 42 % und hoch auf 60 %. UHD und HDR bleiben erhalten, die Umwandlung dauert dann aber deutlich länger. Das braucht das Plugin vdrpilot ab Version 0.28.')
      : t('Der VDR begrenzt die MKV-Datei auf einen Teil der Bitrate der Aufnahme: niedrig auf etwa 40 %, mittel auf 60 % und hoch auf 85 %. UHD wird auf 1080p verkleinert.')));
  };
  store.loadExports();
  update();
  return {
    element: screen(t('Aufnahmen'), format, group(undefined,
      [toggle(t('Werbung entfernen'), settings.removesCommercials, (on) => store.set('removesCommercials', on))],
      t('Ausgeschaltet sucht der VDR beim Export nicht nach Werbung. Dann kommt die ganze Aufnahme in die Datei, auch mit Vor- und Nachlauf. Schnittmarken zählen dann nicht.'))),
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
