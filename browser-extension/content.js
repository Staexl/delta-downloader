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
  let host = null, button = null, label = null, video = null, hideTimer = 0, resultTimer = 0, pointer = null, framePending = false;

  const STYLE = `
    :host { all: initial; }
    button { all: initial; box-sizing: border-box; position: fixed; z-index: 2147483647; display: none; align-items: center; gap: 7px;
      padding: 7px 14px 7px 9px; border-radius: 999px; background: #bcd8ff; color: #06203f; border: 1px solid rgba(255,255,255,.55);
      font: 600 13px/1 'Segoe UI', system-ui, sans-serif; letter-spacing: .01em; cursor: pointer; pointer-events: auto;
      box-shadow: 0 2px 12px rgba(0,0,0,.5); }
    button.on { display: flex; }
    button:hover { background: #d3e5ff; }
    button:focus-visible { outline: 2px solid #fff; outline-offset: 2px; box-shadow: 0 0 0 4px #06203f, 0 2px 12px rgba(0,0,0,.5); }
    .mark { display: grid; place-items: center; width: 18px; height: 18px; border-radius: 6px; background: #06203f; color: #bcd8ff; font-size: 13px; }
  `;

  function ensureOverlay() {
    if (host) return;
    host = document.createElement('div');
    host.style.cssText = 'all:initial;position:fixed;left:0;top:0;width:0;height:0;pointer-events:none;z-index:2147483647';
    const root = host.attachShadow({mode: 'closed'});
    const style = document.createElement('style');
    style.textContent = STYLE;
    button = document.createElement('button');
    button.type = 'button';
    button.setAttribute('aria-label', 'Download this video with Delta');
    const mark = document.createElement('span');
    mark.className = 'mark';
    mark.textContent = 'Δ';
    label = document.createElement('span');
    label.textContent = 'Download';
    button.append(mark, label);
    root.append(style, button);
    button.addEventListener('click', onPillClick);
    button.addEventListener('keydown', event => { if (event.key === 'Escape') hide(); });
    button.addEventListener('mouseenter', () => clearTimeout(hideTimer));
    (document.documentElement || document).appendChild(host);
  }

  function eligible(candidate) {
    if (!candidate || !candidate.isConnected || document.fullscreenElement) return false;
    const box = candidate.getBoundingClientRect();
    return box.width >= MIN_WIDTH && box.height >= MIN_HEIGHT && box.bottom > 0 && box.right > 0 && box.top < innerHeight && box.left < innerWidth;
  }

  function place() {
    if (!video || !button) return;
    const box = video.getBoundingClientRect();
    const width = button.offsetWidth || 110;
    const left = Math.min(Math.max(box.right - width - 12, 4), innerWidth - width - 4);
    const top = Math.min(Math.max(box.top + 12, 4), innerHeight - 40);
    button.style.left = left + 'px';
    button.style.top = top + 'px';
  }

  function show(target) {
    if (!eligible(target)) return hide();
    ensureOverlay();
    clearTimeout(hideTimer);
    video = target;
    button.classList.add('on');
    place();
  }

  function hide() {
    clearTimeout(hideTimer);
    video = null;
    if (button) button.classList.remove('on');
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
      else if (video) { clearTimeout(hideTimer); hideTimer = setTimeout(() => { if (!host.matches(':hover')) hide(); }, HIDE_DELAY_MS); }
    });
  }, {capture: true, passive: true});

  // Keyboard: a focused video shows the pill, and Tab moves into it.
  addEventListener('focusin', event => { if (event.target instanceof HTMLVideoElement && eligible(event.target)) show(event.target); }, true);
  addEventListener('keydown', event => {
    if (event.key === 'Tab' && !event.shiftKey && video && event.target === video && button.classList.contains('on')) {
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
    resultTimer = setTimeout(() => { if (label) label.textContent = 'Download'; }, RESULT_MS);
  }
})();
