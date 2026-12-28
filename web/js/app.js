// Start of the app: tabs, screens and their addresses (#/now, #/recordings/12 …).

import { loadTexts, t } from './i18n.js';
import * as store from './store.js';
import { alertDialog, h, icon, parents } from './ui.js';
import * as player from './views/player.js';
import { channelScreen, eventScreen, nowScreen, repeatsScreen } from './views/now.js';
import { channelsScreen } from './views/channels.js';
import { recordingScreen, recordingsScreen } from './views/recordings.js';
import { remoteScreen } from './views/remote.js';
import { settingsScreen } from './views/settings.js';
import { teletextScreen } from './views/teletext-channels.js';
import { timersScreen } from './views/timers.js';

const routes = [
  [/^now$/, nowScreen],
  [/^now\/([^/]+)$/, channelScreen],
  [/^now\/([^/]+)\/(\d+)$/, eventScreen],
  [/^now\/([^/]+)\/(\d+)\/repeats$/, repeatsScreen],
  [/^channels$/, channelsScreen],
  [/^timers$/, timersScreen],
  [/^recordings$/, recordingsScreen],
  [/^recordings\/(\d+)$/, recordingScreen],
  [/^teletext(?:\/([^/]+))?$/, teletextScreen],
  [/^remote$/, remoteScreen],
  [/^settings(?:\/(server|status|appearance|remote|timers))?$/, settingsScreen],
];

let screen;
/** Scroll position of each screen, for the way back. */
const positions = new Map();

/** Notes where a sub-screen was opened from, unless this is the way back. */
function remember(from, to) {
  if (from === to || !from.startsWith('now') || !to.startsWith('now/')) return;
  for (let path = from; path; path = parents.get(path)) if (path === to) return;
  parents.set(to, from);
}

function show() {
  const path = location.hash.replace(/^#\/?/, '') || 'now';
  if (screen) {
    positions.set(screen.path, scrollY);
    screen.destroy?.();
    remember(screen.path, path);
    // The browser's back button may be used while something is open.
    if (screen.path !== path) for (const dialog of document.querySelectorAll('dialog[open]')) dialog.close();
  }
  const [match, create] = routes.map(([pattern, view]) => [path.match(pattern), view]).find(([found]) => found) ?? [[], nowScreen];
  const tab = path.split('/')[0];
  for (const link of document.querySelectorAll('nav a')) {
    if (link.dataset.tab === tab) link.setAttribute('aria-current', 'page');
    else link.removeAttribute('aria-current');
  }
  let parameters;
  try {
    parameters = match.slice(1).map((value) => value && decodeURIComponent(value));
  } catch {
    return location.replace('#/now');
  }
  screen = { path, ...create(...parameters) };
  document.querySelector('main').replaceChildren(screen.element);
  screen.update?.();
  scrollTo(0, positions.get(path) ?? 0);
}

function applyAccent() {
  document.documentElement.dataset.accent = store.settings.accent;
}

async function main() {
  await loadTexts();
  store.onAlert(alertDialog);
  store.player.isActive = player.isActive;
  applyAccent();

  const tab = (name, title, symbol) => h('a', { href: `#/${name}`, 'data-tab': name }, icon(symbol), h('span', null, title));
  document.body.replaceChildren(
    h('nav', { 'aria-label': 'VDR Pilot' },
      h('div', { class: 'brand', 'aria-hidden': 'true' }, h('img', { src: 'icons/icon.svg', alt: '', width: 40, height: 40 }), 'VDR Pilot'),
      tab('now', t('Jetzt'), 'tv'), tab('channels', t('Kanäle'), 'list'),
      tab('timers', t('Timer'), 'timer'), tab('recordings', t('Aufnahmen'), 'film'),
      tab('teletext', t('Teletext'), 'teletext'),
      tab('remote', t('Remote'), 'remote'), tab('settings', t('Einstellungen'), 'gear')),
    h('main'));

  addEventListener('hashchange', show);
  store.observe(() => {
    applyAccent();
    screen?.update?.();
  });
  document.addEventListener('visibilitychange', () => {
    // Try again when coming back, for instance after the VPN was turned on.
    if (!document.hidden && store.state.connection === 'failed') store.connect();
  });

  show();
  await store.connect();
}

main();
