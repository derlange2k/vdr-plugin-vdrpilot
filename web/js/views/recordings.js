// Tab "Aufnahmen": all recordings and the details of one.

import * as i18n from '../i18n.js';
import { t } from '../i18n.js';
import * as previews from '../previews.js';
import * as store from '../store.js';
import { settings, state } from '../store.js';
import { button, chip, confirmDialog, contextMenu, h, header, icon, iconButton, placeholder, progressBar, render, showMenu, spinner } from '../ui.js';
import { connectionPlaceholder, description, detailHead, noResults } from './now.js';
import { watch } from './player.js';

/** If two are equal, the more recent one comes first. */
const orders = {
  date: { title: 'Datum', symbol: 'calendar', compare: () => 0 },
  name: { title: 'Name', symbol: 'letters', compare: (a, b) => i18n.compareNames(a.title, b.title) },
  unwatched: { title: 'Neu', symbol: 'sparkles', compare: (a, b) => b.isNew - a.isNew },
  length: { title: 'Länge', symbol: 'clock', compare: (a, b) => (b.duration ?? 0) - (a.duration ?? 0) },
};

// --- Previews ---

const reducedMotion = matchMedia('(prefers-reduced-motion: reduce)');
const showsClips = () => settings.showsClips && !reducedMotion.matches && !navigator.connection?.saveData;
const isCovered = () => document.hidden || document.body.classList.contains('player-open');

/**
 * A short clip on top of the picture it begins with, again and again. Stays invisible until
 * it really plays, which some devices refuse to save power.
 */
function clipView(data, container) {
  const url = URL.createObjectURL(data);
  const video = h('video', { src: url, muted: true, loop: true, playsinline: true, disablepictureinpicture: true, disableremoteplayback: true, 'aria-hidden': 'true', tabindex: '-1' });
  video.muted = true;
  const play = () => { if (video.isConnected && !isCovered()) video.play().catch(() => {}); };
  const change = () => (isCovered() ? video.pause() : play());
  video.addEventListener('playing', () => video.classList.add('playing'), { once: true });
  document.addEventListener('visibilitychange', change);
  document.addEventListener('playerchange', change);
  container.append(video);
  play();
  return {
    video, play,
    stop() {
      document.removeEventListener('visibilitychange', change);
      document.removeEventListener('playerchange', change);
      video.pause();
      video.remove();
      URL.revokeObjectURL(url);
    },
  };
}

/** Average colours of the four quarters of a picture, for the background. */
function quarters(image) {
  const context = h('canvas', { width: 32, height: 18 }).getContext('2d', { willReadFrequently: true });
  context.drawImage(image, 0, 0, 32, 18);
  const { data } = context.getImageData(0, 0, 32, 18);
  return [0, 1, 2, 3].map((quarter) => {
    const sum = [0, 0, 0];
    for (let y = 0; y < 9; y++) {
      for (let x = 0; x < 16; x++) {
        const i = ((y + (quarter >> 1) * 9) * 32 + x + (quarter & 1) * 16) * 4;
        for (let c = 0; c < 3; c++) sum[c] += data[i + c];
      }
    }
    return sum.map((value) => Math.round(value / 144));
  });
}

