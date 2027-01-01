// Access to the VDR plugin vdrpilot (/api, /live …), which delivers this app as well.

import { t } from './i18n.js';

/** kind: "connection" (VDR can't be reached), "access" (plugin missing, too old or locked) or "command". */
export class VDRError extends Error {
  constructor(kind, message, code) {
    super(message);
    this.kind = kind;
    this.code = code;
  }
}

const seconds = (date) => String(Math.floor(date.getTime() / 1000));
const date = (value) => (value === undefined ? undefined : new Date(value * 1000));

// Browsers show some characters from programme guides (♥ ☀ ▶ © …) as coloured emoji.
// U+FE0E asks for the plain form.
const plainText = (text) => text.replace(/[\uFE0E\uFE0F]/g, '').replace(/[^\x00-\x7F]/gu, (c) => (/\p{Emoji}/u.test(c) ? c + '\uFE0E' : c));
const withoutSelectors = (text) => text.replace(/[\uFE0E\uFE0F]/g, '');

// --- Requests ---

/** The plugin doesn't take a "+" for a space, unlike the usual servers. */
const queryText = (query) => String(new URLSearchParams(query)).replaceAll('+', '%20');

function describe({ error, message }) {
  switch (error) {
    case 'no_tuner': return t('Kein Tuner frei. Der VDR nimmt gerade auf oder zeigt einen anderen Sender.');
    case 'too_many_streams': return t('Es laufen bereits so viele Streams, wie im Plugin vdrpilot erlaubt sind.');
    case 'no_signal':
      return message.includes('encrypted')
        ? t('Der Sender ist verschlüsselt und kann nicht entschlüsselt werden.')
        : t('Der Sender liefert kein Signal.');
    case 'no_teletext': return t('Dieser Sender hat keinen Teletext.');
    case 'unknown_channel': return t('Der VDR kennt diesen Sender nicht.');
    case 'cant_switch': return t('Der VDR kann nicht auf diesen Sender umschalten.');
    case 'no_picture': return t('Radiosender haben kein Bild.');
    case 'no_channel': return t('Auf dem VDR ist kein Sender eingestellt.');
    case 'no_encoder': return t('Auf dem VDR fehlt ein passender Video-Encoder.');
    case 'unreadable': case 'unplayable': case 'old_format': return t('Diese Aufnahme kann nicht wiedergegeben werden.');
    case 'keys_disabled': case 'too_many_keys': return t('Der VDR nimmt gerade keine Tasten an.');
    case 'changed': case 'unknown_timer': case 'unknown_recording': case 'unknown_event':
      return t('Die Liste ist nicht mehr aktuell. Bitte aktualisieren und noch einmal versuchen.');
    case 'bad_channel': case 'bad_group': {
      const field = message.split(':')[0];
      const label = { name: t('Name'), number: t('Nummer'), source: t('Quelle'), frequency: t('Frequenz'), parameters: t('Parameter'), symbolRate: t('Symbolrate'),
        video: t('Video-PID'), audio: t('Audio-PIDs'), teletext: t('Teletext-PID'), ca: t('Verschlüsselung (CA)'), sid: t('Sender-ID (SID)'),
        nid: t('Netzwerk-ID (NID)'), tid: t('Transportstrom-ID (TID)'), rid: t('Radio-ID (RID)') }[field];
      return label ? t('Bitte prüfe diese Angabe: %@', label) : t('Der VDR nimmt diese Angaben nicht an.');
    }
    case 'duplicate_channel': return t('Einen Kanal mit diesen Empfangsdaten gibt es schon. Quelle, NID, TID oder SID müssen sich unterscheiden.');
    case 'channel_used': return t('Ein Timer verwendet den Kanal „%@“. Lösche zuerst den Timer.', message);
    case 'last_channel': return t('Mindestens ein Kanal muss übrig bleiben.');
    case 'bad_line': return t('Zeile %@ der Datei ist kein gültiger Kanal. Es wurde nichts geändert.', message.match(/\d+/)?.[0] ?? '?');
    case 'no_channels': return t('Diese Datei enthält keine Kanäle.');
    case 'bad_body': return t('Diese Datei ist zu groß.');
    case 'no_backup': return t('Der VDR konnte die bisherige Liste nicht sichern. Es wurde nichts geändert.');
    case 'bad_timer': return t('Der VDR nimmt diese Angaben nicht an. Prüfe Titel, Beginn und Ende.');
    case 'timer_recording': return t('Die Aufnahme läuft bereits, daher lässt sich nur noch das Ende ändern.');
    case 'timer_automatic': return t('Der VDR passt die Zeiten dieses Timers selbst an das Programm an.');
    case 'in_use_timer': return t('Die Aufnahme läuft noch.');
    case 'in_use_replay': return t('Die Aufnahme wird gerade abgespielt.');
    case 'in_use_export': return t('Die Aufnahme wird gerade exportiert.');
    case 'no_export_directory': return t('Auf dem VDR ist kein Verzeichnis für Exporte eingestellt. Starte das Plugin vdrpilot mit der Option --export=<Verzeichnis>.');
    case 'cant_write': return t('Der VDR darf nicht in das Verzeichnis für Exporte schreiben.');
    case 'no_dvd': return t('Auf dem VDR fehlen die Programme dvdauthor und genisoimage.');
    case 'too_many_exports': return t('Es warten schon zu viele Aufnahmen auf den Export.');
    case 'in_use': return t('Die Aufnahme wird gerade bearbeitet.');
    default: return message;
  }
}

