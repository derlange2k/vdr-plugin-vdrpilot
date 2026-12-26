// Pictures and short clips of recordings. The plugin takes a random picture and needs a second
// or more for it, so they are kept in the browser. Requests are made one after the other.

import { vdr } from './api.js';

const PICTURE = 640, LARGE_PICTURE = 1280, CLIP = 640;
/** Clips are larger, so only the ones used last are kept. */
const MAX_CLIPS = 60;

const keyOf = (recording) => `${recording.date.getTime()}|${recording.name}`;

// --- Storage: { picture, position, clip, used } by recording, only in memory if there is no database ---

const memory = new Map();
let database;

function open() {
  database ??= new Promise((resolve) => {
    try {
      const request = indexedDB.open('vdrpilot', 1);
      request.onupgradeneeded = () => request.result.createObjectStore('previews');
      request.onsuccess = () => resolve(request.result);
      request.onerror = request.onblocked = () => resolve(undefined);
    } catch {
      resolve(undefined);
    }
  });
  return database;
}

async function access(mode, action) {
  const db = await open();
  if (!db) return undefined;
  return new Promise((resolve) => {
    try {
      const transaction = db.transaction('previews', mode);
      const request = action(transaction.objectStore('previews'));
      transaction.oncomplete = () => resolve(request?.result);
      transaction.onerror = transaction.onabort = () => resolve(undefined);
    } catch {
      resolve(undefined);
    }
  });
}

async function read(key) {
  if (!memory.has(key)) {
    const stored = await access('readonly', (store) => store.get(key));
    if (!memory.has(key)) memory.set(key, stored ?? {});
  }
  return memory.get(key);
}

function write(key, changes) {
  const entry = { ...memory.get(key), ...changes };
  memory.set(key, entry);
  access('readwrite', (store) => store.put({ picture: entry.picture, position: entry.position, clip: entry.clip, used: Date.now() }, key));
}

/** Removes what belongs to deleted recordings, and all but the latest clips. */
export async function tidy(recordings) {
  if (!recordings.length) return;
  const known = new Set(recordings.map(keyOf));
  await access('readwrite', (store) => {
    const clips = [];
    store.openCursor().onsuccess = ({ target: { result: cursor } }) => {
      if (cursor) {
        if (!known.has(cursor.key)) cursor.delete();
        else if (cursor.value.clip) clips.push([cursor.value.used, cursor.key]);
        return cursor.continue();
      }
      for (const [, key] of clips.sort(([a], [b]) => b - a).slice(MAX_CLIPS)) {
        store.get(key).onsuccess = ({ target }) => store.put({ ...target.result, clip: undefined }, key);
      }
    };
  });
  for (const [key, entry] of memory) {
    if (known.has(key)) continue;
    if (entry.url) URL.revokeObjectURL(entry.url);
    memory.delete(key);
  }
}

// --- Queue ---

const waiting = [];
let isBusy = false;

async function work() {
  if (isBusy) return;
  isBusy = true;
  while (waiting.length) {
    waiting.sort((a, b) => a.priority - b.priority); // stable, so otherwise in order
    const job = waiting.shift();
    // What isn't visible any more can wait.
    if (job.signal?.aborted) job.resolve(undefined);
    else await job.action().then(job.resolve, () => job.resolve(undefined));
  }
  isBusy = false;
}

function inTurn(priority, signal, action) {
  return new Promise((resolve) => {
    waiting.push({ priority, signal, action, resolve });
    work();
  });
}

const DETAILS = 0, PICTURES = 1, CLIPS = 2;

// --- Pictures and clips ---

const pictureURL = (entry) => entry.picture && (entry.url ??= URL.createObjectURL(entry.picture));

/** Address of the small picture, undefined if there is none. */
export async function picture(recording, signal, priority = PICTURES) {
  const key = keyOf(recording);
  const entry = await read(key);
  if (entry.picture || entry.hasNone) return pictureURL(entry);
  return inTurn(priority, signal, async () => {
    if (!memory.get(key)?.picture) {
      const { data, position } = await vdr.recordingPicture(recording, PICTURE) ?? {};
      if (data) write(key, { picture: data, position });
      else memory.set(key, { hasNone: true }); // until the page is loaded again
    }
    return pictureURL(memory.get(key));
  });
}

/** The same picture in full size, to be released by the caller. */
export const largePicture = async (recording) => {
  const { position } = await read(keyOf(recording));
  // Without a position (plugin before 0.13) it would be a different picture.
  if (position === undefined) return undefined;
  return inTurn(DETAILS, undefined, async () => (await vdr.recordingPicture(recording, LARGE_PICTURE, position))?.data);
};

/** The plugin is too old for clips; checked again when the page is loaded. */
let hasNoClips = false;

/** The clip that begins with the picture, undefined if there is none. */
export async function clip(recording, signal, isDetails = false) {
  const key = keyOf(recording);
  const entry = await read(key);
  if (entry.clip || entry.hasNoClip) return entry.clip;
  return inTurn(isDetails ? DETAILS : CLIPS, signal, async () => {
    if (hasNoClips) return undefined;
    if (memory.get(key)?.position === undefined) {
      // The picture is from an older plugin. Take a new one, which the clip then begins with.
      const { data, position } = await vdr.recordingPicture(recording, PICTURE) ?? {};
      if (!data) return undefined;
      if (position === undefined) {
        hasNoClips = true;
        return undefined;
      }
      write(key, { picture: data, position });
    }
    if (!memory.get(key).clip) {
      const data = await vdr.recordingClip(recording, CLIP, memory.get(key).position);
      if (data) write(key, { clip: data });
      else memory.set(key, { ...memory.get(key), hasNoClip: true });
    }
    return memory.get(key).clip;
  });
}

export const detailsPicture = (recording) => picture(recording, undefined, DETAILS);
