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
  const SIZE = 32, MARGIN = 12, DRAG_AFTER = 5;   // the triangle's square, its gap to the video's edge, and a click's tolerance
  let host = null, pill = null, button = null, more = null, menu = null, label = null, video = null, hideTimer = 0, resultTimer = 0, pointer = null, framePending = false;
  let drag = null, justDragged = false, anchor = {x: 0, y: 0};

  // The pill says what it saves and lets you change it: the same choice as the popup (a picture size, or MP3 for the sound alone).
  const QUALITIES = ['best', '2160p', '1440p', '1080p', '720p', '480p', '360p'];
  const CHOICES = [['mp3', 'MP3 audio', 'sound only'], ['best', 'Best quality', ''], ['2160p', '2160p', '4K'], ['1440p', '1440p', '2K'], ['1080p', '1080p', 'Full HD'],
    ['720p', '720p', 'HD'], ['480p', '480p', ''], ['360p', '360p', '']];
  // The app's four themes.
  const LOOKS = [['midnight', 'Midnight'], ['caramella', 'Caramella'], ['grid', 'Grid'], ['ocean', 'Ocean Drive']];
  let mp3 = false, quality = 'best';
  // Where the pill sits (fractions of the room inside the video: 1,0 is the top right corner), its theme and whether only the triangle shows.
  let theme = 'midnight', compact = false, spot = {x: 1, y: 0};

  const clamp = (value, low, high) => Math.min(Math.max(value, low), high);
  const picked = () => mp3 ? 'mp3' : quality;
  const idleLabel = () => mp3 ? 'Download MP3' : quality === 'best' ? 'Download' : 'Download ' + quality;
  const idleName = () => mp3 ? 'Save the sound of this video as MP3 with Delta' : quality === 'best' ? 'Download this video with Delta' : 'Download this video with Delta, up to ' + quality;
  const check = (item, on) => { item.setAttribute('aria-checked', String(on)); item.classList.toggle('on', on); };

  function applyChoice(values) {
    mp3 = values.videoMode === 'mp3';
    quality = QUALITIES.includes(values.videoQuality) ? values.videoQuality : 'best';
    if (label && /^Download/.test(label.textContent)) label.textContent = idleLabel();
    if (button) button.setAttribute('aria-label', idleName());
    if (menu) for (const item of menu.querySelectorAll('[data-value]')) check(item, item.dataset.value === picked());
  }

  function applyLook() {
    if (!pill) return;
    pill.dataset.theme = theme;
    pill.classList.toggle('compact', compact);
    for (const item of menu.querySelectorAll('[data-look]')) check(item, item.dataset.look === theme);
    check(menu.querySelector('[data-act="compact"]'), compact);
    place();
  }

  function readLook(values) {
    if ('pillTheme' in values) theme = LOOKS.some(([name]) => name === values.pillTheme) ? values.pillTheme : 'midnight';
    if ('pillCompact' in values) compact = values.pillCompact === true;
    if ('pillSpot' in values) {
      const at = values.pillSpot;
      spot = at && Number.isFinite(at.x) && Number.isFinite(at.y) ? {x: clamp(at.x, 0, 1), y: clamp(at.y, 0, 1)} : {x: 1, y: 0};
    }
    applyLook();
  }

  function save(values) {
    try { chrome.storage.local.set(values).catch(() => {}); } catch { /* reloaded */ }
  }

  try {
    chrome.storage.local.get(['videoMode', 'videoQuality', 'pillTheme', 'pillCompact', 'pillSpot']).then(values => { applyChoice(values); readLook(values); }, () => {});
    chrome.storage.onChanged.addListener((changes, area) => {
      if (area !== 'local') return;
      if (changes.videoMode || changes.videoQuality) {
        applyChoice({videoMode: changes.videoMode ? changes.videoMode.newValue : mp3 ? 'mp3' : 'video', videoQuality: changes.videoQuality ? changes.videoQuality.newValue : quality});
      }
      const look = {};
      for (const key of ['pillTheme', 'pillCompact', 'pillSpot']) if (changes[key]) look[key] = changes[key].newValue;
      if (Object.keys(look).length) readLook(look);
    });
  } catch { /* the extension was reloaded; this page needs a refresh */ }

  function choose(value) {
    const values = value === 'mp3' ? {videoMode: 'mp3', videoQuality: quality} : {videoMode: 'video', videoQuality: value};
    applyChoice(values);
    save(values);
  }

  const STYLE = `
    :host { all: initial; }
    .pill { --bg: #bcd8ff; --fg: #06203f; --edge: rgba(255,255,255,.55); --hover: rgba(255,255,255,.45); --rule: rgba(6,32,63,.25); --mark-bg: #06203f; --mark-fg: #bcd8ff;
      --panel: #0b1d36; --ink: #e4eefc; --soft: #8fb3e6; --pick: #bcd8ff; --row: #12335c; --line: rgba(188,216,255,.28); --round: 999px;
      position: fixed; z-index: 2147483647; display: none; align-items: stretch; border-radius: var(--round); background: var(--bg); color: var(--fg);
      border: 1px solid var(--edge); font: 600 13px/1 'Segoe UI', system-ui, sans-serif; letter-spacing: .01em; pointer-events: auto;
      box-shadow: 0 2px 12px rgba(0,0,0,.5); user-select: none; touch-action: none; }
    .pill.on { display: flex; animation: arrive .28s cubic-bezier(.22,1,.36,1); }

    button { all: initial; box-sizing: border-box; display: flex; align-items: center; cursor: pointer; color: inherit; font: inherit; letter-spacing: inherit; position: relative; z-index: 1; }
    button:focus-visible { outline: 2px solid #fff; outline-offset: 2px; box-shadow: 0 0 0 4px #06203f; }
    .go { padding: 6px 8px 6px 6px; min-height: 30px; border-radius: var(--round) 0 0 var(--round); }
    .more { justify-content: center; width: 28px; overflow: hidden; border-radius: 0 var(--round) var(--round) 0; box-shadow: inset 1px 0 0 var(--rule); font-size: 10px;
      transition: width .22s cubic-bezier(.22,1,.36,1), opacity .18s; }
    .go:hover, .more:hover { background: var(--hover); }
    .mark { display: grid; place-items: center; flex: none; width: 18px; height: 18px; border-radius: 6px; background: var(--mark-bg); color: var(--mark-fg); }
    .mark svg { width: 14px; height: 14px; overflow: visible; }
    .label { display: block; white-space: nowrap; overflow: hidden; max-width: 150px; margin: 0 0 0 7px; line-height: 18px;
      transition: max-width .24s cubic-bezier(.22,1,.36,1), margin .24s cubic-bezier(.22,1,.36,1), opacity .18s; }

    /* only the triangle, until the pointer or the keyboard reaches it */
    .pill.compact:not(:hover):not(.open):not(.busy):not(:has(:focus-visible)) .label, .pill.compact.dragging .label { max-width: 0; margin: 0; opacity: 0; }
    .pill.compact:not(:hover):not(.open):not(.busy):not(:has(:focus-visible)) .more, .pill.compact.dragging .more { width: 0; opacity: 0; }
    .pill.compact .go { padding: 6px; border-radius: var(--round); }
    .pill.compact:hover .go, .pill.compact.open .go, .pill.compact.busy .go { border-radius: var(--round) 0 0 var(--round); }
    .pill.compact.flip, .pill.compact.flip .go { flex-direction: row-reverse; }
    .pill.compact.flip .label { margin: 0 7px 0 0; }
    .pill.compact.flip:hover .go, .pill.compact.flip.open .go, .pill.compact.flip.busy .go { border-radius: 0 var(--round) var(--round) 0; }
    .pill.compact.flip .more { border-radius: var(--round) 0 0 var(--round); box-shadow: inset -1px 0 0 var(--rule); }
    .pill.dragging, .pill.dragging button { cursor: grabbing; }

    /* moving decoration, kept inside the pill */
    .fx { position: absolute; inset: 0; overflow: hidden; border-radius: inherit; pointer-events: none; }
    .fx i { position: absolute; display: none; }

    /* Midnight: champagne data packets run along the bottom edge */
    .pill[data-theme="midnight"] .fx i { display: block; bottom: 1px; left: -18px; width: 14px; height: 2px; border-radius: 2px; background: #a8741f; animation: run 2.1s linear infinite; }
    .pill[data-theme="midnight"] .fx i:nth-child(2) { animation-delay: .7s; }
    .pill[data-theme="midnight"] .fx i:nth-child(3) { animation-delay: 1.4s; }
    .pill[data-theme="midnight"] .mark svg .core { animation: glint 2.1s ease-in-out infinite; transform-origin: 12px 15px; }

    /* Caramella: candy pink, the triangle dances to the beat and sparkles blink */
    .pill[data-theme="caramella"] { --bg: linear-gradient(180deg, #fff0fb, #ffc4ee); --fg: #351149; --edge: #351149; --hover: rgba(255,255,255,.55); --rule: rgba(53,17,73,.35);
      --mark-bg: #e0189a; --mark-fg: #fff; --panel: #ffe9f8; --ink: #351149; --soft: #8a4a9e; --pick: #e0189a; --row: #ffd0f0; --line: #351149; border-width: 2px; }
    .pill[data-theme="caramella"] .go { min-height: 28px; padding-top: 5px; padding-bottom: 5px; }
    .pill[data-theme="caramella"] .mark { border-radius: 50%; animation: dance .37s ease-in-out infinite alternate; }
    .pill[data-theme="caramella"] .fx i { display: block; width: 7px; height: 7px; background: #fff; clip-path: polygon(50% 0, 62% 38%, 100% 50%, 62% 62%, 50% 100%, 38% 62%, 0 50%, 38% 38%); animation: twinkle 1.1s ease-in-out infinite; }
    .pill[data-theme="caramella"] .fx i:nth-child(1) { left: 22%; top: 1px; }
    .pill[data-theme="caramella"] .fx i:nth-child(2) { left: 58%; bottom: 1px; animation-delay: .37s; background: #62d9b4; }
    .pill[data-theme="caramella"] .fx i:nth-child(3) { left: 84%; top: 3px; animation-delay: .74s; }
    .pill[data-theme="caramella"].on { animation: pop .36s cubic-bezier(.34,1.4,.64,1); }

    /* Grid: white construction paper, square corners, an orange cell stepping along the base line */
    .pill[data-theme="grid"] { --bg: #fff; --fg: #0b0b0c; --edge: #0b0b0c; --hover: rgba(31,75,255,.12); --rule: #1f4bff; --mark-bg: #0b0b0c; --mark-fg: #fff;
      --panel: #fff; --ink: #0b0b0c; --soft: #4d4d55; --pick: #1f4bff; --row: #e8edff; --line: #0b0b0c; --round: 0px; }
    .pill[data-theme="grid"] .mark { border-radius: 0; }
    .pill[data-theme="grid"] .fx { background: repeating-linear-gradient(90deg, rgba(31,75,255,.16) 0 1px, transparent 1px 8px), repeating-linear-gradient(0deg, rgba(31,75,255,.16) 0 1px, transparent 1px 8px); }
    .pill[data-theme="grid"] .fx i:nth-child(1) { display: block; bottom: 0; left: 0; width: 8px; height: 4px; background: #ff4a1c; animation: step 2s steps(14, jump-none) infinite; }
    .pill[data-theme="grid"] .mark svg .core { fill: #ff4a1c; animation: blink 1s steps(2, jump-none) infinite; }
    .pill[data-theme="grid"].on { animation: wipe .3s steps(6, end); }

    /* Ocean Drive: neon at dusk, a humming tube and car lights passing underneath */
    .pill[data-theme="ocean"] { --bg: linear-gradient(180deg, #2c1b38, #18111d); --fg: #fbeef6; --edge: #ff5fa8; --hover: rgba(94,242,228,.16); --rule: rgba(255,95,168,.55);
      --mark-bg: #18111d; --mark-fg: #5ef2e4; --panel: #20172a; --ink: #fbeef6; --soft: #c7a9c0; --pick: #5ef2e4; --row: #35223f; --line: rgba(255,95,168,.6); animation: hum 1.6s ease-in-out infinite alternate; }
    .pill[data-theme="ocean"] .label { text-shadow: 0 0 7px rgba(255,95,168,.9); }
    .pill[data-theme="ocean"] .mark svg { filter: drop-shadow(0 0 3px #5ef2e4); }
    .pill[data-theme="ocean"] .fx i:nth-child(-n+2) { display: block; bottom: 1px; left: -30px; width: 26px; height: 2px; background: linear-gradient(90deg, transparent, #fff3c4); animation: run 1.9s linear infinite; }
    .pill[data-theme="ocean"] .fx i:nth-child(2) { bottom: 3px; left: auto; right: -30px; background: linear-gradient(270deg, transparent, #ff3d6e); animation: back 2.7s linear infinite; }
    .pill[data-theme="ocean"].on { animation: ignite .55s linear, hum 1.6s .55s ease-in-out infinite alternate; }

    /* sending, sent and not sent */
    .pill.sending .mark { animation: spin .8s linear infinite; }
    .pill.sent .mark { animation: pop .4s cubic-bezier(.34,1.4,.64,1); }
    .pill.sent::after { content: ''; position: absolute; inset: -2px; border-radius: inherit; border: 2px solid var(--pick); pointer-events: none; animation: ring .7s ease-out forwards; }
    .pill.on.failed { animation: shake .4s ease-in-out; }

    .menu { position: absolute; right: 0; top: calc(100% + 6px); display: none; box-sizing: border-box; width: 204px; padding: 5px; overflow-y: auto; border-radius: min(14px, var(--round));
      background: var(--panel); color: var(--ink); border: 1px solid var(--line); box-shadow: 0 6px 24px rgba(0,0,0,.55); z-index: 2; cursor: default; }
    .pill:not(.flip) .menu { right: auto; left: 0; }
    .menu.open { display: block; animation: drop .18s cubic-bezier(.22,1,.36,1); }
    .menu button { width: 100%; padding: 7px 10px; border-radius: min(9px, var(--round)); gap: 8px; font-weight: 500; }
    .menu button i { font-style: normal; margin-left: auto; color: var(--soft); font-size: 11px; }
    .menu [data-value]::before, .menu [data-act="compact"]::before { content: ''; width: 8px; height: 8px; border-radius: min(50%, var(--round)); border: 1.5px solid var(--soft); box-sizing: border-box; }
    .menu [data-value].on::before, .menu [data-act="compact"].on::before { background: var(--pick); border-color: var(--pick); }
    .menu [data-act="reset"]::before { content: ''; width: 8px; }
    .menu button.on { font-weight: 700; }
    .menu button:hover, .menu button:focus-visible { background: var(--row); outline: none; box-shadow: none; }
    .menu button:focus-visible { box-shadow: inset 0 0 0 2px var(--pick); }
    .menu hr { all: initial; display: block; height: 1px; margin: 4px 6px; background: var(--line); opacity: .5; }
    .looks { display: grid; grid-template-columns: repeat(4, 1fr); gap: 4px; padding: 1px 3px; }
    .looks button { justify-content: center; padding: 5px 0; }
    .looks span { width: 30px; height: 20px; border-radius: 6px; box-shadow: inset 0 0 0 1px rgba(128,128,140,.65); }
    .looks .on span { box-shadow: 0 0 0 2px var(--panel), 0 0 0 4px var(--pick); }
    .looks [data-look="midnight"] span { background: linear-gradient(135deg, #071426 55%, #bcd8ff 55%); }
    .looks [data-look="caramella"] span { background: linear-gradient(135deg, #ffd6f3 55%, #e0189a 55%); }
    .looks [data-look="grid"] span { border-radius: 0; background: linear-gradient(135deg, #fff 55%, #ff4a1c 55%); }
    .looks [data-look="ocean"] span { background: linear-gradient(135deg, #2c1b38 40%, #ff5fa8 40% 68%, #5ef2e4 68%); }
    .hint { display: block; padding: 5px 10px 3px; color: var(--soft); font-weight: 400; font-size: 11px; line-height: 14px; }

    @keyframes arrive { from { opacity: 0; transform: translateY(-5px); } }
    @keyframes run { to { left: calc(100% + 18px); } }
    @keyframes back { to { right: calc(100% + 30px); } }
    @keyframes glint { 0%, 70%, 100% { transform: scale(1); opacity: 1; } 82% { transform: scale(1.25); opacity: .65; } }
    @keyframes dance { from { transform: translateY(-1.5px) rotate(-9deg); } to { transform: translateY(1px) rotate(9deg); } }
    @keyframes twinkle { 0%, 100% { opacity: 0; transform: scale(.4); } 50% { opacity: 1; transform: scale(1) rotate(45deg); } }
    @keyframes pop { from { opacity: .2; transform: scale(.7); } }
    @keyframes step { from { left: 0; } to { left: calc(100% - 8px); } }
    @keyframes blink { from { opacity: 1; } to { opacity: .25; } }
    @keyframes wipe { from { clip-path: inset(0 100% 0 0); } to { clip-path: inset(0 0 0 0); } }
    @keyframes hum { from { box-shadow: 0 0 4px #ff5fa8, 0 0 10px rgba(255,95,168,.45), 0 2px 12px rgba(0,0,0,.5); } to { box-shadow: 0 0 7px #ff5fa8, 0 0 20px rgba(255,95,168,.7), 0 2px 12px rgba(0,0,0,.5); } }
    @keyframes ignite { 0% { opacity: 0; } 15% { opacity: 1; } 25% { opacity: .2; } 45% { opacity: 1; } 55% { opacity: .45; } 70%, 100% { opacity: 1; } }
    @keyframes spin { to { transform: rotate(360deg); } }
    @keyframes ring { to { inset: -11px; opacity: 0; } }
    @keyframes shake { 20%, 60% { transform: translateX(-5px); } 40%, 80% { transform: translateX(5px); } }
    @keyframes drop { from { opacity: 0; transform: translateY(-4px); } }
    @media (prefers-reduced-motion: reduce) { .pill, .pill *, .pill::after { animation: none !important; transition: none !important; } .pill .fx i { display: none !important; } }
  `;

  // Delta's mark: the outlined triangle with a solid one inside.
  function triangle() {
    const ns = 'http://www.w3.org/2000/svg';
    const svg = document.createElementNS(ns, 'svg');
    svg.setAttribute('viewBox', '0 0 24 24');
    svg.setAttribute('aria-hidden', 'true');
    const outline = document.createElementNS(ns, 'path');
    outline.setAttribute('d', 'M12 2.8 22.2 21H1.8z');
    outline.setAttribute('fill', 'none');
    outline.setAttribute('stroke', 'currentColor');
    outline.setAttribute('stroke-width', '2.2');
    outline.setAttribute('stroke-linejoin', 'round');
    const core = document.createElementNS(ns, 'path');
    core.setAttribute('d', 'M12 10.4 16.4 18H7.6z');
    core.setAttribute('fill', 'currentColor');
    core.setAttribute('class', 'core');
    svg.append(outline, core);
    return svg;
  }

  const element = (tag, className, text) => {
    const node = document.createElement(tag);
    if (className) node.className = className;
    if (text) node.textContent = text;
    if (tag === 'button') node.type = 'button';
    return node;
  };

  function buildMenu() {
    const list = element('div', 'menu');
    list.setAttribute('role', 'menu');
    list.setAttribute('aria-label', 'Save as, and the look of this button');
    for (const [value, name, note] of CHOICES) {
      const item = element('button');
      item.dataset.value = value;
      item.setAttribute('role', 'menuitemradio');
      item.append(document.createTextNode(name));
      if (note) item.append(element('i', '', note));
      list.append(item);
      if (value === 'mp3') list.append(element('hr'));
    }
    const looks = element('div', 'looks');
    looks.setAttribute('role', 'group');
    looks.setAttribute('aria-label', 'Theme');
    for (const [name, title] of LOOKS) {
      const item = element('button');
      item.dataset.look = name;
      item.title = title;
      item.setAttribute('role', 'menuitemradio');
      item.setAttribute('aria-label', title + ' theme');
      item.append(element('span'));
      looks.append(item);
    }
    const small = element('button', '', 'Triangle only');
    small.dataset.act = 'compact';
    small.setAttribute('role', 'menuitemcheckbox');
    const reset = element('button', '', 'Back to the corner');
    reset.dataset.act = 'reset';
    reset.setAttribute('role', 'menuitem');
    list.append(element('hr'), looks, element('hr'), small, reset, element('span', 'hint', 'Drag the button to move it.'));
    return list;
  }

  function ensureOverlay() {
    if (host) return;
    host = document.createElement('div');
    host.style.cssText = 'all:initial;position:fixed;left:0;top:0;width:0;height:0;pointer-events:none;z-index:2147483647';
    const root = host.attachShadow({mode: 'closed'});
    const style = document.createElement('style');
    style.textContent = STYLE;
    pill = element('div', 'pill');
    const fx = element('span', 'fx');
    fx.setAttribute('aria-hidden', 'true');
    fx.append(element('i'), element('i'), element('i'));
    button = element('button', 'go');
    const mark = element('span', 'mark');
    mark.append(triangle());
    label = element('span', 'label', idleLabel());
    button.append(mark, label);
    more = element('button', 'more', '▾');
    more.setAttribute('aria-label', 'Choose MP3 or a video size, and the look of this button');
    more.setAttribute('aria-haspopup', 'menu');
    more.setAttribute('aria-expanded', 'false');
    menu = buildMenu();
    pill.append(fx, button, more, menu);
    root.append(style, pill);
    applyChoice({videoMode: mp3 ? 'mp3' : 'video', videoQuality: quality});

    // The click that ends a drag is not a click.
    pill.addEventListener('click', event => { if (justDragged) { event.preventDefault(); event.stopImmediatePropagation(); } }, true);
    pill.addEventListener('pointerdown', event => {
      if (event.button !== 0 || menu.contains(event.target)) return;
      event.preventDefault();   // no text selection on the page while dragging
      drag = {id: event.pointerId, x: event.clientX, y: event.clientY, from: {...anchor}, moved: false};
    });
    button.addEventListener('click', onPillClick);
    // event.detail is 0 for Enter and Space: only the keyboard moves focus, so a mouse user's triangle folds away again.
    more.addEventListener('click', event => { event.preventDefault(); event.stopPropagation(); const keys = event.detail === 0; menu.classList.contains('open') ? closeMenu(keys) : openMenu(keys); });
    more.addEventListener('keydown', event => { if (event.key === 'ArrowDown') { event.preventDefault(); openMenu(true); } });
    menu.addEventListener('click', event => {
      const item = event.target.closest && event.target.closest('button');
      event.stopPropagation();
      if (!item) return;
      event.preventDefault();
      const keys = event.detail === 0;
      if (item.dataset.value) { choose(item.dataset.value); closeMenu(keys); }
      else if (item.dataset.look) { theme = item.dataset.look; applyLook(); save({pillTheme: theme}); }   // stays open, to try the next one
      else if (item.dataset.act === 'compact') { compact = !compact; applyLook(); save({pillCompact: compact}); closeMenu(false); item.blur(); }
      else { spot = {x: 1, y: 0}; place(); save({pillSpot: spot}); closeMenu(keys); }
    });
    menu.addEventListener('keydown', event => {
      const items = [...menu.querySelectorAll('button')], at = items.indexOf(root.activeElement);
      if (event.key === 'ArrowDown' || event.key === 'ArrowRight') { event.preventDefault(); items[(at + 1) % items.length].focus(); }
      else if (event.key === 'ArrowUp' || event.key === 'ArrowLeft') { event.preventDefault(); items[(at - 1 + items.length) % items.length].focus(); }
      else if (event.key === 'Escape') { event.preventDefault(); event.stopPropagation(); closeMenu(true); }
    });
    pill.addEventListener('keydown', event => { if (event.key === 'Escape') hide(); });
    pill.addEventListener('mouseenter', () => clearTimeout(hideTimer));
    (document.documentElement || document).appendChild(host);
    applyLook();
  }

  function openMenu(focus) {
    if (!menu) return;
    pill.classList.add('open');
    menu.classList.add('open');
    more.setAttribute('aria-expanded', 'true');
    menu.style.maxHeight = '';
    const box = pill.getBoundingClientRect();
    const below = innerHeight - box.bottom - 12, above = box.top - 12, wanted = menu.scrollHeight + 2;
    const up = wanted > below && above > below;
    menu.style.top = up ? 'auto' : '';
    menu.style.bottom = up ? 'calc(100% + 6px)' : '';
    menu.style.maxHeight = Math.max(Math.floor(up ? above : below), 120) + 'px';
    if (focus) (menu.querySelector('[data-value].on') || menu.querySelector('button')).focus({preventScroll: true});
  }

  function closeMenu(refocus) {
    if (!menu || !menu.classList.contains('open')) return;
    menu.classList.remove('open');
    pill.classList.remove('open');
    more.setAttribute('aria-expanded', 'false');
    if (refocus) more.focus();
  }
  addEventListener('click', event => { if (menu && menu.classList.contains('open') && event.target !== host) closeMenu(false); }, true);

  // ---- dragging: the spot is kept relative to the video, so it holds for every video and size
  const room = box => ({x: Math.max(box.width - SIZE - 2 * MARGIN, 1), y: Math.max(box.height - SIZE - 2 * MARGIN, 1)});
  addEventListener('pointermove', event => {
    if (!drag || event.pointerId !== drag.id || !video) return;
    const dx = event.clientX - drag.x, dy = event.clientY - drag.y;
    if (!drag.moved) {
      if (Math.hypot(dx, dy) < DRAG_AFTER) return;
      drag.moved = true;
      closeMenu(false);
      pill.classList.add('dragging');
      try { pill.setPointerCapture(drag.id); } catch { /* the pointer is already gone */ }
    }
    const box = video.getBoundingClientRect(), space = room(box);
    spot = {x: clamp((drag.from.x + dx - box.left - MARGIN) / space.x, 0, 1), y: clamp((drag.from.y + dy - box.top - MARGIN) / space.y, 0, 1)};
    place();
  }, true);
  function endDrag(event) {
    if (!drag || event.pointerId !== drag.id) return;
    if (drag.moved) {
      pill.classList.remove('dragging');
      save({pillSpot: spot});
      justDragged = true;
      setTimeout(() => { justDragged = false; }, 0);
    }
    drag = null;
  }
  addEventListener('pointerup', endDrag, true);
  addEventListener('pointercancel', endDrag, true);

  function eligible(candidate) {
    if (!candidate || !candidate.isConnected || document.fullscreenElement) return false;
    const box = candidate.getBoundingClientRect();
    return box.width >= MIN_WIDTH && box.height >= MIN_HEIGHT && box.bottom > 0 && box.right > 0 && box.top < innerHeight && box.left < innerWidth;
  }

  // The triangle's square goes to the saved spot. In the right half the pill grows leftwards from it, in the left half rightwards.
  function place() {
    if (!video || !pill) return;
    const box = video.getBoundingClientRect(), space = room(box), across = document.documentElement.clientWidth || innerWidth;
    const x = clamp(box.left + MARGIN + spot.x * space.x, 4, across - SIZE - 4);
    const y = clamp(box.top + MARGIN + spot.y * space.y, 4, innerHeight - SIZE - 8);
    anchor = {x, y};
    const rightHalf = spot.x > .5;
    pill.classList.toggle('flip', rightHalf);
    pill.style.left = rightHalf ? 'auto' : x + 'px';
    pill.style.right = rightHalf ? across - x - SIZE + 'px' : 'auto';
    pill.style.top = y + 'px';
  }

  // ---- which video is meant: a hover preview (YouTube, Google and most thumbnail grids) is not the video itself,
  // so the page it leads to is what gets sent
  const GOOGLE = /(^|\.)google(\.com?)?\.[a-z]{2,3}$/i;
  const LINK_DEPTH = 15, COVERS = .6;
  let linked = '';   // taken while the pointer is on the preview: pages drop the preview once it moves to the pill

  function otherPage(address) {
    try {
      let url = new URL(address, location.href);
      if (GOOGLE.test(url.hostname) && url.pathname === '/url') url = new URL(url.searchParams.get('url') || url.searchParams.get('q'));
      if (!/^https?:$/.test(url.protocol) || /\.(avif|gif|jpe?g|png|svg|webp)$/i.test(url.pathname)) return '';
      return url.href.split('#')[0] === location.href.split('#')[0] ? '' : url.href;
    } catch { return ''; }
  }

  function linkOf(media) {
    if (media.controls) return '';   // a player you can operate, not a thumbnail
    const google = GOOGLE.test(location.hostname);
    for (let node = media, depth = 0; node && depth < LINK_DEPTH; node = node.parentElement || node.getRootNode().host, depth++) {
      // Google keeps a result's address on a wrapper of the preview, not in a link around it.
      const named = google && (node.getAttribute('data-curl') || node.getAttribute('data-surl'));
      if (named) return otherPage(named);
      if (node.tagName === 'A' && node.hasAttribute('href')) return otherPage(node.href);
    }
    // Elsewhere a silent preview may only be laid over the thumbnail's link.
    if (!media.muted) return '';
    const box = media.getBoundingClientRect();
    for (const node of document.elementsFromPoint(box.left + box.width / 2, box.top + box.height / 2)) {
      const link = node.closest('a[href]');
      if (!link || typeof link.href !== 'string') continue;
      const over = node.getBoundingClientRect();
      const shared = Math.max(Math.min(over.right, box.right) - Math.max(over.left, box.left), 0) * Math.max(Math.min(over.bottom, box.bottom) - Math.max(over.top, box.top), 0);
      if (shared >= COVERS * box.width * box.height) return otherPage(link.href);
    }
    return '';
  }

  function show(target) {
    if (!eligible(target)) return hide();
    ensureOverlay();
    clearTimeout(hideTimer);
    linked = linkOf(target);
    video = target;
    pill.classList.add('on');
    place();
  }

  function hide() {
    clearTimeout(hideTimer);
    video = null;
    drag = null;
    closeMenu(false);
    if (pill) pill.classList.remove('on', 'dragging');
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
      if (!pointer || drag) return;
      if (host && pointer.target === host) return;   // over the pill itself
      const found = videoUnder(pointer);
      if (found && eligible(found)) show(found);
      else if (video) { clearTimeout(hideTimer); hideTimer = setTimeout(() => { if (!drag && !host.matches(':hover') && !(menu && menu.classList.contains('open'))) hide(); }, HIDE_DELAY_MS); }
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

  // The pill's state while a video is on its way: kept open in triangle-only mode so the answer is readable.
  function state(name, text) {
    pill.classList.remove('sending', 'sent', 'failed', 'busy');
    if (name) pill.classList.add(name, 'busy');
    label.textContent = text;
  }

  async function onPillClick(event) {
    event.preventDefault();
    event.stopPropagation();
    if (!video) return;
    clearTimeout(resultTimer);
    state('sending', 'Sending…');
    const result = await send({action: 'overlay', link: linked, src: video.currentSrc || video.src || ''});
    const ok = result && result.ok;
    // A tab left open while the extension was reloaded can no longer reach it: say what fixes that.
    state(ok ? 'sent' : 'failed', ok ? 'Sent' : chrome.runtime?.id ? 'Not sent' : 'Refresh page');
    resultTimer = setTimeout(() => state('', idleLabel()), RESULT_MS);
  }
})();
