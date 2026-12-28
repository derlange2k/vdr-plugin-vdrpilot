// Settings, "Status": what VDR and its computer are doing, updated every other second.

import { vdr } from '../api.js';
import * as i18n from '../i18n.js';
import { t } from '../i18n.js';
import { button, chip, h, header, icon, morph, placeholder, progress, render, spinner } from '../ui.js';

const INTERVAL = 2000;
const HISTORY = 60; // values, two minutes

const number = (value, digits = 0, options = {}) => new Intl.NumberFormat(i18n.locale, { maximumFractionDigits: digits, ...options }).format(value);
const percent = (value) => number(value / 100, 0, { style: 'percent' });

/** Memory is usually given with 1024 instead of 1000. */
const memory = (value) => value < 2 ** 30 ? `${number(value / 2 ** 20)} MB` : `${number(value / 2 ** 30, 1)} GB`;

function uptime(seconds) {
  const days = Math.floor(seconds / 86400);
  if (!days) return i18n.duration(seconds);
  const hours = Math.floor((seconds % 86400) / 3600);
  const unit = (value, name) => new Intl.NumberFormat(i18n.locale, { style: 'unit', unit: name, unitDisplay: 'long' }).format(value);
  return [unit(days, 'day'), hours > 0 && unit(hours, 'hour')].filter(Boolean).join(', ');
}

const lastPart = (title) => title.split('~').at(-1).replace(/^[%@]+/, '');

export function statusScreen() {
  const content = h('div', { class: 'status' }, spinner());
  const history = [];
  let timer, current, isGone = false;

  async function load() {
    clearTimeout(timer);
    if (isGone || document.hidden) return;
    try {
      const reply = await vdr.system();
      if (isGone) return;
      if (reply.system.load !== undefined) history.push(reply.system.load);
      history.splice(0, history.length - HISTORY);
      const next = h('div', { class: 'status' }, live(reply.live), tuners(reply.tuners), server(reply, history), software(reply));
      if (current) morph(content, next);
      else content.replaceChildren(...next.childNodes);
      current = reply;
    } catch (error) {
      if (isGone) return;
      current = undefined;
      render(content, placeholder('warning', t('Kein Status'), error.message, error.code !== 'too_old' && button(t('Erneut versuchen'), { onclick: load })));
      if (error.code === 'too_old') return;
    }
    timer = setTimeout(load, INTERVAL);
  }

  const onVisible = () => { if (!document.hidden) load(); };
  document.addEventListener('visibilitychange', onVisible);
  load();
  return {
    element: h('div', { class: 'screen' }, header({ title: t('Status'), back: '#/settings' }), content),
    destroy() {
      isGone = true;
      clearTimeout(timer);
      document.removeEventListener('visibilitychange', onVisible);
    },
  };
}

// --- Parts ---

const section = (title, ...content) => h('section', null, h('h2', null, title), content);
const facts = (rows) => h('dl', null, rows.filter(([, value]) => value !== undefined && value !== '').map(([title, value]) => h('div', null, h('dt', null, title), h('dd', null, value))));

function meter(title, value, note, isWeak) {
  return h('div', { class: 'meter' },
    h('div', null, h('span', null, title), h('strong', null, isWeak && icon('warning', t('Schwach')), value === undefined ? '–' : percent(value)), note && h('em', null, note)),
    h('div', { class: `progress${isWeak ? ' weak' : ''}`, role: 'meter', 'aria-label': title, 'aria-valuenow': value ?? 0, 'aria-valuemin': 0, 'aria-valuemax': 100 },
      h('div', { style: `width:${value ?? 0}%` })));
}

function ring(title, value, text, detail, isHigh) {
  const element = h('div', { class: `ring${isHigh ? ' high' : ''}` });
  const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
  svg.setAttribute('viewBox', '0 0 100 100');
  svg.setAttribute('aria-hidden', 'true');
  for (const part of ['track', 'value']) {
    const circle = document.createElementNS('http://www.w3.org/2000/svg', 'circle');
    for (const [name, v] of Object.entries({ cx: 50, cy: 50, r: 43, pathLength: 100, class: part })) circle.setAttribute(name, v);
    if (part === 'value') circle.setAttribute('style', `stroke-dasharray:${Math.min(Math.max(value, 0.01), 100)} 100`);
    svg.append(circle);
  }
  element.append(h('div', null, svg, h('strong', null, text)), h('span', null, isHigh && icon('warning', t('Hoch')), title), h('em', null, detail));
  return element;
}

// --- Current channel ---

