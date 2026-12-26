// Full-window player for live TV and recordings.
//
// Safari plays HLS itself, which is what AirPlay needs. All other browsers use hls.js.
// There is one player for the whole app: with picture in picture it goes on while its
// view is closed.

import { t } from '../i18n.js';
import { vdr } from '../api.js';
import * as store from '../store.js';
import { settings } from '../store.js';
import { button, h, icon, iconButton, placeholder, render, showMenu, spinner } from '../ui.js';

const ASPECT = 16 / 9; // the plugin always delivers this format
/** After a longer pause live TV starts again, the plugin ends unused streams after 20 s. */
const MAX_PAUSE = 15000;
const isSafari = 'WebKitPlaybackTargetAvailabilityEvent' in window;
/** Phones and tablets stop the page in the background, so the tuner is released there. */
const isMobile = matchMedia('(pointer: coarse)').matches;

/** Lets the plugin release the previous tuner when switching. Differs between tabs. */
function clientID() {
  let id = sessionStorage.getItem('client');
  if (!id) {
    // crypto.randomUUID() isn't available without HTTPS.
    id = [...crypto.getRandomValues(new Uint8Array(16))].map((byte) => byte.toString(16).padStart(2, '0')).join('');
    sessionStorage.setItem('client', id);
  }
  return id;
}

let view; // elements, created when first needed
let video;
let hls;
let content;
let isOpen = false;
let isInPicture = false;
let isExternal = false;
let hasAirPlay = false;
let request; // AbortController of the stream being opened
let closing; // the last stream being closed

/** opening, playing, paused or failed */
let status = 'opening';
let problem;
let hasStarted = false;
let playingSince, pausedAt;
let position = 0, duration = 0;
let draggedPosition;
let stoppedInBackground = false;
let areControlsVisible = true;
let hideTimer;
let wakeLock;
let opener;

export const isActive = () => isOpen || isInPicture;

/** Plays { channel } or { recording }. */
export function watch(next) {
  create();
  const sameInPicture = isInPicture && isSame(content, next);
  if (!isOpen) {
    opener = document.activeElement;
    open();
  }
  if (sameInPicture) return leavePicture();
  // While handling the click, so that Safari allows sound later.
  if (!hls) video.load();
  video.muted = false;
  start(next);
  if (isInPicture) leavePicture();
}

const isSame = (a, b) => (a?.channel && a.channel.id === b.channel?.id) || (a?.recording && a.recording.id === b.recording?.id);

// --- Playing ---

let library;
/** Loads hls.js when it is needed for the first time. */
function loadLibrary() {
  library ??= new Promise((resolve, reject) => {
    document.head.append(h('script', { src: 'vendor/hls.min.js', onload: () => resolve(window.Hls), onerror: () => { library = undefined; reject(new Error('hls.js')); } }));
  });
  return library;
}

async function start(next, from = 0) {
  unload();
  content = next;
  status = 'opening';
  problem = undefined;
  position = from;
  duration = next.recording?.duration ?? 0;
  const mine = request = new AbortController();
  update();
  try {
    await closing; // it would end the new stream otherwise
    if (mine.signal.aborted) return;
    const address = await vdr.openStream(next, clientID(), mine.signal);
    if (mine.signal.aborted) return;
    if (isSafari) {
      video.src = address;
      if (from > 0) video.addEventListener('loadedmetadata', () => { video.currentTime = from; }, { once: true, signal: mine.signal });
    } else {
      const Hls = await loadLibrary();
      if (mine.signal.aborted) return;
      if (Hls.isSupported()) attach(Hls, address, from);
      else if (video.canPlayType('application/vnd.apple.mpegurl')) video.src = address;
      else throw new Error(t('Dieser Browser kann den Stream nicht abspielen.'));
    }
    await play();
  } catch (error) {
    if (!mine.signal.aborted && error.name !== 'AbortError') fail(error.message);
  }
}

