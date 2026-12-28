// Says so if the browser is too old for the app, instead of an empty page. This file is plain
// old JavaScript, because such a browser can't read the others.
window.addEventListener('load', function () {
  setTimeout(function () {
    var main = document.querySelector('main');
    if (main && main.firstChild) return;
    var isGerman = /^de/i.test(navigator.language || '');
    var text = document.createElement('p');
    text.style.cssText = 'margin: 20vh auto; max-width: 30em; padding: 0 20px; text-align: center';
    text.textContent = isGerman
      ? 'VDR Pilot konnte nicht starten. Wahrscheinlich ist dieser Browser zu alt: Nötig ist Safari 14, Chrome 87, Firefox 85 oder neuer.'
      : 'VDR Pilot could not start. This browser is probably too old: Safari 14, Chrome 87, Firefox 85 or newer is required.';
    document.body.innerHTML = '';
    document.body.appendChild(text);
  }, 6000);
});
