// Logos of the channels (plugin 0.32). They come from a skin of VDR, so they have large
// transparent borders and any colour: black ones would be invisible in dark mode and white
// ones in light mode. Therefore they are trimmed and get a light or a dark background.

import { h } from './ui.js';

/** Address -> { url, isLight }, or a promise of it. */
const known = new Map();
const addresses = new WeakMap();
const MARGIN = 2;

/** Undefined if the channel has no logo. The name is always shown as well, so it needs no label. */
export function channelLogo(channel, className = '') {
  if (!channel?.logo) return undefined;
  const element = h('span', { class: `channel-logo ${className}`, 'aria-hidden': 'true' });
  const logo = known.get(channel.logo);
  if (logo?.url) show(element, logo);
  else {
    addresses.set(element, channel.logo);
    observer.observe(element);
  }
  return element;
}

let checked, result;

/** Does the server have logos at all? Without them the screens look as before. */
export function hasLogos(channels) {
  if (channels !== checked) {
    checked = channels;
    result = channels.some((channel) => channel.logo);
  }
  return result;
}

// There may be hundreds of channels, so only what is visible gets loaded.
const observer = new IntersectionObserver((entries) => {
  for (const { target, isIntersecting } of entries) {
    if (!isIntersecting) continue;
    observer.unobserve(target);
    load(addresses.get(target)).then((logo) => show(target, logo), () => target.classList.add('missing'));
  }
}, { rootMargin: '200px' });

function show(element, logo) {
  element.classList.toggle('on-dark', logo.isLight);
  element.replaceChildren(h('img', { src: logo.url, alt: '', draggable: 'false' }));
}

function load(address) {
  if (!known.has(address)) {
    const request = prepare(address);
    known.set(address, request);
    // After a failure try again the next time.
    request.then((logo) => known.set(address, logo), () => known.delete(address));
  }
  return Promise.resolve(known.get(address));
}

async function prepare(address) {
  const image = new Image();
  image.src = address;
  await image.decode();
  const { naturalWidth: width, naturalHeight: height } = image;
  const canvas = h('canvas', { width, height });
  const context = canvas.getContext('2d');
  context.drawImage(image, 0, 0);
  const { data } = context.getImageData(0, 0, width, height);
  const { left, top, right, bottom, isLight } = measure(data, width, height);
  if (right < left) throw new Error('empty logo');

  const trimmed = h('canvas', { width: right - left + 1, height: bottom - top + 1 });
  trimmed.getContext('2d').drawImage(canvas, -left, -top);
  const blob = await new Promise((resolve) => trimmed.toBlob(resolve));
  return { url: URL.createObjectURL(blob), isLight };
}

/** The part that isn't transparent or just a shadow, and whether its outline is white. */
function measure(data, width, height) {
  const alpha = (x, y) => (x < 0 || y < 0 || x >= width || y >= height ? 0 : data[(y * width + x) * 4 + 3]);
  let left = width, top = height, right = -1, bottom = -1, light = 0, dark = 0, count = 0;
  for (let y = 0; y < height; y++) {
    for (let x = 0; x < width; x++) {
      if (alpha(x, y) < 200) continue;
      left = Math.min(left, x); right = Math.max(right, x);
      top = Math.min(top, y); bottom = Math.max(bottom, y);
      // White text inside of a coloured box is visible anyway, so only the outline matters.
      if (alpha(x - 3, y) >= 150 && alpha(x + 3, y) >= 150 && alpha(x, y - 3) >= 150 && alpha(x, y + 3) >= 150) continue;
      const i = (y * width + x) * 4;
      const brightness = (0.299 * data[i] + 0.587 * data[i + 1] + 0.114 * data[i + 2]) / 255;
      count++;
      if (brightness > 0.85) light++;
      else if (brightness < 0.3) dark++;
    }
  }
  return {
    left: Math.max(left - MARGIN, 0), top: Math.max(top - MARGIN, 0),
    right: right < 0 ? -1 : Math.min(right + MARGIN, width - 1), bottom: Math.min(bottom + MARGIN, height - 1),
    isLight: light >= count * 0.3 && dark <= count * 0.1,
  };
}