function attach(Hls, address, from) {
  hls = new Hls({
    startPosition: from > 0 ? from : -1,
    abrEwmaDefaultEstimate: 5000000, // begins with a good picture instead of the smallest one
    liveDurationInfinity: true,
    // The plugin transcodes recordings only about 20 s ahead of the player.
    maxBufferLength: 15, maxMaxBufferLength: 20, backBufferLength: 30,
    fragLoadPolicy: { default: {
      maxTimeToFirstByteMs: 25000, maxLoadTimeMs: 60000,
      timeoutRetry: { maxNumRetry: 2, retryDelayMs: 0, maxRetryDelayMs: 0 },
      errorRetry: { maxNumRetry: 3, retryDelayMs: 500, maxRetryDelayMs: 4000 },
    } },
  });
  let hasRecovered = false;
  hls.on(Hls.Events.AUDIO_TRACKS_UPDATED, update);
  hls.on(Hls.Events.AUDIO_TRACK_SWITCHED, update);
  hls.on(Hls.Events.ERROR, (_, data) => {
    if (!data.fatal) return;
    if (data.type === Hls.ErrorTypes.MEDIA_ERROR && !hasRecovered) {
      hasRecovered = true;
      hls.recoverMediaError();
    } else ended(data.details);
  });
  hls.loadSource(address);
  hls.attachMedia(video);
}

async function play() {
  try {
    await video.play();
  } catch (error) {
    // The browser wants a click first, so show the button for it.
    if (error.name === 'NotAllowedError') {
      status = 'paused';
      showControls();
    } else if (error.name !== 'AbortError') throw error;
  }
}

/**
 * The stream has ended, for instance because a recording needs the tuner. If it had been
 * playing for a while, start again: this works, or the plugin gives the reason.
 */
function ended(reason) {
  if (playingSince && Date.now() - playingSince > 10000) restart();
  else fail(reason);
}

function fail(message) {
  unload();
  status = 'failed';
  problem = message;
  if (isInPicture) leavePicture();
  showControls();
}

/** Connects again, a recording continues at the same position. */
const restart = () => start(content, content.recording ? position : 0);

function unload() {
  request?.abort();
  request = undefined;
  hls?.destroy();
  hls = undefined;
  if (video.hasAttribute('src')) {
    video.removeAttribute('src');
    video.load();
  }
  hasStarted = false;
  playingSince = pausedAt = draggedPosition = undefined;
}

function stop() {
  unload();
  closing = vdr.closeStream(clientID());
}

function togglePause() {
  if (status === 'playing') {
    pausedAt = Date.now();
    video.pause();
  } else if (status === 'failed') restart();
  else if (status === 'paused') {
    if (content.channel && pausedAt && Date.now() - pausedAt > MAX_PAUSE) restart();
    else {
      if (content.recording && duration > 0 && position >= duration - 1) seek(0);
      play().catch((error) => fail(error.message));
    }
  }
  showControls();
}

function seek(seconds) {
  position = Math.min(Math.max(0, seconds), Math.max(0, duration - 1));
  video.currentTime = position;
  showControls();
}

/** The sound tracks of hls.js or Safari in the same form. */
function audioTracks() {
  if (hls) return hls.audioTracks.map((track, index) => ({ name: track.name, selected: index === hls.audioTrack, select: () => { hls.audioTrack = index; } }));
  const tracks = [...video.audioTracks ?? []];
  return tracks.map((track) => ({
    name: track.label || track.language, selected: track.enabled,
    select: () => { for (const other of tracks) other.enabled = other === track; },
  }));
}

function step(offset) {
  const next = content.channel && store.neighbor(content.channel, offset);
  if (next) start({ channel: next });
  showControls();
}

// --- Elements and events ---

