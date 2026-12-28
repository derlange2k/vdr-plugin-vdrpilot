// Structure of a programme's description. Many stations append the cast, the crew, the year and the age rating
// line by line. Without such lines the text is only divided into paragraphs. Same rules as in the iOS app.

const castLabels = new Set(['darsteller', 'besetzung', 'mitwirkende']);
const labels = new Set([
  'regie', 'drehbuch', 'buch', 'autor', 'autoren', 'buch/autor', 'kamera', 'schnitt', 'musik', 'komponist', 'moderation',
  'moderator', 'gastgeber', 'produzent', 'produktion', 'redaktion', 'experte', 'reporter', 'gast', 'gäste', 'gaststar',
  'kommentar', 'kommentator', 'animation', 'director', 'writer', 'presenter',
]);

/**
 * Returns { paragraphs, cast: [{ name, role }], details: [{ label, value }] }.
 * `known` is already in the head of the screen and not repeated at the beginning.
 */
export function parseDescription(text, known) {
  const lines = text.split(/\r\n|[\n\r\v\f\u0085\u2028\u2029]/).map((line) => line.trim()).filter(Boolean);
  if (lines.length > 1 && lines[0] === known?.trim()) lines.shift();
  const paragraphs = [], cast = [], details = [];
  const add = (label, value) => {
    const detail = details.find((entry) => entry.label === label);
    if (detail) detail.value += `, ${value}`;
    else details.push({ label, value });
  };
  const addCast = (names) => cast.push(...names.split(', ').filter(Boolean).map(person));

  let openLabel; // the following lines belong to it, e.g. "Darsteller:"
  lines.forEach((line, index) => {
    const colon = line.indexOf(':');
    const label = line.slice(0, Math.max(colon, 0));
    const key = label.toLowerCase();
    let match;
    if (labels.has(key) || castLabels.has(key)) {
      const value = line.slice(colon + 1).trim();
      openLabel = value ? undefined : label;
      if (value) castLabels.has(key) ? addCast(value) : add(label, value);
    } else if (line.toLowerCase() === 'hd-produktion') {
      openLabel = undefined;
      add('Produktion', line);
    } else if (/^(Ab|FSK:?) \d+( Jahren?)?$/.test(line)) {
      openLabel = undefined;
      add('Altersfreigabe', line);
    } else if ((match = line.match(/^([\p{L}\/ -]{2,40} (?:19|20)\d\d)\.(?: (\d+ Min)\.)?(?: Von (.+?))?(?:, mit (.+?))?\.?$/u))) {
      openLabel = undefined;
      add('Produktion', match[1]);
      if (match[2]) add('Produktion', `${match[2]}.`);
      if (match[3]) add('Regie', match[3]);
      if (match[4]) addCast(match[4]);
    } else if (isProduction(line, index === 0 && lines.length > 1)) {
      openLabel = undefined;
      add('Produktion', line);
    } else if (openLabel && line.length <= 80 && !/[.!?]$/.test(line)) {
      if (castLabels.has(openLabel.toLowerCase())) cast.push(person(line));
      else add(openLabel, line);
    } else {
      openLabel = undefined;
      paragraphs.push(...line.split(' // ').flatMap(divide));
    }
  });
  return { paragraphs, cast, details };
}

/** "Krimireihe, Großbritannien 2022" or "DEU 2026" */
const isProduction = (line, isFirst) => /^[^.:!?]{2,76} (19|20)\d\d$/.test(line) && (isFirst || /[,/]/.test(line) || /^[A-Z]{2,3} \d{4}$/.test(line));

/** "Role - Name" or "Name (Role)" */
function person(text) {
  let match = text.match(/^(.+?) - (.+)$/);
  if (match) return { name: match[2], role: match[1] };
  match = text.match(/^(.+?) \((.+)\)$/);
  return match ? { name: match[1], role: match[2] } : { name: text };
}

/** Divides long texts between two sentences. */
function divide(text) {
  const words = text.split(' ').filter(Boolean);
  let remaining = words.join(' ').length;
  if (remaining <= 320) return [words.join(' ')];
  const result = [];
  let current = [], length = 0;
  words.forEach((word, index) => {
    current.push(word);
    length += word.length + 1;
    remaining -= word.length + 1;
    if (length >= 200 && remaining >= 100 && endsSentence(word, words[index + 1])) {
      result.push(current.join(' '));
      current = [];
      length = 0;
    }
  });
  result.push(current.join(' '));
  return result;
}

/** Abbreviations such as "Dr." and ordinal numbers don't end a sentence. */
function endsSentence(word, next) {
  if (!/^["„“»«'(]*\p{Lu}/u.test(next)) return false;
  if (/[!?…]["“”«»')]*$/.test(word) || word.endsWith('...')) return true;
  const last = word.match(/([\p{L}\d]+)["“”«»')]*\.["“”«»')]*$/u)?.[1];
  return last !== undefined && last.length >= 4 && last !== 'Prof';
}
