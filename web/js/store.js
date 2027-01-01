// The state of the app and all actions, like VDRController in the iOS app.

import { vdr, VDRError } from './api.js';
import { contains, t } from './i18n.js';

// --- Settings of this browser ---

const defaults = {
  accent: 'blue', autoRefresh: true, interval: 3, resolution: 'medium', quality: 70,
  marginBefore: 2, marginAfter: 10, fillsWidth: false, recordingOrder: 'date', showsClips: true, removesCommercials: true, exportQuality: 'medium', exportCodec: 'h264', exportEncoder: 'software', exportFormat: 'mkv', remotePage: 'navigation', volume: 100,
};

function stored() {
  try {
    return JSON.parse(localStorage.getItem('vdrpilot')) ?? {};
  } catch {
    return {};
  }
}

export const settings = { ...defaults, ...stored() };

export function set(name, value) {
  settings[name] = value;
  try {
    localStorage.setItem('vdrpilot', JSON.stringify(settings));
  } catch {
    // Private windows may not store anything, the setting then lasts until the page is closed.
  }
  emit('settings');
}

export const resolutions = { low: [640, 360], medium: [1024, 576], high: [1280, 720], full: [1920, 1080] };

// --- State ---

export const state = {
  /** connecting, connected or failed */
  connection: 'connecting',
  connectionError: undefined,
  serverInfo: undefined,
  pluginVersion: undefined,
  currentChannel: undefined,
  channels: [],
  presentEvents: new Map(),
  presentEventsDate: undefined,
  /** Time selected for "Jetzt", undefined shows the present programmes. */
  guideTime: undefined,
  guideTimeEvents: new Map(),
  /** Channels and separators to be changed, and why there are none. */
  channelEntries: [],
  channelSources: [],
  channelListError: undefined,
  timers: [],
  hasLoadedTimers: false,
  recordings: [],
  /** Exports as MKV (plugin 0.26) or DVD. */
  exports: [],
  /** The codecs that work with software and hardware, unknown before plugin 0.29. */
  exportEncoders: undefined,
  /** 'mkv' and 'dvd' (plugin 0.37), as far as the VDR has what they need. */
  exportFormats: undefined,
  /** Space for recordings in bytes: total and free (plugin 0.14). */
  disk: undefined,
  isLoadingChannels: false,
  isLoadingRecordings: false,
  /** Address of the last picture and when it was taken. */
  screenshot: undefined,
  screenshotDate: undefined,
  screenshotError: undefined,
};

const listeners = new Set();
let scheduled;

/** Calls `listener` after every change, at most once per frame. Returns a function to stop that. */
export function observe(listener) {
  listeners.add(listener);
  return () => listeners.delete(listener);
}

function emit() {
  // Not requestAnimationFrame(), which waits while the page is hidden.
  scheduled ??= setTimeout(() => {
    scheduled = undefined;
    for (const listener of [...listeners]) listener();
  }, 0);
}

/** Shows the screen again after a change that isn't part of this state. */
export const changed = () => emit();

function update(changes) {
  Object.assign(state, changes);
  emit();
}

let showAlert = () => {};
export const onAlert = (handler) => { showAlert = handler; };
export const alert = (message) => showAlert(message);
export const notify = (message) => showAlert(message, t('Fertig'));

/** Is the player open? The picture of the remote control is covered then. */
export const player = { isActive: () => false };

const vibrate = (pattern) => { if (navigator.userActivation?.hasBeenActive) navigator.vibrate?.(pattern); };

// --- Connection ---

const describeInfo = (info) => ({ serverInfo: [`VDR ${info.vdr}`, info.name].filter(Boolean).join(' · '), pluginVersion: info.plugin });

export async function connect() {
  update({ connection: 'connecting', connectionError: undefined });
  try {
    const info = await vdr.info();
    lastChannelRefresh = Date.now();
    update({ connection: 'connected', ...describeInfo(info), currentChannel: info.channel });
  } catch (error) {
    update({ connection: 'failed', connectionError: error.message });
  }
}

/** Reads the versions again, the plugin may have been updated in the meantime. */
export async function refreshServerInfo() {
  if (state.connection !== 'connected') return;
  await run(vdr.info).then((info) => update(describeInfo(info))).catch(() => {});
}

/** Runs a request and keeps the state of the connection up to date. */
async function run(request) {
  try {
    const result = await request();
    if (state.connection !== 'connected') {
      update({ connection: 'connected' });
      if (!state.serverInfo) vdr.info().then((info) => update(describeInfo(info))).catch(() => {});
    }
    return result;
  } catch (error) {
    if (error instanceof VDRError && error.kind !== 'command') update({ connection: 'failed', connectionError: error.message });
    throw error;
  }
}

