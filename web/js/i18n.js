// Texts. The German text is the key, as in the iOS app; %@ stands for a value.

const languages = ['de', 'en', 'es', 'fr', 'it'];

export const language = navigator.languages.map((l) => l.slice(0, 2).toLowerCase()).find((l) => languages.includes(l)) ?? 'en';
/** The browser's own variant of the language, e.g. en-GB, for dates and times. */
export const locale = navigator.languages.find((l) => l.slice(0, 2).toLowerCase() === language) ?? language;

// "Hoch" is already the key of the remote control.
let texts = { 'Qualität: Hoch': 'Hoch' };

export async function loadTexts() {
  document.documentElement.lang = language;
  if (language === 'de') return;
  const reply = await fetch(`locales/${language}.json`);
  if (reply.ok) texts = await reply.json();
}

export function t(key, ...values) {
  let next = 0;
  return (texts[key] ?? key).replace(/%(?:(\d)\$)?@/g, (_, index) => String(values[index ? index - 1 : next++]));
}

// Dates and times

const formats = new Map();

function format(date, options) {
  const key = JSON.stringify(options);
  if (!formats.has(key)) formats.set(key, new Intl.DateTimeFormat(locale, options));
  return formats.get(key).format(date);
}

export const time = (date) => format(date, { hour: '2-digit', minute: '2-digit' });
export const timeWithSeconds = (date) => format(date, { hour: '2-digit', minute: '2-digit', second: '2-digit' });
export const shortDay = (date) => format(date, { weekday: 'short', day: 'numeric', month: 'long' });
export const longDay = (date) => format(date, { weekday: 'long', day: 'numeric', month: 'long' });
export const dateAndTime = (date) =>
  format(date, { weekday: 'short', day: 'numeric', month: 'long', year: 'numeric', hour: '2-digit', minute: '2-digit' });
export const date = (value) => format(value, { day: 'numeric', month: 'short', year: '2-digit' });
export const dateWithoutYear = (value) => format(value, { day: 'numeric', month: 'short' });

export function startOfDay(value) {
  const day = new Date(value);
  day.setHours(0, 0, 0, 0);
  return day;
}

export function isSameDay(a, b) {
  return startOfDay(a).getTime() === startOfDay(b).getTime();
}

export function tomorrow() {
  const day = new Date();
  day.setDate(day.getDate() + 1);
  return day;
}

/** The next moment after `after` with this time of day, given as "20:15". */
export function nextTime(text, after = new Date()) {
  const [hours, minutes] = text.split(':').map(Number);
  const date = new Date(after);
  date.setHours(hours, minutes, 0, 0);
  if (date <= after) {
    date.setDate(date.getDate() + 1);
    date.setHours(hours, minutes, 0, 0);
  }
  return date;
}

/** Bits of the weekdays, Monday is 0, in the order that is usual in this region. */
export function weekdays() {
  let first = 1;
  try {
    const region = new Intl.Locale(locale);
    first = (region.getWeekInfo?.() ?? region.weekInfo)?.firstDay ?? 1;
  } catch {
    // Some browsers can't tell, Monday is fine then.
  }
  return Array.from({ length: 7 }, (_, index) => (first - 1 + index) % 7);
}

/** `style`: "short" or "long". The first of January 2024 was a Monday. */
export const weekday = (bit, style = 'short') => format(new Date(2024, 0, 1 + bit), { weekday: style });

const units = { gigabyte: 'GB', terabyte: 'TB', day: 'd', hour: 'h', minute: 'min' };

/** `style`: "short" or "long". */
export function withUnit(value, unit, style = 'short', digits = 0) {
  try {
    return new Intl.NumberFormat(locale, { style: 'unit', unit, unitDisplay: style, maximumFractionDigits: digits }).format(value);
  } catch {
    // Safari 14.0 doesn't know units.
    return `${new Intl.NumberFormat(locale, { maximumFractionDigits: digits }).format(value)} ${units[unit]}`;
  }
}

/** The size of a recording, always in GB and also with 1000. */
export const gigabytes = (value) => withUnit(value / 1e9, 'gigabyte', 'short', value < 1e8 ? 2 : 1);

/** Bits per second, always in Mbit/s. */
export const bitRate = (value) => `${new Intl.NumberFormat(locale, { maximumFractionDigits: 1 }).format(value / 1e6)} Mbit/s`;

/** In TB, small amounts in GB, with 1000 as on the box of a disk. */
export function bytes(value) {
  const isSmall = value < 1e11;
  return isSmall ? withUnit(value / 1e9, 'gigabyte') : withUnit(value / 1e12, 'terabyte', 'short', 2);
}

export const percent = (value) => new Intl.NumberFormat(locale, { style: 'percent', maximumFractionDigits: 0 }).format(value);

export function duration(seconds) {
  const minutes = Math.round(seconds / 60);
  const parts = [];
  if (minutes >= 60) parts.push(withUnit(Math.floor(minutes / 60), 'hour'));
  if (minutes % 60 || !parts.length) parts.push(withUnit(minutes % 60, 'minute'));
  return parts.join(' ');
}

const collator = new Intl.Collator(locale, { numeric: true, sensitivity: 'base' });
export const compareNames = (a, b) => collator.compare(a, b);

const searchable = (text) => text.normalize('NFD').replace(/\p{M}/gu, '').toLocaleLowerCase(locale);
/** Ignores case and accents. */
export const contains = (text, search) => searchable(text).includes(searchable(search));