function create() {
  if (view) return;
  video = h('video', { playsinline: true, 'x-webkit-airplay': 'allow' });
  view = {
    status: h('div', { class: 'player-status' }),
    title: h('div', { class: 'player-title' }),
    top: h('div', { class: 'player-keys' }),
    keys: h('div', { class: 'player-keys' }),
    clock: h('span'), end: h('span'),
    slider: h('input', { type: 'range', min: 0, max: 1, step: 1, 'aria-label': t('Position') }),
    volume: h('input', { type: 'range', min: 0, max: 100, step: 1, value: settings.volume, 'aria-label': t('Lautstärke') }),
    mute: h('button', { type: 'button', class: 'plain' }),
  };
  view.timeline = h('div', { class: 'timeline' }, view.clock, view.slider, view.end);
  view.volumeBox = h('div', { class: 'volume' }, view.mute, view.volume);
  view.controls = h('div', { class: 'player-controls' },
    h('div', { class: 'player-top' }, view.title, view.top),
    h('div', { class: 'player-bottom' }, view.timeline, h('div', { class: 'player-row' }, view.keys, view.volumeBox)));
  view.element = h('div', { class: 'player', role: 'dialog', 'aria-modal': 'true', 'aria-label': t('Live-TV'), tabindex: -1 }, video, view.status, view.controls);
  document.body.append(view.element);

  video.volume = settings.volume / 100;
  // iPhones and iPads only allow the volume to be changed with their buttons.
  if (Math.abs(video.volume - settings.volume / 100) > 0.01 || /iP(hone|ad|od)/.test(navigator.userAgent) || (isSafari && navigator.maxTouchPoints > 1)) {
    view.volume.hidden = true;
  }

  const on = (name, action) => video.addEventListener(name, action);
  on('playing', () => {
    status = 'playing';
    hasStarted = true;
    playingSince ??= Date.now();
    pausedAt = undefined;
    // Starting often takes longer than the controls are shown.
    if (isOpen) scheduleHide();
    update();
  });
  on('waiting', () => { if (status === 'playing') { status = 'opening'; update(); } });
  on('pause', () => {
    if (!request || status === 'failed') return; // being unloaded
    if (hasStarted) {
      status = 'paused';
      pausedAt ??= Date.now();
      update();
    }
  });
  on('timeupdate', () => {
    if (!content?.recording) return;
    if (!video.seeking && hasStarted) position = video.currentTime;
    updateTimeline();
  });
  on('durationchange', () => { if (content?.recording && Number.isFinite(video.duration)) duration = video.duration; });
  on('volumechange', update);
  on('error', () => { if (video.hasAttribute('src') && request) ended(video.error?.message); });
  video.audioTracks?.addEventListener?.('addtrack', update);
  video.audioTracks?.addEventListener?.('change', update);

  // Picture in picture
  on('enterpictureinpicture', pictureStarted);
  on('leavepictureinpicture', pictureEnded);
  if (!('requestPictureInPicture' in HTMLVideoElement.prototype)) {
    on('webkitpresentationmodechanged', () => (video.webkitPresentationMode === 'picture-in-picture' ? pictureStarted() : isInPicture && pictureEnded()));
  }

  // AirPlay
  on('webkitplaybacktargetavailabilitychanged', (event) => { hasAirPlay = event.availability === 'available'; update(); });
  on('webkitcurrentplaybacktargetiswirelesschanged', () => {
    isExternal = video.webkitCurrentPlaybackTargetIsWireless;
    if (!isExternal && document.hidden && isMobile) stopInBackground();
    showControls();
  });

  view.slider.addEventListener('input', () => {
    draggedPosition = Number(view.slider.value);
    updateTimeline();
    showControls();
  });
  view.slider.addEventListener('change', () => { // jump only when released
    draggedPosition = undefined;
    seek(Number(view.slider.value));
  });
  view.volume.addEventListener('input', () => {
    video.volume = view.volume.value / 100;
    showControls();
  });
  view.volume.addEventListener('change', () => store.set('volume', Number(view.volume.value)));
  view.mute.addEventListener('click', () => { video.muted = !video.muted; showControls(); });

  addGestures();
  view.element.addEventListener('keydown', keyPressed);
  document.addEventListener('visibilitychange', () => {
    if (!isMobile || !isOpen) return;
    if (document.hidden) {
      if (!isExternal && !isInPicture) stopInBackground();
    } else if (stoppedInBackground) {
      stoppedInBackground = false;
      keepAwake();
      restart();
    }
  });
  addEventListener('pagehide', () => { if (isActive()) stop(); });
  addEventListener('pageshow', (event) => { if (event.persisted && isOpen) restart(); });
  addEventListener('resize', update);
  addEventListener('popstate', () => { if (isOpen && !history.state?.player) close(false); });
  document.addEventListener('fullscreenchange', update);
  store.observe(() => { if (isOpen) update(); });
}

function stopInBackground() {
  if (stoppedInBackground || !isOpen) return;
  stoppedInBackground = true;
  stop();
}