/** Loads the previews of the visible tiles and lets their clips play. */
function previewLoader(coloursChanged) {
  const previewOf = new Map();
  const observer = new IntersectionObserver((changes) => {
    for (const { target, isIntersecting } of changes) previewOf.get(target)?.setVisible(isIntersecting);
  }, { threshold: 0.05 });

  function add(tile, container, recording) {
    let isVisible = false, abort, view, image, colours;
    async function show() {
      const { signal } = abort = new AbortController();
      if (!image) {
        const url = await previews.picture(recording, signal);
        if (!url || signal.aborted) return;
        image ??= h('img', { src: url, alt: '' });
        try {
          await image.decode();
        } catch {
          image = undefined;
          return;
        }
        container.replaceChildren(image);
        colours = quarters(image);
      }
      coloursChanged();
      if (!showsClips() || signal.aborted) return;
      // Only load clips where the scrolling stops.
      await new Promise((resolve) => { setTimeout(resolve, 700); });
      if (signal.aborted) return;
      const data = await previews.clip(recording, signal);
      if (!data || signal.aborted || view) return;
      view = clipView(data, container);
      // The clip is always 16:9, with bars if the picture isn't. Hide them like those of the picture.
      const ratio = image.naturalWidth / image.naturalHeight / (16 / 9);
      view.video.style.transform = `scale(${Math.max(ratio, 1 / ratio)})`;
    }
    function hide() {
      abort?.abort();
      view?.stop();
      view = undefined;
    }
    previewOf.set(tile, {
      setVisible(visible) {
        if (visible === isVisible) return;
        isVisible = visible;
        if (visible) show();
        else {
          hide();
          coloursChanged();
        }
      },
      /** Browsers stop videos that are moved within the page. */
      resume: () => view?.play(),
      remove() {
        observer.unobserve(tile);
        hide();
      },
      get colours() { return isVisible ? colours : undefined; },
    });
    observer.observe(tile);
  }

  return {
    add,
    remove(tile) {
      previewOf.get(tile)?.remove();
      previewOf.delete(tile);
    },
    resume: () => previewOf.forEach((preview) => preview.resume()),
    colours: (tiles) => tiles.map((tile) => previewOf.get(tile)?.colours).filter(Boolean),
    stop() {
      previewOf.forEach((preview) => preview.remove());
      observer.disconnect();
    },
  };
}

/** Background made of the colours of the visible pictures: six of them, four pixels each. */
function colourBackdrop() {
  const canvas = h('canvas', { class: 'colours', width: 4, height: 6, 'aria-hidden': 'true' });
  return {
    canvas,
    show(pictures) {
      if (!pictures.length) return; // keep the last one while scrolling
      const context = canvas.getContext('2d');
      for (let index = 0; index < 6; index++) {
        const picture = pictures[pictures.length > 6 ? Math.floor(index * pictures.length / 6) : index % pictures.length];
        picture.forEach((colour, quarter) => {
          context.fillStyle = `rgb(${colour})`;
          context.fillRect((index % 2) * 2 + (quarter & 1), Math.floor(index / 2) * 2 + (quarter >> 1), 1, 1);
        });
      }
      canvas.classList.add('visible');
    },
  };
}

async function askAndDelete(recording) {
  const confirmed = await confirmDialog(t('Aufnahme löschen?'), t('Die Aufnahme wird auf dem VDR gelöscht.'), t('„%@“ löschen', recording.title));
  return confirmed && store.deleteRecording(recording);
}

/** The details show the progress. */
async function exportRecording(recording) {
  if (await store.startExport(recording)) location.hash = `#/recordings/${recording.id}`;
}

/** The format is chosen in the settings. */
const exportTitle = () => (store.exportChoices().format === 'dvd' ? t('Als DVD exportieren') : t('Als MKV exportieren'));

const isActive = (item) => ['waiting', 'searching', 'converting'].includes(item?.state);

function exportCard(item) {
  const isDvd = item.format === 'dvd';
  const title = { waiting: 'Wartet auf den Export …', searching: item.method === 'whole' ? 'Bereite Export vor …' : 'Suche Werbung …', converting: isDvd ? 'Exportiere als DVD …' : 'Exportiere als MKV …', done: isDvd ? 'Als DVD exportiert' : 'Als MKV exportiert', failed: 'Export fehlgeschlagen' }[item.state];
  const removed = item.removed >= 60 ? i18n.duration(item.removed) : undefined;
  const cut = { marks: removed && t('Nach Schnittmarken geschnitten, %@ entfernt', removed), logo: removed && t('%@ Werbung entfernt', removed), none: t('Keine Werbung gefunden'), whole: t('Ganze Aufnahme, ohne Suche nach Werbung') }[item.method];
  const label = isActive(item) ? t('Abbrechen') : t('Ausblenden');
  return h('div', { class: 'card export', 'data-key': 'export' },
    h('div', null, icon(item.state === 'failed' ? 'warning' : item.state === 'done' ? 'check' : 'export'),
      h('strong', { role: 'status' }, t(title)),
      item.progress !== undefined && h('span', null, i18n.percent(item.progress)),
      iconButton(label, 'close', () => store.removeExport(item), '', { 'data-key': 'export-close' })),
    item.progress !== undefined && progressBar(item.progress),
    [item.remaining && t('noch %@', i18n.duration(Math.max(item.remaining, 60))), cut, item.file?.split('/').pop(), item.size && i18n.gigabytes(item.size), item.message]
      .filter(Boolean).map((text) => h('p', null, text)));
}