const unreachable = () => new VDRError('connection', t('Der VDR ist nicht erreichbar. Prüfe, ob er läuft und das Plugin vdrpilot geladen ist.'), 'unreachable');
const notThePlugin = () => new VDRError('access', t('Unerwartete Antwort. Läuft unter dieser Adresse das Plugin vdrpilot?'), 'not_the_plugin');

function failure(reply) {
  switch (reply.error) {
    case 'access_denied': return new VDRError('access', t('Zugriff verweigert.\nBitte die IP-Adresse dieses Geräts, mit einem Reverse Proxy dazwischen dessen Adresse, in der vdrpilothosts.conf des VDR freigeben oder, falls es diese Datei nicht gibt, in der svdrphosts.conf.'), reply.error);
    case 'web_page': case 'unknown_host': return new VDRError('access', t('Das Plugin vdrpilot kennt den Hostnamen dieser Seite nicht. Starte es mit der Option --host=<Name>. nginx muss außerdem den Header X-Forwarded-Host senden, siehe README.'), reply.error);
    case 'not_found': return new VDRError('access', t('Das Plugin vdrpilot auf dem VDR ist zu alt. Die App braucht Version 0.3 oder neuer.'), reply.error);
    case 'timeout': return new VDRError('connection', t('Der VDR antwortet nicht (Zeitüberschreitung).'), reply.error);
    case 'wrong_login': return new VDRError('access', t('Benutzer oder Passwort ist falsch.'), reply.error);
    default: return new VDRError('command', describe(reply), reply.error);
  }
}

async function load(path, { query, method = 'GET', timeout = 35, signal, body } = {}) {
  const url = query ? `${path}?${queryText(query)}` : path;
  // Not with AbortSignal.any(), Safari doesn't have it before version 17.4.
  const request = new AbortController();
  const abort = () => request.abort();
  let isTimeout = false;
  const timer = setTimeout(() => { isTimeout = true; abort(); }, timeout * 1000);
  if (signal?.aborted) abort();
  signal?.addEventListener('abort', abort);
  let reply;
  try {
    reply = await fetch(url, { method, body, signal: request.signal, cache: 'no-store' });
    if (reply.ok) return { headers: reply.headers, data: await reply.blob() };
  } catch (error) {
    if (isTimeout) throw new VDRError('connection', t('Der VDR antwortet nicht (Zeitüberschreitung).'), 'timeout');
    if (error.name === 'AbortError') throw error;
    throw unreachable();
  } finally {
    clearTimeout(timer);
    signal?.removeEventListener('abort', abort);
  }
  let problem;
  try {
    problem = await reply.json();
  } catch {
    // Not from the plugin, but from a web server in front of it.
  }
  if (problem?.error) throw failure({ message: '', ...problem });
  if (reply.status === 401) throw failure({ error: 'wrong_login' });
  throw [502, 503, 504].includes(reply.status) ? unreachable() : notThePlugin();
}

async function get(path, options) {
  const { data } = await load(path, options);
  try {
    return JSON.parse(plainText(await data.text()));
  } catch {
    throw notThePlugin();
  }
}