/** Tap shows or hides the controls, swiping down closes, two fingers change the size. */
function addGestures() {
  const pointers = new Map();
  let origin, distance, wasPinched;
  const gap = () => { const [a, b] = [...pointers.values()]; return Math.hypot(a.x - b.x, a.y - b.y); };
  const isControl = (event) => event.target.closest('button, input, .volume, .timeline');
  view.element.addEventListener('pointerdown', (event) => {
    if (isControl(event)) return;
    pointers.set(event.pointerId, { x: event.clientX, y: event.clientY });
    if (pointers.size === 1) { origin = { x: event.clientX, y: event.clientY }; wasPinched = false; }
    if (pointers.size === 2) distance = gap();
  });
  view.element.addEventListener('pointermove', (event) => {
    if (pointers.has(event.pointerId)) pointers.set(event.pointerId, { x: event.clientX, y: event.clientY });
    else if (event.pointerType === 'mouse' && isOpen && (event.movementX || event.movementY)) showControls();
  });
  const release = (event) => {
    if (!pointers.has(event.pointerId)) return;
    if (pointers.size === 2) {
      const factor = gap() / distance;
      wasPinched = true;
      if (canFill() && Math.abs(factor - 1) > 0.1) store.set('fillsWidth', factor > 1);
    }
    pointers.delete(event.pointerId);
    if (pointers.size || wasPinched || event.type === 'pointercancel') return;
    const x = event.clientX - origin.x, y = event.clientY - origin.y;
    if (event.pointerType !== 'mouse' && y > 120 && Math.abs(x) < y) close();
    else if (Math.hypot(x, y) < 10) {
      if (areControlsVisible) hideControls();
      else showControls();
    }
  };
  view.element.addEventListener('pointerup', release);
  view.element.addEventListener('pointercancel', release);
}

function keyPressed(event) {
  if (event.ctrlKey || event.metaKey || event.altKey) return;
  const isSlider = event.target.matches('input');
  const actions = {
    Escape: () => close(),
    ' ': () => { if (!event.target.matches('button')) togglePause(); else return false; },
    ArrowLeft: () => (isSlider || !content.recording ? false : seek(position - 10)),
    ArrowRight: () => (isSlider || !content.recording ? false : seek(position + 30)),
    ArrowUp: () => (isSlider || !content.channel ? false : step(1)),
    ArrowDown: () => (isSlider || !content.channel ? false : step(-1)),
  };
  if (event.key === 'Tab') return showControls();
  if (actions[event.key] && actions[event.key]() !== false) event.preventDefault();
}

// --- View ---

function open() {
  isOpen = true;
  stoppedInBackground = false;
  view.element.classList.add('open');
  document.body.classList.add('player-open');
  document.dispatchEvent(new Event('playerchange'));
  for (const element of document.querySelectorAll('body > nav, body > main')) element.inert = true;
  // The browser's back button closes the player.
  if (!history.state?.player) history.pushState({ player: true }, '');
  view.element.focus({ preventScroll: true });
  if (isMobile && view.element.requestFullscreen) {
    // Phones show the picture across the whole screen, like the iOS app.
    view.element.requestFullscreen().then(() => screen.orientation?.lock?.('landscape')).catch(() => {});
  }
  keepAwake();
  showControls();
}

/** Closes the view. Picture in picture goes on without it. */
function hide(goBack) {
  if (!isOpen) return;
  isOpen = false;
  clearTimeout(hideTimer);
  view.element.classList.remove('open');
  document.body.classList.remove('player-open');
  document.dispatchEvent(new Event('playerchange'));
  for (const element of document.querySelectorAll('body > nav, body > main')) element.inert = false;
  if (document.fullscreenElement === view.element) document.exitFullscreen().catch(() => {});
  if (goBack && history.state?.player) history.back();
  wakeLock?.release().catch(() => {});
  wakeLock = undefined;
  if (opener?.isConnected) opener.focus({ preventScroll: true });
}

function close(goBack = true) {
  hide(goBack);
  if (!isInPicture) stop();
}

async function keepAwake() {
  try {
    wakeLock = await navigator.wakeLock?.request('screen');
  } catch {
    // Only available with HTTPS.
  }
}

function showControls() {
  areControlsVisible = true;
  update();
  scheduleHide();
}

function hideControls() {
  areControlsVisible = false;
  update();
}

/** Hides the controls after 4 s, but not while paused, after an error or during AirPlay. */
function scheduleHide() {
  clearTimeout(hideTimer);
  hideTimer = setTimeout(() => {
    if (status !== 'playing' || isExternal || document.querySelector('dialog[open]')) return;
    if (view.controls.contains(document.activeElement)) view.element.focus({ preventScroll: true });
    hideControls();
  }, 4000);
}

const canFill = () => innerWidth > innerHeight * ASPECT * 1.01;

const clock = (seconds) => {
  const s = Math.max(0, Math.floor(seconds));
  const two = (value) => String(value).padStart(2, '0');
  return s >= 3600 ? `${Math.floor(s / 3600)}:${two(Math.floor(s / 60) % 60)}:${two(s % 60)}` : `${Math.floor(s / 60)}:${two(s % 60)}`;
};

function updateTimeline() {
  const now = Math.min(draggedPosition ?? position, duration);
  view.clock.textContent = clock(now);
  view.end.textContent = clock(duration);
  view.slider.max = Math.max(duration, 1);
  if (draggedPosition === undefined) view.slider.value = now;
  view.slider.setAttribute('aria-valuetext', clock(now));
}