/** Loads the list and asks again until the plugin has read all picture sizes. */
function recordingsLoader() {
  let timer, isStopped = false, wasConnected = false;
  const load = async () => {
    clearTimeout(timer);
    if (await store.loadRecordings() && !isStopped) timer = setTimeout(load, 2000);
  };
  return {
    load,
    check() {
      const isConnected = state.connection === 'connected';
      if (isConnected && !wasConnected) load();
      wasConnected = isConnected;
    },
    stop() {
      isStopped = true;
      clearTimeout(timer);
    },
  };
}

let search = '';

export function recordingsScreen() {
  const bar = h('div');
  const list = h('div', { class: 'tiles recordings' });
  const disk = h('div');
  const backdrop = colourBackdrop();
  /** Tiles are used again as long as nothing changes, so that pictures and clips stay. */
  const tiles = new Map();
  let scheduled;
  const loadPreviews = previewLoader(() => {
    scheduled ??= setTimeout(() => {
      scheduled = undefined;
      backdrop.show(loadPreviews.colours([...list.children]));
    }, 150);
  });
  let tidied;
  const overlay = h('div');
  const loader = recordingsLoader();
  const field = h('input', {
    type: 'search', value: search, placeholder: t('Aufnahmen durchsuchen'), 'aria-label': t('Aufnahmen durchsuchen'),
    oninput: () => { search = field.value.trim(); update(); },
  });

  function chooseOrder(event) {
    showMenu([{ heading: t('Sortieren nach') }, ...Object.entries(orders).map(([name, order]) => ({
      title: t(order.title), symbol: order.symbol, checked: name === settings.recordingOrder, action: () => store.set('recordingOrder', name),
    }))], { anchor: event.currentTarget });
  }

  function showTiles(recordings) {
    const visible = recordings.map((recording) => {
      const key = JSON.stringify(recording);
      if (!tiles.has(key)) {
        const { element, preview } = tile(recording);
        tiles.set(key, element);
        loadPreviews.add(element, preview, recording);
      }
      return tiles.get(key);
    });
    if (visible.length !== list.children.length || visible.some((element, index) => element !== list.children[index])) {
      render(list, visible);
      loadPreviews.resume();
    }
    const known = new Set(state.recordings.map((recording) => JSON.stringify(recording)));
    for (const [key, element] of tiles) {
      if (known.has(key)) continue;
      loadPreviews.remove(element);
      tiles.delete(key);
    }
  }

  function update() {
    loader.check();
    render(bar, header({
      title: t('Aufnahmen'), large: true,
      actions: [
        iconButton(t('Sortieren nach'), 'sort', chooseOrder, '', { 'data-key': 'order' }),
        iconButton(t('Aktualisieren'), 'refresh', loader.load, state.isLoadingRecordings ? 'busy' : '', { 'data-key': 'refresh' }),
      ],
    }));
    const { compare } = orders[settings.recordingOrder] ?? orders.date;
    const recordings = state.recordings.filter((r) => !search || i18n.contains(r.fullName, search))
      .sort((a, b) => compare(a, b) || b.date - a.date);
    showTiles(recordings);
    render(disk, state.disk && !search && state.recordings.length > 0 && diskBar(state.disk));
    if (tidied !== state.recordings && !state.isLoadingRecordings) {
      tidied = state.recordings;
      previews.tidy(tidied);
    }
    let message;
    if (!state.recordings.length) {
      message = connectionPlaceholder()
        ?? (state.isLoadingRecordings ? spinner(t('Lade Aufnahmen …')) : placeholder('film', t('Keine Aufnahmen')));
    } else if (!recordings.length) message = noResults(search);
    render(overlay, message);
  }
  return {
    element: h('div', { class: 'screen wide' }, backdrop.canvas, bar, h('label', { class: 'search' }, icon('search'), field), disk, list, overlay), update,
    destroy() {
      loader.stop();
      loadPreviews.stop();
      clearTimeout(scheduled);
    },
  };
}