/** Shows the error. */
function report(error, prefix) {
  if (!(error instanceof VDRError)) console.error(error);
  alert(prefix ? t(prefix, error.message) : error.message);
}

// --- Remote control ---

let keyQueue = Promise.resolve();
let followUp;

/** Sends a key. Keys are transmitted in the order they were pressed. */
export function press(key) {
  vibrate(8);
  keyQueue = keyQueue.then(async () => {
    try {
      await run(() => vdr.pressKey(key));
    } catch (error) {
      if (error.kind === 'command') report(error);
    }
    refreshSoon();
  });
}

/** Waits until VDR has drawn its menu, then updates picture and channel. */
function refreshSoon() {
  clearTimeout(followUp);
  followUp = setTimeout(async () => {
    await refreshScreenshot();
    await refreshCurrentChannel(true);
  }, 600);
}

let isGrabbing = false;

export async function refreshScreenshot() {
  if (isGrabbing || player.isActive()) return;
  isGrabbing = true;
  const [width, height] = resolutions[settings.resolution] ?? resolutions.medium;
  try {
    const picture = await run(() => vdr.picture({ width, height, quality: settings.quality }));
    const url = URL.createObjectURL(picture);
    const image = new Image();
    image.src = url;
    try {
      await image.decode();
    } catch {
      URL.revokeObjectURL(url);
      return update({ screenshotError: t('Das Bild des VDR konnte nicht gelesen werden.') });
    }
    const old = state.screenshot;
    update({ screenshot: url, screenshotDate: new Date(), screenshotError: undefined });
    if (old) setTimeout(() => URL.revokeObjectURL(old), 2000);
  } catch (error) {
    update({ screenshotError: error.message });
  } finally {
    isGrabbing = false;
  }
}

let lastChannelRefresh = 0;

/** At most every 15 seconds unless forced. */
export async function refreshCurrentChannel(force = false) {
  if (!force && Date.now() - lastChannelRefresh < 15000) return;
  lastChannelRefresh = Date.now();
  try {
    const { channel } = await run(vdr.info);
    if (channel) update({ currentChannel: channel });
  } catch {
    // Connection problems are already shown.
  }
}

// --- Programme guide ---

export async function loadProgramGuide(reloadChannels = false) {
  update({ isLoadingChannels: true });
  try {
    if (!state.channels.length || reloadChannels) update({ channels: await run(vdr.channels) });
    update({ presentEvents: await run(vdr.presentEvents), presentEventsDate: Date.now() });
    if (state.guideTime) await showGuide(state.guideTime);
  } catch (error) {
    // Without channels the view shows the connection problem itself.
    if (state.channels.length || state.connection !== 'failed') report(error);
  } finally {
    update({ isLoadingChannels: false });
  }
}

/** Loads the present programmes again once one has ended, at most every three minutes. */
export async function refreshPresentEventsIfNeeded() {
  const now = Date.now();
  if (!state.presentEventsDate || now - state.presentEventsDate < 180000) return;
  if ([...state.presentEvents.values()].some((event) => event.end <= now)) await loadProgramGuide();
}

/** The latest time asked for, older replies are ignored. */
let requestedGuideTime;

/** Shows the programmes at a time, or the present ones again without a time. */
export async function showGuide(time) {
  requestedGuideTime = time;
  if (!time) return update({ guideTime: undefined, guideTimeEvents: new Map() });
  try {
    const events = await run(() => vdr.eventsAt(time));
    if (requestedGuideTime === time) update({ guideTime: time, guideTimeEvents: events });
  } catch (error) {
    if (requestedGuideTime !== time) return;
    requestedGuideTime = state.guideTime;
    report(error);
  }
}

export function resetGuideTimeIfPassed() {
  if (state.guideTime && state.guideTime <= Date.now()) showGuide(undefined);
}

/** The present programme of the channel or the one at the selected time. */
export const guideEvent = (channel) => (state.guideTime ? state.guideTimeEvents : state.presentEvents).get(channel.id);
export const presentEvent = (channel) => state.presentEvents.get(channel.id);

/** The programme of a channel for the guide with all channels. Fails without a message on the screen. */
export const schedule = (channel, signal) => run(() => vdr.schedule(channel.id, signal));

export async function upcomingEvents(channel) {
  try {
    const events = await run(() => vdr.schedule(channel.id));
    return events.filter((event) => event.end > Date.now()).sort((a, b) => a.start - b.start);
  } catch (error) {
    report(error);
    return [];
  }
}