function live(data) {
  if (!data) return section(t('Läuft gerade'), h('div', { class: 'card' }, h('p', { class: 'quiet' }, t('Auf dem VDR ist kein Sender eingestellt.'))));
  const { channel, event, video, audio } = data;
  const problem = { no_tuner: t('Kein Tuner frei, um das Format zu ermitteln.'), encrypted: t('Der Sender ist verschlüsselt und kann nicht entschlüsselt werden.'), no_signal: t('Der Sender liefert kein Signal.') }[data.error];
  const now = Date.now();
  return section(t('Läuft gerade'), h('div', { class: 'card' },
    h('div', { class: 'now-title' }, h('span', { class: 'number' }, channel.number), h('div', null, h('h3', null, channel.name),
      data.replaying ? h('p', null, t('Der VDR spielt gerade eine Aufnahme ab.')) : event && h('p', null, event.title))),
    event && !data.replaying && h('div', { class: 'now-time' }, h('span', null, i18n.time(new Date(event.start * 1000))),
      progress({ ...event, start: event.start * 1000 }, now), h('span', null, i18n.time(new Date((event.start + event.duration) * 1000)))),
    data.scanning && spinner(t('Format wird ermittelt …')),
    problem && h('p', { class: 'quiet' }, problem),
    video && h('div', { class: 'format' },
      h('strong', null, `${video.width} × ${video.height}`),
      h('div', { class: 'chips' }, chip(resolution(video), undefined, 'tinted'), video.hertz && chip(`${number(video.hertz, 2)} Hz`), chip(video.codec), video.aspect && chip(video.aspect), video.hdr && chip(video.hdr, undefined, 'tinted'), video.bits > 8 && chip(`${video.bits} Bit`), video.kbps && chip(rate(video.kbps)))),
    audio && !video && h('div', { class: 'chips' }, chip(t('Radio'), 'radio', 'tinted')),
    audio?.length > 0 && h('ul', { class: 'tracks' }, audio.map((track) => h('li', { class: track.current ? 'current' : '' }, icon(track.current ? 'check' : 'volume', track.current ? t('Ausgewählt') : undefined),
      h('div', null, h('span', null, track.name), h('em', null, [track.codec, layout(track.channels), track.kbps && `${number(track.kbps)} kbit/s`].filter(Boolean).join(' · ')))))),
    data.output && h('p', { class: 'quiet' }, t('Ausgabe über %@', data.output))));
}

const resolution = ({ height, width, interlaced }) => `${width > 2560 ? 'UHD' : height >= 720 ? 'HD' : 'SD'} ${height}${interlaced ? 'i' : 'p'}`;
const rate = (kbps) => `${number(kbps / 1000, 1)} Mbit/s`;
const layout = (channels) => ({ 1: 'Mono', 2: 'Stereo', 6: '5.1', 8: '7.1' }[channels] ?? (channels ? t('%@ Kanäle', channels) : ''));

// --- Tuners ---

function tuners(list) {
  return section(t('Tuner'), list.length ? h('div', { class: 'status-grid' }, list.map(tuner)) : h('div', { class: 'card' }, h('p', { class: 'quiet' }, t('Der VDR hat keinen Tuner.'))));
}

function tuner(data) {
  const uses = [
    data.recordings && [t('Aufnahme'), 'record-on', 'red', data.recordings.map(lastPart)],
    data.live && [t('Live'), 'tv', 'tinted', []],
    data.streams && [t('Stream'), 'live', 'tinted', data.streams],
  ].filter(Boolean);
  const place = [data.sourceName ?? data.source, data.frequency && `${number(data.frequency / 1000, 1, { useGrouping: false })} MHz`].filter(Boolean).join(' · ');
  return h('div', { class: 'card tuner' },
    h('div', { class: 'tuner-title' }, icon('antenna'), h('div', null, h('h3', null, `${t('Tuner')} ${data.number}`), h('p', null, [data.type, data.name].filter(Boolean).join(' · ')))),
    h('div', { class: 'chips' }, uses.length ? uses.map(([title, symbol, tint]) => chip(title, symbol, tint)) : chip(data.receiving ? t('Belegt') : t('Frei'), data.receiving ? undefined : 'check')),
    data.lock ? [
      meter(t('Signalstärke'), data.strength, data.dBm !== undefined && `${number(data.dBm, 1)} dBm`),
      meter(t('Signalqualität'), data.quality, data.cnr !== undefined && `${number(data.cnr, 1)} dB`, data.quality < 50),
    ] : h('p', { class: 'quiet' }, t('Kein Signal, der Tuner ist auf keinen Sender eingestellt.')),
    place && h('p', { class: 'quiet' }, place),
    uses.flatMap(([, , , names]) => names).map((name) => h('p', { class: 'use' }, name)));
}