/** Replaces the message if the plugin is too old for just this function. */
async function since(version, message, request) {
  try {
    return await request();
  } catch (error) {
    if (error.code === 'not_found') throw new VDRError('command', message, 'too_old');
    throw error;
  }
}

// --- Data ---

const channel = (c) => ({ number: c.number, id: c.id, name: c.name ?? '', isRadio: c.radio ?? false, hasTeletext: c.teletext ?? false, group: c.group, logo: c.logo });

function event(e) {
  const start = date(e.start);
  return {
    id: e.id, title: e.title ?? '', shortText: e.shortText, description: e.description,
    start, end: date(e.start + e.duration), duration: e.duration,
  };
}

const entries = (reply) => reply.events.map((entry) => ({ channelID: entry.channel, event: event(entry.event) }));
const eventsByChannel = (reply) => new Map(reply.events.map((entry) => [entry.channel, event(entry.event)]));

function format({ width, height }) {
  if (!(width > 0 && height > 0)) return undefined;
  const name = width > 2560 || height > 1440 ? 'UHD' : height >= 720 ? 'HD' : 'SD';
  return { name, pixels: `${width} × ${height}` };
}

function recording(r) {
  // VDR puts a % in front of the name of cut recordings and an @ in front of instant ones.
  // Its names may be shortened, fullName is for display then (plugin 0.20).
  const name = r.fullName ?? r.name ?? '';
  const parts = name.split('~').map((part) => part.trim()).filter(Boolean);
  const clean = (part) => part.replace(/^[%@]+/, '');
  const minutes = r.duration === undefined ? undefined : Math.round(r.duration / 60);
  return {
    id: r.id, date: date(r.start), duration: r.duration, name: r.name ?? '',
    isNew: r.new ?? false, hasErrors: r.errors ?? false,
    isCut: parts.some((part) => part.startsWith('%')),
    fullName: name, title: clean(parts.at(-1) ?? name),
    folder: parts.length > 1 ? parts.slice(0, -1).map(clean).join(' / ') : undefined,
    length: minutes === undefined ? undefined : `${Math.floor(minutes / 60)}:${String(minutes % 60).padStart(2, '0')}`,
    format: format(r), dolby: r.dolbyPlus ? 'Dolby Digital Plus' : r.dolby ? 'Dolby Digital' : undefined,
  };
}

function timer(r) {
  const title = r.title ?? '';
  const parts = title.split('~').map((part) => part.trim()).filter(Boolean);
  return {
    id: r.id, channel: r.channel, title, start: date(r.start), stop: date(r.stop),
    isActive: r.active ?? false, isRecording: r.recording ?? false,
    name: parts.at(-1) ?? title, folder: parts.length > 1 ? parts.slice(0, -1).join(' / ') : undefined,
    // Repeating timers have no start. Since version 0.11 the plugin tells their days and next recording.
    isRepeating: r.start === undefined, days: r.days,
    begin: date(r.start ?? r.nextStart), end: date(r.stop ?? r.nextStop),
  };
}

const channelEntry = (c) => ({
  id: c.id, isGroup: c.group ?? false, name: c.name ?? '', number: c.number, provider: c.provider ?? '', source: c.source,
  isRadio: c.radio ?? false, isEncrypted: c.encrypted ?? false, hasTimer: c.timer ?? false, logo: c.logo,
});

const id = encodeURIComponent;
const forChannels = (request) => since('0.21', t('Zum Bearbeiten der Kanäle braucht der VDR das Plugin vdrpilot ab Version 0.21.'), request);
const withoutSelectorsIn = (values) => Object.fromEntries(Object.entries(values).map(([name, value]) => [name, withoutSelectors(String(value))]));

const idsOf = (list) => list.map((entry) => entry.id).join(',');

/** Bytes of the descriptions shown in "Jetzt" (plugin 0.10). */
const EXCERPT = 300;

function noneIfMissing(error) {
  if (error.kind === 'command' || error.code === 'not_found') return {};
  throw error;
}

/** Lets the plugin release the previous tuner when switching. Differs between tabs. */
export function clientID() {
  let id = sessionStorage.getItem('client');
  if (!id) {
    // crypto.randomUUID() isn't available without HTTPS.
    id = [...crypto.getRandomValues(new Uint8Array(16))].map((byte) => byte.toString(16).padStart(2, '0')).join('');
    sessionStorage.setItem('client', id);
  }
  return id;
}