/** Adds the channels, programmes of unknown ones are left out. */
function withChannels(entries) {
  const channels = new Map(state.channels.map((channel) => [channel.id, channel]));
  return entries.map(({ channelID, event }) => ({ channel: channels.get(channelID), event })).filter((entry) => entry.channel);
}

/** Searches all programmes. Returns { entries, note, failure }, or undefined if it was cancelled. */
export async function searchGuide(text, inDescriptions, signal) {
  try {
    const { entries, hasMore } = await run(() => vdr.search(text, inDescriptions, signal));
    return { entries: withChannels(entries), note: hasMore ? t('Es gibt noch mehr Treffer. Gib mehr Wörter ein, um die Suche einzugrenzen.') : undefined };
  } catch (error) {
    if (error.name === 'AbortError') return undefined;
    if (error.code !== 'not_found') return { entries: [], failure: error.message };
    // An older plugin: search at least the programmes that are loaded.
    update({ connection: 'connected', connectionError: undefined });
    return {
      entries: state.channels.map((channel) => ({ channel, event: guideEvent(channel) })).filter(({ event }) => event && contains(event.title, text)),
      note: t('Für die Suche im ganzen Programm braucht der VDR das Plugin vdrpilot ab Version 0.17. Bis dahin findet sie nur die Sendungen aus „Jetzt“.'),
    };
  }
}

/** Returns { entries, failure }. */
export async function repeats(channelID, eventID) {
  try {
    return { entries: withChannels(await run(() => vdr.repeats(channelID, eventID))) };
  } catch (error) {
    return { entries: [], failure: error.message };
  }
}

export async function switchTo(channel) {
  try {
    await run(() => vdr.switchChannel(channel));
    update({ currentChannel: channel });
    refreshSoon();
  } catch (error) {
    report(error);
  }
}

/** The next (+1) or previous (-1) channel in the list, starting over at the end. */
export function neighbor(channel, offset) {
  const index = state.channels.findIndex((c) => c.id === channel.id);
  return index < 0 ? undefined : state.channels[(index + offset + state.channels.length) % state.channels.length];
}

// --- List of channels ---

export async function loadChannelList() {
  try {
    const { entries, sources } = await run(vdr.channelList);
    update({ channelEntries: entries, channelSources: sources, channelListError: undefined });
  } catch (error) {
    update({ channelListError: error.message });
    if (state.channelEntries.length) report(error);
  }
}

/** Shows an error, and the list as it is now either way. Returns the result. */
async function changeChannels(request) {
  let result;
  try {
    result = await run(request) ?? true;
    vibrate(20);
  } catch (error) {
    report(error);
  }
  await reloadChannels();
  return result;
}

async function reloadChannels() {
  await loadChannelList();
  try {
    update({ channels: await run(vdr.channels) }); // for the programme guide
    await refreshCurrentChannel(true);
  } catch {
    // Connection problems are already shown.
  }
}

export async function channelData(entry) {
  try {
    return await run(() => vdr.channelData(entry));
  } catch (error) {
    report(error);
  }
}

/** Returns the error message if it fails. */
export async function saveChannelEntry(entry, values, before) {
  try {
    await run(() => vdr.saveChannelEntry(entry, values, before));
    vibrate(20);
  } catch (error) {
    if (error.code === 'changed') await loadChannelList();
    return error.message;
  }
  await reloadChannels();
  return undefined;
}

export const moveChannelEntries = (entries, before) => changeChannels(() => vdr.moveChannelEntries(entries, before));
export const deleteChannelEntries = (entries) => changeChannels(() => vdr.deleteChannelEntries(entries));

/** Returns the numbers of channels, added, removed and kept ones, or undefined if it fails. */
export async function importChannels(file, options) {
  if (!options.isTest) return changeChannels(() => vdr.importChannels(file, options));
  try {
    return await run(() => vdr.importChannels(file, options));
  } catch (error) {
    report(error);
  }
}

// --- Timers ---

export async function loadTimers() {
  try {
    update({ timers: await run(vdr.timers), hasLoadedTimers: true });
  } catch {
    // The programme guide remains usable without them.
  }
}

/**
 * The timer that records this programme, allowing for a minute at both ends. Short programmes that are
 * only within the margins before or after the intended one don't count.
 */