function diskBar({ total, free }) {
  const used = total > 0 ? Math.min(Math.max(1 - free / total, 0), 1) : 0;
  return h('div', { class: 'card disk' },
    h('div', null, h('strong', null, icon('disk'), t('%@ frei', i18n.bytes(free))), h('span', null, t('%@ gesamt', i18n.bytes(total)))),
    h('div', { class: 'progress', 'aria-hidden': 'true' }, h('div', { style: `width:${used * 100}%` })));
}

function tile(recording) {
  const preview = h('div', { class: 'preview', 'aria-hidden': 'true' }, icon('film'));
  const element = h('a', { class: 'tile', href: `#/recordings/${recording.id}`, 'data-key': `recording ${recording.id}`, draggable: 'false' },
    preview,
    h('div', { class: `recording-title${recording.folder ? '' : ' no-folder'}` }, h('strong', null, recording.title), recording.folder && h('span', null, recording.folder)),
    h('div', { class: 'recording-facts' },
      recording.isNew && h('span', { class: 'dot', role: 'img', 'aria-label': t('Neu') }),
      h('b', { class: 'with-year' }, i18n.date(recording.date)), h('b', { class: 'without-year' }, i18n.dateWithoutYear(recording.date)),
      h('span', { class: 'marks' },
        recording.hasErrors && h('span', { class: 'warning' }, icon('warning', t('Aufnahme enthält Empfangsfehler'))),
        recording.isCut && h('span', { class: 'tint' }, icon('scissors', t('Geschnitten'))),
        recording.format && h('span', { class: 'badge' }, recording.format.name),
        recording.dolby && h('span', { class: 'badge', 'aria-label': recording.dolby, role: 'img' }, 'Dolby'),
        recording.length && h('span', null, `${recording.length} h`))));
  contextMenu(element, () => [
    { title: t('Aufnahme streamen'), symbol: 'play', action: () => watch({ recording }) },
    { title: exportTitle(), symbol: 'export', action: () => exportRecording(recording) },
    { heading: t('Am Fernseher') },
    { title: t('Abspielen'), symbol: 'play', action: () => store.play(recording, false) },
    { title: t('Von vorn abspielen'), symbol: 'previous', action: () => store.play(recording, true) },
    { title: t('Löschen'), symbol: 'trash', destructive: true, action: () => askAndDelete(recording) },
  ]);
  return { element, preview };
}

// --- Details ---

