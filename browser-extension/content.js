// Delta Downloader content script: magnet clicks, the Alt-click marker and the "Download" pill over videos.
// It only talks to the extension's own service worker.
(() => {
  const send = message => {
    try { return chrome.runtime.sendMessage(message).catch(() => null); }
    catch { return Promise.resolve(null); }   // the extension was reloaded; this page needs a refresh
  };

  // Alt-click is Chrome's own "download this link" gesture; the service worker leaves that download to Chrome.
  addEventListener('mousedown', event => { if (event.altKey && event.button === 0) send({action: 'alt'}); }, true);
  addEventListener('click', event => { if (event.altKey) send({action: 'alt'}); }, true);

  // Plain left clicks on magnet links go to Delta; modified clicks keep the browser's behaviour.
  addEventListener('click', event => {
    if (event.button !== 0 || event.altKey || event.ctrlKey || event.shiftKey || event.metaKey) return;
    const anchor = event.composedPath().find(node => node.tagName === 'A' && /^magnet:/i.test(node.getAttribute('href') || ''));
    if (!anchor) return;
    event.preventDefault();
    send({action: 'magnet', url: anchor.href});
  }, true);

  // ---- the pill over videos (closed shadow root: page styles and scripts cannot reach it, and it cannot leak into the page)
  const MIN_WIDTH = 240, MIN_HEIGHT = 135, HIDE_DELAY_MS = 600, RESULT_MS = 2500;
  let host = null, pill = null, button = null, more = null, menu = null, label = null, video = null, hideTimer = 0, resultTimer = 0, pointer = null, framePending = false;
  // The pill says what it saves and lets you change it: the same choice as the popup (a picture size, or MP3 for the sound alone).
  const QUALITIES = ['best', '2160p', '1440p', '1080p', '720p', '480p', '360p'];
  const CHOICES = [['mp3', 'MP3 audio', 'sound only'], ['best', 'Best quality', ''], ['2160p', '2160p', '4K'], ['1440p', '1440p', '2K'], ['1080p', '1080p', 'Full HD'],
    ['720p', '720p', 'HD'], ['480p', '480p', ''], ['360p', '360p', '']];
  let mp3 = false, quality = 'best';
  const picked = () => mp3 ? 'mp3' : quality;
  const idleLabel = () => mp3 ? 'Download MP3' : quality === 'best' ? 'Download' : 'Download ' + quality;
  const idleName = () => mp3 ? 'Save the sound of this video as MP3 with Delta' : quality === 'best' ? 'Download this video with Delta' : 'Download this video with Delta, up to ' + quality;
  function applyChoice(values) {
    mp3 = values.videoMode === 'mp3';
    quality = QUALITIES.includes(values.videoQuality) ? values.videoQuality : 'best';
    if (label && /^Download/.test(label.textContent)) label.textContent = idleLabel();
    if (button) button.setAttribute('aria-label', idleName());
    if (menu) for (const item of menu.children) { const on = item.dataset.value === picked(); item.setAttribute('aria-checked', String(on)); item.classList.toggle('on', on); }
  }
  try {
    chrome.storage.local.get(['videoMode', 'videoQuality']).then(applyChoice, () => {});
    chrome.storage.onChanged.addListener((changes, area) => {
      if (area !== 'local' || !(changes.videoMode || changes.videoQuality)) return;
      applyChoice({videoMode: changes.videoMode ? changes.videoMode.newValue : mp3 ? 'mp3' : 'video', videoQuality: changes.videoQuality ? changes.videoQuality.newValue : quality});
    });
  } catch { /* the extension was reloaded; this page needs a refresh */ }
  function choose(value) {
    const values = value === 'mp3' ? {videoMode: 'mp3', videoQuality: quality} : {videoMode: 'video', videoQuality: value};
    applyChoice(values);
    try { chrome.storage.local.set(values).catch(() => {}); } catch { /* reloaded */ }
  }

  const STYLE = `
    :host { all: initial; }
    .pill { position: fixed; z-index: 2147483647; display: none; align-items: stretch; border-radius: 999px; background: #bcd8ff; color: #06203f;
      border: 1px solid rgba(255,255,255,.55); font: 600 13px/1 'Segoe UI', system-ui, sans-serif; letter-spacing: .01em; pointer-events: auto;
      box-shadow: 0 2px 12px rgba(0,0,0,.5); }
    .pill.on { display: flex; }
    button { all: initial; box-sizing: border-box; display: flex; align-items: center; gap: 7px; cursor: pointer; color: inherit; font: inherit; letter-spacing: inherit; }
    .go { padding: 7px 8px 7px 9px; border-radius: 999px 0 0 999px; }
    .more { padding: 7px 10px 7px 8px; border-radius: 0 999px 999px 0; box-shadow: inset 1px 0 0 rgba(6,32,63,.25); font-size: 10px; }
    button:hover { background: #d3e5ff; }
    button:focus-visible { outline: 2px solid #fff; outline-offset: 2px; box-shadow: 0 0 0 4px #06203f; }
    .mark { display: grid; place-items: center; width: 18px; height: 18px; border-radius: 6px; background: #06203f; color: #bcd8ff; font-size: 13px; }
    .menu { position: absolute; right: 0; top: calc(100% + 6px); display: none; min-width: 184px; padding: 5px; border-radius: 14px; background: #06203f; color: #e4eefc;
      border: 1px solid rgba(188,216,255,.35); box-shadow: 0 6px 24px rgba(0,0,0,.55); }
    .menu.open { display: block; }
    .menu button { width: 100%; padding: 8px 10px; border-radius: 9px; gap: 8px; font-weight: 500; }
    .menu button i { font-style: normal; margin-left: auto; opacity: .7; font-size: 11px; }
    .menu button::before { content: ''; width: 8px; height: 8px; border-radius: 50%; border: 1.5px solid #8fb3e6; box-sizing: border-box; }
    .menu button.on::before { background: #bcd8ff; border-color: #bcd8ff; }
    .menu button.on { font-weight: 700; }
    .menu button:hover, .menu button:focus-visible { background: #12335c; outline: none; }
    .menu hr { all: initial; display: block; height: 1px; margin: 4px 6px; background: rgba(188,216,255,.22); }
  `;

  function ensureOverlay() {
    if (host) return;
    host = document.createElement('div');
    host.style.cssText = 'all:initial;position:fixed;left:0;top:0;width:0;height:0;pointer-events:none;z-index:2147483647';
    const root = host.attachShadow({mode: 'closed'});
    const style = document.createElement('style');
    style.textContent = STYLE;
    pill = document.createElement('div');
    pill.className = 'pill';
    button = document.createElement('button');
    button.type = 'button';
    button.className = 'go';
    button.setAttribute('aria-label', idleName());
    const mark = document.createElement('span');
    mark.className = 'mark';
    mark.textContent = 'Δ';
    label = document.createElement('span');
    label.textContent = idleLabel();
    button.append(mark, label);
    more = document.createElement('button');
    more.type = 'button';
    more.className = 'more';
    more.textContent = '▾';
    more.setAttribute('aria-label', 'Choose MP3 or a video size');
    more.setAttribute('aria-haspopup', 'menu');
    more.setAttribute('aria-expanded', 'false');
    menu = document.createElement('div');
    menu.className = 'menu';
    menu.setAttribute('role', 'menu');
    menu.setAttribute('aria-label', 'Save as');
    for (const [value, name, note] of CHOICES) {
      const item = document.createElement('button');
      item.type = 'button';
      item.dataset.value = value;
      item.setAttribute('role', 'menuitemradio');
      item.append(document.createTextNode(name));
      if (note) { const small = document.createElement('i'); small.textContent = note; item.append(small); }
      menu.append(item);
      if (value === 'mp3') menu.append(document.createElement('hr'));
    }
    applyChoice({videoMode: mp3 ? 'mp3' : 'video', videoQuality: quality});
    pill.append(button, more, menu);
    root.append(style, pill);
    button.addEventListener('click', onPillClick);
    more.addEventListener('click', event => { event.preventDefault(); event.stopPropagation(); menu.classList.contains('open') ? closeMenu(true) : openMenu(); });
    more.addEventListener('keydown', event => { if (event.key === 'ArrowDown') { event.preventDefault(); openMenu(); } });
    menu.addEventListener('click', event => {
      const item = event.target.closest && event.target.closest('button');
      if (!item) return;
      event.preventDefault();
      event.stopPropagation();
      choose(item.dataset.value);
      closeMenu(true);
    });
    menu.addEventListener('keydown', event => {
      const items = [...menu.querySelectorAll('button')], at = items.indexOf(root.activeElement);
      if (event.key === 'ArrowDown') { event.preventDefault(); items[(at + 1) % items.length].focus(); }
      else if (event.key === 'ArrowUp') { event.preventDefault(); items[(at - 1 + items.length) % items.length].focus(); }
      else if (event.key === 'Escape') { event.preventDefault(); event.stopPropagation(); closeMenu(true); }
    });
    pill.addEventListener('keydown', event => { if (event.key === 'Escape') hide(); });
    pill.addEventListener('mouseenter', () => clearTimeout(hideTimer));
    (document.documentElement || document).appendChild(host);
  }

  function openMenu() {
    if (!menu) return;
    menu.classList.add('open');
    more.setAttribute('aria-expanded', 'true');
    const box = pill.getBoundingClientRect();
    menu.style.top = box.bottom + 190 > innerHeight && box.top > 200 ? 'auto' : '';
    menu.style.bottom = menu.style.top === 'auto' ? 'calc(100% + 6px)' : '';
    (menu.querySelector('.on') || menu.querySelector('button')).focus();
  }

  function closeMenu(refocus) {
    if (!menu || !menu.classList.contains('open')) return;
    menu.classList.remove('open');
    more.setAttribute('aria-expanded', 'false');
    if (refocus) more.focus();
  }
  addEventListener('click', event => { if (menu && menu.classList.contains('open') && event.target !== host) closeMenu(false); }, true);

  function eligible(candidate) {
    if (!candidate || !candidate.isConnected || document.fullscreenElement) return false;
    const box = candidate.getBoundingClientRect();
    return box.width >= MIN_WIDTH && box.height >= MIN_HEIGHT && box.bottom > 0 && box.right > 0 && box.top < innerHeight && box.left < innerWidth;
  }

  function place() {
    if (!video || !pill) return;
    const box = video.getBoundingClientRect();
    const width = pill.offsetWidth || 140;
    const left = Math.min(Math.max(box.right - width - 12, 4), innerWidth - width - 4);
    const top = Math.min(Math.max(box.top + 12, 4), innerHeight - 40);
    pill.style.left = left + 'px';
    pill.style.top = top + 'px';
  }

  function show(target) {
    if (!eligible(target)) return hide();
    ensureOverlay();
    clearTimeout(hideTimer);
    video = target;
    pill.classList.add('on');
    place();
  }

  function hide() {
    clearTimeout(hideTimer);
    video = null;
    closeMenu(false);
    if (pill) pill.classList.remove('on');
  }

  function videoUnder(event) {
    const viaPath = event.composedPath().find(node => node instanceof HTMLVideoElement);
    if (viaPath) return viaPath;
    // A transparent player layer often sits on top of the <video>, so look at everything under the pointer.
    return document.elementsFromPoint(event.clientX, event.clientY).find(node => node instanceof HTMLVideoElement) || null;
  }

  addEventListener('mousemove', event => {
    pointer = event;
    if (framePending) return;
    framePending = true;
    requestAnimationFrame(() => {
      framePending = false;
      if (!pointer) return;
      if (host && pointer.target === host) return;   // over the pill itself
      const found = videoUnder(pointer);
      if (found && eligible(found)) show(found);
      else if (video) { clearTimeout(hideTimer); hideTimer = setTimeout(() => { if (!host.matches(':hover') && !(menu && menu.classList.contains('open'))) hide(); }, HIDE_DELAY_MS); }
    });
  }, {capture: true, passive: true});

  // Keyboard: a focused video shows the pill, and Tab moves into it.
  addEventListener('focusin', event => { if (event.target instanceof HTMLVideoElement && eligible(event.target)) show(event.target); }, true);
  addEventListener('keydown', event => {
    if (event.key === 'Tab' && !event.shiftKey && video && event.target === video && pill && pill.classList.contains('on')) {
      event.preventDefault();
      button.focus();
    }
  }, true);
  document.addEventListener('fullscreenchange', hide);
  addEventListener('scroll', place, {capture: true, passive: true});
  addEventListener('resize', place);

  async function onPillClick(event) {
    event.preventDefault();
    event.stopPropagation();
    if (!video) return;
    label.textContent = 'Sending…';
    const result = await send({action: 'overlay', src: video.currentSrc || video.src || ''});
    label.textContent = result && result.ok ? 'Sent' : 'Not sent';
    clearTimeout(resultTimer);
    resultTimer = setTimeout(() => { if (label) label.textContent = idleLabel(); }, RESULT_MS);
  }
})();