function chooseAudioTrack(event) {
  showMenu([{ heading: t('Tonspur') }, ...audioTracks().map((track) => ({
    title: track.name, checked: track.selected, action: () => { track.select(); showControls(); },
  }))], { anchor: event.currentTarget });
}

function update() {
  if (!view || !content) return;
  const { channel, recording } = content;
  view.element.classList.toggle('idle', !areControlsVisible);
  view.controls.inert = !areControlsVisible;
  video.classList.toggle('fill', settings.fillsWidth && canFill());

  const subtitle = channel ? store.presentEvent(channel)?.title : recording.folder;
  render(view.title, h('strong', null, channel ? `${channel.number}  ${channel.name}` : recording.title), subtitle && h('span', null, subtitle));

  const isFullscreen = document.fullscreenElement === view.element;
  const key = (title, symbol, action, className = '') => iconButton(title, symbol, action, className, { 'data-key': symbol });
  render(view.top,
    canFill() && key(settings.fillsWidth ? t('Ganzes Bild zeigen') : t('Volle Breite'), settings.fillsWidth ? 'shrink' : 'expand',
      () => { store.set('fillsWidth', !settings.fillsWidth); showControls(); }),
    view.element.requestFullscreen && key(isFullscreen ? t('Vollbild beenden') : t('Vollbild'), isFullscreen ? 'fullscreen-exit' : 'fullscreen',
      () => { (isFullscreen ? document.exitFullscreen() : view.element.requestFullscreen()).catch(() => {}); showControls(); }),
    canStartPicture() && key(t('Bild-in-Bild'), 'pip', enterPicture),
    hasAirPlay && key('AirPlay', 'airplay', () => { video.webkitShowPlaybackTargetPicker(); showControls(); }, isExternal ? 'active' : ''),
    audioTracks().length > 1 && key(t('Tonspur'), 'waveform', chooseAudioTrack),
    key(t('Schließen'), 'close', () => close()));

  const isPaused = status === 'paused';
  render(view.keys,
    recording ? key(t('10 Sekunden zurück'), 'back10', () => seek(position - 10)) : key(t('Kanal runter'), 'down', () => step(-1)),
    iconButton(isPaused ? t('Wiedergabe') : t('Pause'), isPaused ? 'play' : 'pause', togglePause, 'prominent big', { 'data-key': 'pause' }),
    recording ? key(t('30 Sekunden vor'), 'ahead30', () => seek(position + 30)) : key(t('Kanal hoch'), 'up', () => step(1)));

  view.timeline.hidden = !recording;
  if (recording) updateTimeline();
  view.mute.replaceChildren(icon(video.muted ? 'mute' : 'volume'));
  view.mute.setAttribute('aria-label', video.muted ? t('Ton einschalten') : t('Stumm'));

  let message;
  if (status === 'failed') {
    message = placeholder('tv-off', t('Stream nicht verfügbar'), problem, button(t('Erneut versuchen'), { className: 'prominent', onclick: restart, 'data-key': 'retry' }));
  } else if (status === 'opening') {
    message = spinner(channel ? t('Verbinde mit %@ …', channel.name) : hasStarted ? undefined : t('Öffne Aufnahme …'));
  } else if (isExternal) message = placeholder('airplay', 'AirPlay');
  render(view.status, message);
}

// --- Picture in picture ---

const canStartPicture = () => hasStarted && !isInPicture && !video.disablePictureInPicture
  && (document.pictureInPictureEnabled || video.webkitSupportsPresentationMode?.('picture-in-picture'));

function enterPicture() {
  if (video.requestPictureInPicture) video.requestPictureInPicture().catch(() => update());
  else video.webkitSetPresentationMode('picture-in-picture');
}

function leavePicture() {
  if (document.pictureInPictureElement === video) document.exitPictureInPicture().catch(() => {});
  else if (video.webkitPresentationMode === 'picture-in-picture') video.webkitSetPresentationMode('inline');
}

function pictureStarted() {
  isInPicture = true;
  hide(true);
}

function pictureEnded() {
  isInPicture = false;
  update();
  if (isOpen) return; // brought back by the app itself
  // Browsers don't say whether the small window was closed or brought back to the page.
  // They pause the video in the first case only.
  setTimeout(() => {
    if (isOpen || isInPicture) return;
    if (video.paused || status === 'failed') stop();
    else open();
  }, 150);
}