// --- Computer ---

function server({ system, disk }, history) {
  const used = ({ total, free }) => (1 - free / total) * 100;
  const rings = [
    system.load !== undefined && ring(t('Prozessor'), system.load, percent(system.load), system.cores ? t('%@ Kerne', system.cores.length) : '', system.load >= 90),
    system.memory && ring(t('RAM'), used(system.memory), percent(used(system.memory)), t('%@ frei', memory(system.memory.free)), used(system.memory) >= 90),
    disk && ring(t('Festplatte'), used(disk), percent(used(disk)), t('%@ frei', i18n.bytes(disk.free)), used(disk) >= 95),
  ].filter(Boolean);
  return section(t('Server'), h('div', { class: 'card' },
    rings.length > 0 && h('div', { class: 'rings' }, rings),
    history.length > 1 && chart(history),
    system.cores && h('div', { class: 'cores', role: 'img', 'aria-label': `${t('Auslastung je Kern')}: ${system.cores.map(percent).join(', ')}` },
      system.cores.map((load, index) => h('div', { title: `${t('Kern %@', index + 1)}: ${percent(load)}` }, h('div', { style: `height:${Math.max(load, 2)}%` })))),
    system.cores && h('p', { class: 'caption' }, t('Auslastung je Kern')),
    facts([
      [t('Temperatur'), system.temperature !== undefined ? number(system.temperature, 0, { style: 'unit', unit: 'celsius' }) : undefined],
      [t('Mittlere Last'), system.average?.map((value) => number(value, 2, { minimumFractionDigits: 2 })).join(' · ')],
      [t('Auslagerung'), system.swap && t('%@ von %@', memory(system.swap.total - system.swap.free), memory(system.swap.total))],
      [t('Läuft seit'), system.uptime && uptime(system.uptime)],
      [t('Prozessor'), system.cpu], [t('System'), system.os], [t('Kernel'), system.kernel], [t('Name'), system.host],
    ])));
}

/** The load of the last two minutes, the newest value is on the right. */
function chart(values) {
  const x = (index) => 100 - (values.length - 1 - index) * (100 / (HISTORY - 1));
  const points = values.map((value, index) => `${x(index).toFixed(2)},${(40 - value * 0.38).toFixed(2)}`).join(' ');
  const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
  svg.setAttribute('viewBox', '0 0 100 41');
  svg.setAttribute('preserveAspectRatio', 'none');
  svg.setAttribute('aria-hidden', 'true');
  for (const [name, attributes] of [
    ['line', { x1: 0, x2: 100, y1: 21, y2: 21, class: 'grid' }], ['line', { x1: 0, x2: 100, y1: 2, y2: 2, class: 'grid' }], ['line', { x1: 0, x2: 100, y1: 40, y2: 40, class: 'grid' }],
    ['polygon', { points: `${x(0).toFixed(2)},40 ${points} 100,40`, class: 'area' }], ['polyline', { points, class: 'curve' }],
  ]) {
    const element = document.createElementNS('http://www.w3.org/2000/svg', name);
    for (const [key, value] of Object.entries(attributes)) element.setAttribute(key, value);
    svg.append(element);
  }
  const highest = Math.max(...values);
  return h('div', { class: 'history' }, h('div', null, svg, h('span', null, percent(100)), h('span', null, percent(50))),
    h('p', { class: 'caption' }, h('span', null, t('Prozessor, letzte 2 Minuten')), h('span', null, t('Höchstwert %@', percent(highest)))));
}

// --- VDR ---

function software({ vdr: info, process, streams }) {
  return section('VDR', h('div', { class: 'card' }, facts([
    [t('Version'), info.version], [t('Plugin'), `vdrpilot ${info.plugin}`],
    [t('Läuft seit'), process.uptime && uptime(process.uptime)],
    [t('Prozessor'), process.load !== undefined ? number(process.load / 100, 1, { style: 'percent', minimumFractionDigits: 1 }) : undefined],
    [t('Arbeitsspeicher'), process.memory && memory(process.memory)],
    [t('Kanäle'), number(info.channels)], [t('Aufnahmen'), number(info.recordings)],
    [t('Aktive Timer'), number(info.timers)], [t('Laufende Aufnahmen'), number(info.recording)],
    [t('Laufende Streams'), streams.length ? streams.map((stream) => stream.name).join(', ') : t('Keine')],
    [t('Video-Encoder'), info.encoder ?? t('Keiner')], ['FFmpeg', info.ffmpeg],
  ])));
}