export const vdr = {
  async info() {
    const info = await get('/api/info', { timeout: 12 });
    if (!info.vdr) throw notThePlugin();
    return { vdr: info.vdr, name: info.name, plugin: info.plugin, channel: info.channel && channel(info.channel) };
  },
  /** Tuners, current channel and the computer, about once a second at most (plugin 0.24). */
  system: () => since('0.24', t('Für den Status braucht der VDR das Plugin vdrpilot ab Version 0.24.'), () => get('/api/system', { timeout: 12 })),
  channels: async () => (await get('/api/channels')).channels.map(channel),
  /** All channels and separators as VDR's menu shows them, to change them (plugin 0.21). */
  channelList: () => forChannels(async () => {
    const reply = await get('/api/channellist');
    return { entries: reply.entries.map(channelEntry), sources: reply.sources };
  }),
  channelData: (entry) => forChannels(() => get(`/api/channellist/${id(entry.id)}`)),
  /** Changes an entry or, without one, adds it before another one or at the end. */
  saveChannelEntry: (entry, values, before) => forChannels(() => load(`/api/channellist${entry ? `/${id(entry.id)}` : ''}`, {
    method: 'POST', query: { ...withoutSelectorsIn(values), ...(before && { before: before.id }) },
  })),
  moveChannelEntries: (entries, before) => load('/api/channellist/move', { method: 'POST', query: { before: before?.id ?? '' }, body: idsOf(entries) }),
  deleteChannelEntries: (entries) => load('/api/channellist/delete', { method: 'POST', body: idsOf(entries) }),
  importChannels: (file, { isTest, isAdding }) => get('/api/channels.conf', { method: 'POST', body: file, query: { test: isTest ? 1 : 0, add: isAdding ? 1 : 0 } }),
  presentEvents: async () => eventsByChannel(await get('/api/epg/now', { query: { text: EXCERPT } })),
  eventsAt: (when) => since('0.4', t('Für die Auswahl einer Uhrzeit braucht der VDR das Plugin vdrpilot ab Version 0.4.'),
    async () => eventsByChannel(await get(`/api/epg/at/${seconds(when)}`, { query: { text: EXCERPT } }))),
  schedule: async (channelID) => (await get(`/api/epg/${id(channelID)}`)).events.map(event),
  /** Other programmes with the same title on all channels. */
  repeats: (channelID, eventID) => since('0.10', t('Für die Suche nach Wiederholungen braucht der VDR das Plugin vdrpilot ab Version 0.10.'),
    async () => entries(await get(`/api/epg/repeats/${id(channelID)}/${eventID}`))),
  /** Searches the programmes of all channels (plugin 0.17). */
  async search(text, inDescriptions, signal) {
    const reply = await get('/api/search', { query: { q: withoutSelectors(text), descriptions: inDescriptions ? 1 : 0 }, signal });
    return { entries: entries(reply), hasMore: reply.more ?? false };
  },
  /** A page, which may be `missing` until all are `complete`. The plugin waits for it some seconds. */
  async teletext(c, page, subpage, client, signal) {
    const reply = await get(`/api/teletext/${id(c.id)}/${page}`, { query: { client, ...(subpage && { subpage }) }, signal });
    // Every row has exactly 40 characters.
    for (const row of reply.rows ?? []) row.text = withoutSelectors(row.text);
    return reply;
  },
  timers: async () => (await get('/api/timers')).timers.map(timer),
  async recordings() {
    const reply = await get('/api/recordings');
    return { list: reply.recordings.map(recording), isScanning: reply.scanning ?? false, disk: reply.disk };
  },
  async recordingInfo(r) {
    const info = await get(`/api/recordings/${r.id}`);
    return { channelName: info.channelName, shortText: info.shortText, description: info.description, format: format(info), size: info.size };
  },
  /**
   * A picture of the recording, undefined if there is none. Without a position the plugin chooses
   * one and, since version 0.13, tells it in milliseconds.
   */
  async recordingPicture(r, width, position) {
    const { data, headers } = await load(`/recording/${r.id}/picture.jpg`, {
      query: { width, start: seconds(r.date), ...(position === undefined ? {} : { position }) },
    }).catch(noneIfMissing);
    const told = headers?.get('X-Position');
    return data && { data, position: told ? Number(told) : undefined };
  },
  /** Five seconds without sound (plugin 0.13), undefined if there are none. */
  recordingClip: async (r, width, position) =>
    (await load(`/recording/${r.id}/clip.mp4`, { query: { position, width, start: seconds(r.date) } }).catch(noneIfMissing)).data,
  picture: async (query) => (await load('/grab.jpg', { query })).data,

  pressKey: (key) => load(`/api/key/${id(key)}`, { method: 'POST' }),
  switchChannel: (c) => load(`/api/channel/${id(c.id)}`, { method: 'POST' }),
  createTimer: (channelID, start, stop, title) => load('/api/timers', {
    method: 'POST', query: { channel: channelID, start: seconds(start), stop: seconds(stop), title: withoutSelectors(title) },
  }),
  /** Changes only what is given: title, begin and end (together), days, isActive. */
  updateTimer: (r, { title, begin, end, days, isActive }) => since('0.11', t('Zum Ändern von Timern braucht der VDR das Plugin vdrpilot ab Version 0.11.'),
    () => load(`/api/timers/${r.id}`, {
      method: 'POST',
      query: {
        ...(r.start && { start: seconds(r.start) }),
        ...(title !== undefined && { title: withoutSelectors(title) }),
        ...(begin && end && { newStart: seconds(begin), newStop: seconds(end) }),
        ...(days !== undefined && { days }),
        ...(isActive !== undefined && { active: isActive ? 1 : 0 }),
      },
    })),
  // VDR assigns new numbers when it is restarted. With the start time the plugin makes
  // sure that an old list doesn't hit the wrong entry.
  deleteTimer: (r) => load(`/api/timers/${r.id}`, { method: 'DELETE', query: r.start && { start: seconds(r.start) } }),
  deleteRecording: (r) => load(`/api/recordings/${r.id}`, { method: 'DELETE', query: { start: seconds(r.date) } }),
  play: (r, fromBeginning) => load(`/api/recordings/${r.id}/play`, {
    method: 'POST', query: { start: seconds(r.date), from: fromBeginning ? 'begin' : 'resume' },
  }),

  /** Without commercials, runs in the background (plugin 0.26). */
  startExport: (r, { removesCommercials, exportQuality: quality, exportCodec: codec, exportEncoder: encoder, exportFormat: format }) => since('0.26', t('Für den Export braucht der VDR das Plugin vdrpilot ab Version 0.26.'),
    () => load(`/api/recordings/${r.id}/export`, { method: 'POST', query: { start: seconds(r.date), quality, codec, encoder, ...(format === 'dvd' && { format }), ...(!removesCommercials && { cut: 0 }) } })),
  exports: () => get('/api/exports'),
  removeExport: (number) => load(`/api/exports/${number}`, { method: 'DELETE' }),

  /** Starts a stream, waits until it can be played and returns its address. */
  async openStream(content, client, signal) {
    let path, query, reply;
    if (content.channel) {
      path = `/live/${id(content.channel.id)}/index.m3u8`;
      query = { client };
      reply = await load(path, { query, timeout: 100, signal }); // encrypted channels take up to a minute
    } else {
      path = `/recording/${content.recording.id}/index.m3u8`;
      query = { client, start: seconds(content.recording.date) };
      reply = await since('0.5', t('Zum Ansehen von Aufnahmen braucht der VDR das Plugin vdrpilot ab Version 0.5.'),
        () => load(path, { query, timeout: 100, signal }));
    }
    // A TV set playing by AirPlay loads the stream itself, without the browser's login.
    // The address with the stream's random id may be allowed without one (plugin 0.8).
    const stream = (await reply.data.text()).match(/\/s\/([0-9a-f]+)\//)?.[1];
    if (stream) {
      const open = `/s/${stream}/index.m3u8`;
      const test = await fetch(open, { credentials: 'omit', cache: 'no-store', signal }).catch((error) => {
        if (error.name === 'AbortError') throw error;
      });
      if (test?.ok) return open;
    }
    return `${path}?${queryText(query)}`;
  },
  /** Releases the tuner at once. Also works while the page is being closed. */
  closeStream: (client) => fetch(`/stop?${new URLSearchParams({ client })}`, { keepalive: true }).catch(() => {}),
};