export function timerFor(event, channel) {
  const start = event.start.getTime(), end = event.end.getTime();
  // Other devices may have other settings, mostly the defaults.
  const before = Math.max(settings.marginBefore, defaults.marginBefore) * 60000, after = Math.max(settings.marginAfter, defaults.marginAfter) * 60000;
  return state.timers.find((timer) => timer.channel === channel.id && timer.start && timer.stop
    && timer.start <= start + 60000 && timer.stop >= end - 60000
    // A timer without margins consists almost only of the programme itself.
    && ((end - start) * 5 > (timer.stop - timer.start) * 4 || (end > +timer.start + before + 60000 && start < timer.stop - after - 60000)));
}

export async function createTimer(event, channel) {
  const start = new Date(event.start.getTime() - settings.marginBefore * 60000);
  const stop = new Date(event.end.getTime() + settings.marginAfter * 60000);
  try {
    await run(() => vdr.createTimer(channel.id, start, stop, event.title));
    vibrate(20);
  } catch (error) {
    report(error, 'Timer konnte nicht angelegt werden.\n%@');
  }
  await loadTimers();
}

/** Returns the error message if it fails. */
export async function updateTimer(timer, changes) {
  let message;
  try {
    await run(() => vdr.updateTimer(timer, changes));
    vibrate(20);
  } catch (error) {
    message = error.message;
  }
  await loadTimers();
  return message;
}

export async function setTimerActive(timer, isActive) {
  const message = await updateTimer(timer, { isActive });
  if (message) alert(t('Timer konnte nicht geändert werden.\n%@', message));
}

export async function deleteTimer(timer) {
  try {
    await run(() => vdr.deleteTimer(timer));
    vibrate(20);
  } catch (error) {
    report(error, 'Timer konnte nicht gelöscht werden.\n%@');
  }
  await loadTimers();
}

// --- Recordings ---

/** Returns true if the plugin is still reading picture sizes. */
export async function loadRecordings() {
  update({ isLoadingRecordings: true });
  try {
    const { list, isScanning, disk } = await run(vdr.recordings);
    update({ recordings: list, disk });
    return isScanning;
  } catch (error) {
    report(error);
    return false;
  } finally {
    update({ isLoadingRecordings: false });
  }
}

export async function play(recording, fromBeginning) {
  try {
    await run(() => vdr.play(recording, fromBeginning));
    vibrate(20);
    refreshSoon();
  } catch (error) {
    report(error);
  }
}

/** The exports the plugin knows, nothing if it is too old for them. */
export async function loadExports() {
  try {
    const { exports, encoders, formats } = await run(vdr.exports);
    update({ exports, exportEncoders: encoders, exportFormats: formats ?? ['mkv'] });
  } catch (error) {
    if (error.code === 'not_found') update({ exports: [] });
  }
}

/** What the VDR is able to do, and the user's choice, or the closest one that works there. */
export function exportChoices() {
  const available = state.exportEncoders ?? { software: ['h264', 'h265'], hardware: [] };
  const encoders = ['software', 'hardware'].filter((name) => available[name]?.length);
  const encoder = encoders.includes(settings.exportEncoder) ? settings.exportEncoder : encoders[0] ?? 'software';
  const codecs = available[encoder] ?? [];
  const formats = state.exportFormats ?? ['mkv', 'dvd'];
  const format = formats.includes(settings.exportFormat) ? settings.exportFormat : formats[0] ?? 'mkv';
  return { formats, format, encoders, encoder, codecs, codec: codecs.includes(settings.exportCodec) ? settings.exportCodec : codecs[0] ?? 'h264' };
}

/** Returns true if the export has been started. */
export async function startExport(recording) {
  try {
    if (!state.exportEncoders) await loadExports();
    const { format, encoder, codec } = exportChoices();
    await run(() => vdr.startExport(recording, { ...settings, exportFormat: format, exportEncoder: encoder, exportCodec: codec }));
    vibrate(20);
    return true;
  } catch (error) {
    report(error);
    return false;
  } finally {
    await loadExports();
  }
}

/** Cancels an export, or removes a finished one from the list. */
export async function removeExport(item) {
  try {
    await run(() => vdr.removeExport(item.id));
  } catch (error) {
    if (error.code !== 'unknown_export') report(error);
  }
  await loadExports();
}

export async function recordingInfo(recording) {
  try {
    return await run(() => vdr.recordingInfo(recording));
  } catch (error) {
    report(error);
  }
}

export async function deleteRecording(recording) {
  try {
    await run(() => vdr.deleteRecording(recording));
    vibrate(20);
    update({ recordings: state.recordings.filter((r) => r.id !== recording.id) });
    await loadRecordings();
    return true;
  } catch (error) {
    report(error, 'Aufnahme konnte nicht gelöscht werden.\n%@');
    return false;
  }
}
