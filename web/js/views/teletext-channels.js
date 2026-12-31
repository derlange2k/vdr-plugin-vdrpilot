// Tab "Teletext": the channels that have teletext, next to it the pages of the chosen one.
// Narrow windows show either of them.

import { channelLogo } from '../logos.js';
import { contains, t } from '../i18n.js';
import * as store from '../store.js';
import { state } from '../store.js';
import { h, header, icon, placeholder, render, spinner } from '../ui.js';
import { connectionPlaceholder, noResults, split } from './now.js';
import { teletextView } from './teletext.js';

let search = '';
/** The list scrolls by itself in wide windows. */
let position = 0;

export function teletextScreen(channelID) {
  const list = h('div', { class: 'teletext-list' });
  const pane = h('div', { class: 'teletext-pane' });
  const field = h('input', {
    type: 'search', value: search, placeholder: t('Sender suchen'), 'aria-label': t('Sender suchen'),
    oninput: () => { search = field.value.trim(); update(); },
  });
  const element = h('div', { class: `screen wide teletext-screen${channelID ? ' chosen' : ''}` },
    h('div', { class: 'teletext-channels' }, header({ title: t('Teletext'), isInMore: true, large: true }), h('label', { class: 'search' }, icon('search'), field), list), pane);
  let view, wasConnected = false, isRestored = false;

  function entry(channel) {
    return h('a', { href: `#/teletext/${encodeURIComponent(channel.id)}`, 'data-key': channel.id, 'aria-current': channel.id === channelID && 'true' },
      h('span', { class: 'number' }, channel.number), channelLogo(channel), h('strong', null, channel.name));
  }

  function update() {
    const isConnected = state.connection === 'connected';
    if (isConnected && !wasConnected && !state.channels.length) store.loadProgramGuide();
    wasConnected = isConnected;

    const all = state.channels.filter((channel) => channel.hasTeletext);
    const found = search ? all.filter((channel) => contains(channel.name, search) || String(channel.number) === search) : all;
    if (found.length) {
      render(list, split(found).map((group) => [
        group.name && h('h2', { class: 'section' }, group.name),
        h('div', { class: 'rows' }, group.channels.map(entry)),
      ]));
    } else if (all.length) render(list, noResults(search));
    else if (state.channels.length) render(list, placeholder('teletext', t('Kein Sender mit Teletext')));
    else render(list, connectionPlaceholder() ?? (state.isLoadingChannels || !isConnected ? spinner(t('Lade Kanäle …')) : placeholder('tv-off', t('Keine Kanäle'))));
    if (found.length && !isRestored) {
      isRestored = true;
      list.scrollTop = position;
    }

    if (view) return;
    const channel = state.channels.find((c) => c.id === channelID);
    if (channel) {
      view = teletextView(channel, () => { location.hash = '#/teletext'; });
      render(pane, view.element);
      view.element.focus({ preventScroll: true });
    } else if (!channelID) render(pane, placeholder('teletext', t('Wähle einen Sender')));
    else render(pane, state.channels.length ? placeholder('tv-off', t('Der VDR kennt diesen Sender nicht.')) : connectionPlaceholder() ?? spinner(t('Lade Kanäle …')));
  }

  return {
    element, update,
    destroy() {
      position = list.scrollTop;
      view?.destroy();
    },
  };
}
