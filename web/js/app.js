// Start of the app: tabs, screens and their addresses (#/now, #/recordings/12 …).

import './compat.js';
import { loadTexts, t } from './i18n.js';
import * as store from './store.js';
import { alertDialog, h, icon, isNarrow, parents } from './ui.js';
import * as player from './views/player.js';
import { channelScreen, eventScreen, nowScreen, repeatsScreen } from './views/now.js';
import { guideScreen } from './views/guide.js';
import { channelsScreen } from './views/channels.js';
import { recordingScreen, recordingsScreen } from './views/recordings.js';
import { remoteScreen } from './views/remote.js';
import { settingsScreen } from './views/settings.js';
import { statusScreen } from './views/status.js';
import { teletextScreen } from './views/teletext-channels.js';
import { timersScreen } from './views/timers.js';

const routes = [
  [/^now$/, nowScreen],
  [/^now\/([^/]+)$/, channelScreen],
  [/^now\/([^/]+)\/(\d+)$/, eventScreen],
  [/^now\/([^/]+)\/(\d+)\/repeats$/, repeatsScreen],
  [/^guide$/, guideScreen],
  [/^channels$/, channelsScreen],
  [/^timers$/, timersScreen],
  [/^recordings$/, recordingsScreen],
  [/^recordings\/(\d+)$/, recordingScreen],
  [/^teletext(?:\/([^/]+))?$/, teletextScreen],
  [/^remote$/, remoteScreen],
  [/^status$/, statusScreen],
  [/^settings(?:\/(server|appearance|remote|recordings|timers))?$/, settingsScreen],
];

let screen;
/** Scroll position of each screen, for the way back. */
const positions = new Map();

/** Notes where a sub-screen was opened from, unless this is the way back. */
function remember(from, to) {
  if (from === to || !/^(now|guide)/.test(from) || !to.startsWith('now/')) return;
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
  let parameters;
  try {
    parameters = match.slice(1).map((value) => value && decodeURIComponent(value));
  } catch {
    return location.replace('#/now');
  }
  screen = { path, ...create(...parameters) };
  markTab();
  document.querySelector('main').replaceChildren(screen.element);
  screen.update?.();
  scrollTo(0, positions.get(path) ?? 0);
}

/** Narrow windows have a tab "More" instead of those that don't fit there. */
function markTab() {
  let path = screen.path;
  while (parents.has(path)) path = parents.get(path);
  let tab = path.split('/')[0];
  if (isNarrow.matches && ['guide', 'channels', 'teletext', 'status'].includes(tab)) tab = 'settings';
  for (const link of document.querySelectorAll('nav a')) {
    if (link.dataset.tab === tab) link.setAttribute('aria-current', 'page');
    else link.removeAttribute('aria-current');
  }
}

function applyAccent() {
  document.documentElement.dataset.accent = store.settings.accent;
}

async function main() {
  await loadTexts();
  store.onAlert(alertDialog);
  store.player.isActive = player.isActive;
  applyAccent();

  const tab = (name, title, symbol, className) => h('a', { href: `#/${name}`, 'data-tab': name, class: className }, icon(symbol), h('span', null, title));
  document.body.replaceChildren(
    h('nav', { 'aria-label': 'VDR Pilot' },
      h('div', { class: 'brand', 'aria-hidden': 'true' }, h('img', { src: 'icons/icon.svg', alt: '', width: 40, height: 40 }), 'VDR Pilot'),
      tab('now', t('Jetzt'), 'tv'), tab('guide', t('Programmheft'), 'guide', 'only-wide'), tab('channels', t('Kanäle'), 'list', 'only-wide'), tab('timers', t('Timer'), 'timer'),
      tab('recordings', t('Aufnahmen'), 'film'), tab('remote', t('Remote'), 'remote'),
      tab('teletext', t('Teletext'), 'teletext', 'only-wide'),
      tab('status', t('Status'), 'gauge', 'only-wide'),
      tab('settings', t('Einstellungen'), 'gear', 'only-wide'), tab('settings', t('Mehr'), 'more', 'only-narrow')),
    h('main'));

  addEventListener('hashchange', show);
  isNarrow.addEventListener('change', markTab);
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