export function recordingScreen(number) {
  const element = h('div', { class: 'screen wide recording' });
  const backdrop = h('div', { class: 'backdrop' });
  const loader = recordingsLoader();
  const pictureView = h('div', { class: 'picture' });
  let exportTimer;
  let recording, info, picture, large, view, isStopped = false, isLoading = true, isLoadingPicture = true;

  const find = () => state.recordings.find((r) => String(r.id) === number);

  const findExport = () => state.exports.find((item) => item.recording === recording?.id);

  async function followExport() {
    clearTimeout(exportTimer);
    await store.loadExports();
    if (!isStopped && isActive(findExport())) exportTimer = setTimeout(followExport, 2000);
  }

  async function startExport() {
    if (await store.startExport(recording) && !isStopped) followExport();
  }

  async function loadDetails() {
    followExport();
    store.recordingInfo(recording).then((result) => {
      info = result;
      isLoading = false;
      if (!isStopped) update();
    });
    picture = await previews.detailsPicture(recording);
    if (isStopped) return;
    isLoadingPicture = false;
    if (picture) {
      backdrop.style.backgroundImage = `url("${picture}")`;
      const image = h('img', { src: picture, alt: t('Bild aus der Aufnahme') });
      pictureView.replaceChildren(image);
      loadMore(image);
    }
    update();
  }

  /** The small picture is there at once. A sharp one follows, and the clip. */
  async function loadMore(image) {
    const data = await previews.largePicture(recording).catch(() => undefined);
    if (isStopped) return;
    if (data) image.src = large = URL.createObjectURL(data);
    const clip = showsClips() && await previews.clip(recording, undefined, true);
    if (clip && !isStopped) view = clipView(clip, pictureView);
  }

  async function remove() {
    if (await askAndDelete(recording) && !isStopped) location.hash = '#/recordings';
  }

  function update() {
    if (!recording) {
      recording = find();
      if (recording) loadDetails();
      else loader.check();
    }
    if (!recording) {
      return render(element, header({ back: '#/recordings' }),
        connectionPlaceholder() ?? (state.isLoadingRecordings ? spinner(t('Lade Aufnahmen …')) : placeholder('film', t('Keine Aufnahmen'))));
    }
    // With a known picture size there will be a picture, so keep the space for it.
    const showsPicture = picture || (isLoadingPicture && recording.format);
    const item = findExport();
    const format = info?.format ?? recording.format;
    const key = (label, symbol, className, onclick) => button(label, { symbol, className, onclick, 'data-key': label });
    if (!picture && !pictureView.firstChild) pictureView.append(spinner());
    render(element, backdrop,
      header({ back: '#/recordings', actions: iconButton(t('Löschen'), 'trash', remove, 'destructive-text', { 'data-key': 'delete' }) }),
      h('div', { class: `recording-layout${showsPicture ? ' with-picture' : ''}` },
        detailHead(recording.title, recording.folder, info?.shortText),
        showsPicture && pictureView,
        h('div', { class: 'recording-details' },
          key(t('Aufnahme streamen'), 'play', 'prominent', () => watch({ recording })),
          item && exportCard(item),
          !isActive(item) && key(exportTitle(), 'export', 'glass export-button', startExport),
          h('p', { class: 'label' }, t('Am Fernseher')),
          h('div', { class: 'two' },
            key(t('Abspielen'), 'play', 'glass', () => store.play(recording, false)),
            key(t('Von vorn'), 'previous', 'glass', () => store.play(recording, true))),
          h('div', { class: 'card chips' },
            info?.channelName && chip(info.channelName, 'tv'),
            chip(i18n.dateAndTime(recording.date), 'calendar'),
            recording.length && chip(`${recording.length} h`, 'clock'),
            info?.size && chip(i18n.gigabytes(info.size), 'disk'),
            info?.size && recording.duration > 0 && chip(`Ø ${i18n.bitRate(info.size * 8 / recording.duration)}`, 'gauge'),
            format && chip(`${format.name} · ${format.pixels}`, 'size'),
            recording.dolby && chip(recording.dolby, 'waveform'),
            recording.isCut && chip(t('Geschnitten'), 'scissors'),
            recording.isNew && chip(t('Noch nicht angesehen'), 'sparkles', 'tinted'),
            recording.hasErrors && chip(t('Mit Empfangsfehlern aufgenommen'), 'warning', 'orange')),
          description(info?.description) ?? (isLoading && spinner()))));
    view?.play(); // it stops when the page is drawn again
  }

  return {
    element, update,
    destroy() {
      isStopped = true;
      clearTimeout(exportTimer);
      loader.stop();
      view?.stop();
      if (large) URL.revokeObjectURL(large);
    },
  };
}
