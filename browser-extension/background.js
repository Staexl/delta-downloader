// Delta Downloader extension 1.6.0. Hands downloads, videos and links to the native host "com.delta.downloader"
// (the Delta executable, registered per user by install-browser.ps1) with protocol v2:
// {v: 2, kind, url, referrer, userAgent, filename, title, size, source, cookies, format}. Reply: {ok, code, message}.
// The service worker can be stopped at any time, so anything that matters later lives in chrome.storage.
const HOST = 'com.delta.downloader';
const SETUP_HELP = 'docs\\BROWSER_SETUP.md';
const ICON = 'icons/icon-128.png';
const WEB_LINK = /^https?:\/\/[^\s"\\]+$/i;
const MAGNET_LINK = /^magnet:\?[^\s"\\]+$/i;
const MAX_URL = 4095;
const MAX_MESSAGE_BYTES = 250000;   // the host accepts 262 144
const MAX_COOKIES = 300;
const MAX_ITEMS = 50;
const MEDIA_MIN_BYTES = 200 * 1024;
const REQUEST_MEMORY_MS = 60000;
const ALT_MEMORY_MS = 4000;
const ALT_SETTLE_MS = 120;          // the Alt-click message from the page may trail the download by a few ms
const FLASH_MS = 4000;
const session = chrome.storage.session;

// ---------- small helpers

const baseName = path => String(path || '').split(/[\\/]/).pop();
const isWeb = url => typeof url === 'string' && url.length <= MAX_URL && WEB_LINK.test(url);
const isMagnet = url => typeof url === 'string' && url.length <= MAX_URL && MAGNET_LINK.test(url);
const pathOf = url => { try { return new URL(url).pathname.toLowerCase(); } catch { return ''; } };
const isHlsUrl = url => pathOf(url).endsWith('.m3u8');
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
const shortHash = text => { let h = 5381; for (let i = 0; i < text.length; i++) h = ((h * 33) ^ text.charCodeAt(i)) >>> 0; return h.toString(36); };

async function catchingOn() {
  const {catching} = await chrome.storage.local.get('catching');
  return catching !== false;
}

// What page videos and streams are saved as, chosen in the popup (Delta 2.2): 'best', a picture limit such as
// '720p', or 'mp3' for the sound alone. Plain file links are always saved as they are.
const QUALITIES = ['best', '2160p', '1440p', '1080p', '720p', '480p', '360p'];
async function formatChoice() {
  const {videoMode, videoQuality} = await chrome.storage.local.get(['videoMode', 'videoQuality']);
  return {mode: videoMode === 'mp3' ? 'mp3' : 'video', quality: QUALITIES.includes(videoQuality) ? videoQuality : 'best'};
}
async function chosenFormat() {
  const choice = await formatChoice();
  return choice.mode === 'mp3' ? 'mp3' : choice.quality;
}

// One queue for read-modify-write of the per-tab media lists.
let chain = Promise.resolve();
function queued(task) {
  const run = chain.then(task);
  chain = run.catch(() => {});
  return run;
}

// ---------- menus

function createMenus() {
  chrome.contextMenus.removeAll(() => {
    const add = props => chrome.contextMenus.create(props, () => void chrome.runtime.lastError);
    add({id: 'delta-link', title: 'Download with Delta Downloader', contexts: ['link', 'video', 'audio', 'image'],
      targetUrlPatterns: ['http://*/*', 'https://*/*']});
    // Magnet links only exist as links, so this entry is for the link context alone.
    add({id: 'delta-magnet', title: 'Download with Delta Downloader', contexts: ['link'], targetUrlPatterns: ['magnet:*']});
    add({id: 'delta-video', title: 'Download this video with Delta', contexts: ['video', 'audio'],
      documentUrlPatterns: ['http://*/*', 'https://*/*']});
    add({id: 'delta-page', title: 'Download the video on this page with Delta', contexts: ['page'],
      documentUrlPatterns: ['http://*/*', 'https://*/*']});
  });
}
chrome.runtime.onInstalled.addListener(createMenus);
chrome.runtime.onStartup.addListener(createMenus);

// ---------- talking to the host

// Turns a failed native call into a message that says what to do next.
function failureMessage(text) {
  if (/not found/i.test(text)) return 'Delta is not connected to this browser yet. Follow ' + SETUP_HELP + ' in the Delta folder.';
  if (/forbidden/i.test(text)) return 'Delta does not recognise this extension. Run install-browser.ps1 with this extension\'s ID (see ' + SETUP_HELP + ').';
  return 'Delta did not answer. Try again, or check ' + SETUP_HELP + '.';
}

function sendNative(message) {
  return new Promise(resolve => {
    const answer = response => {
      const failure = chrome.runtime.lastError;
      if (failure) return resolve({ok: false, code: 'unreachable', message: failureMessage(failure.message || '')});
      if (response && typeof response.message === 'string') return resolve(response);
      resolve({ok: false, code: 'unreachable', message: 'Delta did not answer. Try again.'});
    };
    try { chrome.runtime.sendNativeMessage(HOST, message, answer); }
    catch { answer(null); }
  });
}

// Cookies as the host wants them; anything it would reject is left out so one odd cookie cannot fail a download.
function cleanCookie(c) {
  const expires = c.session || !c.expirationDate ? 0 : Math.floor(c.expirationDate);
  const ok = typeof c.name === 'string' && c.name.length >= 1 && c.name.length <= 4096 && !/[;=\x00-\x1f\x7f]/.test(c.name)
    && typeof c.value === 'string' && c.value.length <= 8192 && !/[;\x00-\x1f\x7f]/.test(c.value)
    && /^\.?[A-Za-z0-9.-]{1,254}$/.test(c.domain || '') && typeof c.path === 'string' && c.path.startsWith('/')
    && c.path.length <= 1024 && !/[\x00-\x1f\x7f]/.test(c.path);
  if (!ok) return null;
  return {name: c.name, value: c.value, domain: c.domain, path: c.path, secure: !!c.secure, hostOnly: !!c.hostOnly, httpOnly: !!c.httpOnly, expires};
}

async function collectCookies(urls) {
  const seen = new Map();
  for (const url of new Set(urls.filter(isWeb))) {
    let list = [];
    try { list = await chrome.cookies.getAll({url}); } catch { /* an unreadable store just means no cookies */ }
    for (const c of list) {
      const key = [c.name, c.domain, c.path, c.storeId].join('\n');
      const clean = seen.has(key) ? null : cleanCookie(c);
      if (clean) seen.set(key, clean);
    }
  }
  return [...seen.values()].slice(0, MAX_COOKIES);
}

const textBytes = text => new TextEncoder().encode(text).length;

// A referrer the way browsers send one: no user name, password or #fragment (Delta refuses a request whose
// referrer carries sign-in details, which would send the download back to Chrome).
function cleanReferrer(url) {
  if (!isWeb(url)) return '';
  try {
    const parsed = new URL(url);
    parsed.username = '';
    parsed.password = '';
    parsed.hash = '';
    return isWeb(parsed.href) ? parsed.href : '';
  } catch { return ''; }
}

// fields: {url, kind, source, referrer, filename, title, size, format, cookieUrls (extra URLs whose cookies apply)}
async function buildRequest(fields) {
  const {url, kind = 'auto', source = 'menu'} = fields;
  const request = {v: 2, kind, url, source};
  if (kind !== 'torrent-file') {
    const referrer = cleanReferrer(fields.referrer);
    if (referrer) request.referrer = referrer;
    if (/^[\x20-\x7e]{1,1024}$/.test(navigator.userAgent)) request.userAgent = navigator.userAgent;
    if (isWeb(url)) request.cookies = await collectCookies([url, ...(fields.cookieUrls || [])]);
  }
  if (fields.filename) request.filename = String(fields.filename).slice(0, 255);
  if (fields.title) request.title = String(fields.title).slice(0, 300);
  if (Number.isFinite(fields.size) && fields.size >= 0) request.size = fields.size;
  // Only streams and page videos have a format; "best" is Delta's default and is left out.
  if ((kind === 'hls' || kind === 'page') && fields.format && fields.format !== 'best') request.format = fields.format;
  if (request.cookies && !request.cookies.length) delete request.cookies;
  while (request.cookies && textBytes(JSON.stringify(request)) > MAX_MESSAGE_BYTES) request.cookies.length = Math.floor(request.cookies.length / 2);
  return request;
}

// ---------- results, badge, notifications

async function activeTabId() {
  const [tab] = await chrome.tabs.query({active: true, lastFocusedWindow: true});
  return tab ? tab.id : undefined;
}

async function refreshBadge(tabId) {
  if (tabId == null) return;
  const count = (await mediaOf(tabId)).items.length;
  try {
    await chrome.action.setBadgeBackgroundColor({color: '#bcd8ff', tabId});
    await chrome.action.setBadgeTextColor({color: '#06203f', tabId});
    await chrome.action.setBadgeText({text: count ? String(count) : '', tabId});
  } catch { /* the tab is gone */ }
}

// The badge shows the media count; a send replaces it with a check or an exclamation mark for a few seconds.
async function flashBadge(ok, tabId) {
  tabId = tabId ?? await activeTabId();
  if (tabId == null) return;
  try {
    await chrome.action.setBadgeBackgroundColor({color: ok ? '#8fdcb8' : '#ffa3a3', tabId});
    await chrome.action.setBadgeTextColor({color: '#06203f', tabId});
    await chrome.action.setBadgeText({text: ok ? '✓' : '!', tabId});
  } catch { return; }
  setTimeout(() => refreshBadge(tabId), FLASH_MS);
}

function notify(message) {
  chrome.notifications.create('', {type: 'basic', iconUrl: ICON, title: 'Delta Downloader', message: String(message).slice(0, 250)}, () => void chrome.runtime.lastError);
}

// Sends one request and records the outcome. options.notifyOk: also notify on success (downloads caught in the background).
async function deliver(fields, options = {}) {
  const request = await buildRequest(fields);
  const result = await sendNative(request);
  await chrome.storage.local.set({lastResult: {ok: !!result.ok, code: result.code || '', message: result.message, name: options.name || '', time: Date.now()}});
  flashBadge(!!result.ok, options.tabId);
  if (!result.ok) notify(result.message);
  else if (options.notifyOk) notify(options.notifyOk);
  return result;
}

// ---------- downloads Chrome starts itself (catching)

chrome.webRequest.onBeforeRequest.addListener(details => {
  const writes = {};
  if (details.method !== 'GET') writes['post:' + details.url] = Date.now();
  if (details.type === 'main_frame' && details.tabId >= 0) writes['nav:' + details.tabId] = Date.now();
  if (Object.keys(writes).length) session.set(writes).then(prune, () => {});
}, {urls: ['http://*/*', 'https://*/*'], types: ['main_frame', 'sub_frame']});

let lastPrune = 0;
async function prune() {
  if (Date.now() - lastPrune < 30000) return;
  lastPrune = Date.now();
  const all = await session.get(null);
  const stale = Object.keys(all).filter(k => /^(post|nav):/.test(k) && Date.now() - all[k] > 5 * REQUEST_MEMORY_MS);
  if (stale.length) await session.remove(stale);
}

async function recentKey(key, ms) {
  const value = (await session.get(key))[key];
  return typeof value === 'number' && Date.now() - value < ms;
}

function looksLikeTorrent(item) {
  return /\.torrent$/i.test(baseName(item.filename)) || /\.torrent$/i.test(pathOf(item.finalUrl || item.url)) || /x-bittorrent/i.test(item.mime || '');
}

// Returns why Chrome should keep this download, or '' to catch it.
async function skipReason(item) {
  if (!await catchingOn()) return 'off';
  if (!isWeb(item.url)) return 'scheme';
  if (item.byExtensionId) return 'extension';
  if (item.incognito) return 'incognito';
  if (looksLikeTorrent(item)) return 'torrent';
  await sleep(ALT_SETTLE_MS);
  if (await recentKey('alt', ALT_MEMORY_MS)) return 'alt-click';
  if (await recentKey('post:' + item.url, REQUEST_MEMORY_MS) || (item.finalUrl && await recentKey('post:' + item.finalUrl, REQUEST_MEMORY_MS))) return 'post';
  return '';
}

async function captureDownload(item, release) {
  const name = baseName(item.filename) || decodeURIComponent(baseName(pathOf(item.finalUrl || item.url))) || 'file';
  try { await chrome.downloads.cancel(item.id); }
  catch { release(); return; }   // could not take it over, so Chrome keeps it
  release();
  try { await chrome.downloads.erase({id: item.id}); } catch { /* already gone */ }
  const result = await deliver({
    url: item.url, kind: 'auto', source: 'capture', filename: name, referrer: item.referrer,
    size: item.fileSize > 0 ? item.fileSize : item.totalBytes > 0 ? item.totalBytes : undefined,
    cookieUrls: item.finalUrl && item.finalUrl !== item.url ? [item.finalUrl] : []
  }, {name, notifyOk: 'Delta is downloading ' + name});
  if (result.ok) return;
  // Delta said no: let Chrome have it. The download carries our extension ID, so it is not caught again.
  try { await chrome.downloads.download({url: item.url, conflictAction: 'uniquify'}); }
  catch { notify('Chrome could not save ' + name + ' either.'); }
}

chrome.downloads.onDeterminingFilename.addListener((item, suggest) => {
  let released = false;
  const release = () => { if (!released) { released = true; try { suggest(); } catch { /* the item is already gone */ } } };
  (async () => {
    let reason;
    try { reason = await skipReason(item); } catch { reason = 'error'; }
    if (reason === 'torrent') await session.set({['torrent:' + item.id]: true}).catch(() => {});
    if (reason) return release();
    await captureDownload(item, release);
  })().catch(() => release());
  return true;   // suggest() is called later
});

// A finished .torrent: hand the local file to Delta and drop the entry (the file stays on disk).
chrome.downloads.onChanged.addListener(change => {
  if (change.state?.current === 'complete') torrentFinished(change.id).catch(() => {});
});

async function torrentFinished(id) {
  const key = 'torrent:' + id;
  if (!(await session.get(key))[key]) return;
  await session.remove(key);
  if (!await catchingOn()) return;
  const [item] = await chrome.downloads.search({id});
  if (!item || !/^[A-Za-z]:\\/.test(item.filename || '')) return;
  const result = await deliver({url: item.filename, kind: 'torrent-file', source: 'capture', filename: baseName(item.filename)},
    {name: baseName(item.filename), notifyOk: 'Delta is downloading ' + baseName(item.filename)});
  if (result.ok) await chrome.downloads.erase({id});
}

// ---------- video grabber

const SEGMENT_TYPES = /^(video\/mp2t|audio\/mp2t|video\/iso\.segment|video\/vnd\.dlna\.mpeg-tts|video\/x-mpegts)$/i;
const FRAGMENT_URL = /\.(ts|m4s|cmfv|cmfa|aac)$|\/videoplayback$|[?&](range|bytestart|sq|seg|segment)=|(seg|segment|frag|fragment|chunk)[-_]?\d+/i;
const HLS_TYPES = /^(application\/vnd\.apple\.mpegurl|application\/x-mpegurl|audio\/mpegurl|audio\/x-mpegurl)$/i;

const mediaKey = tabId => 'media:' + tabId;
async function mediaOf(tabId) {
  const entry = (await session.get(mediaKey(tabId)))[mediaKey(tabId)];
  return entry && Array.isArray(entry.items) ? entry : {items: [], ytdlp: false};
}

function headerValue(headers, name) {
  const h = (headers || []).find(x => x.name.toLowerCase() === name);
  return h && typeof h.value === 'string' ? h.value : '';
}

// What a response is, or null when it is not worth listing. ytdlp: the page streams in fragments only yt-dlp can join.
function classify(details) {
  const url = details.url;
  const mime = headerValue(details.responseHeaders, 'content-type').split(';')[0].trim().toLowerCase();
  const range = /\/(\d+)\s*$/.exec(headerValue(details.responseHeaders, 'content-range'));
  const length = Number(headerValue(details.responseHeaders, 'content-length'));
  const size = range ? Number(range[1]) : (details.statusCode === 200 && length > 0 ? length : 0);
  if (/(^|\.)googlevideo\.com$/i.test(new URL(url).hostname) && /\/videoplayback/.test(url)) return {ytdlp: true};
  if (HLS_TYPES.test(mime) || isHlsUrl(url)) return {item: {type: 'hls', mime, size: 0}};
  if (mime === 'application/dash+xml' || pathOf(url).endsWith('.mpd')) return {item: {type: 'page', mime, size: 0}};
  const media = /^(video|audio)\//.test(mime);
  if (media && (SEGMENT_TYPES.test(mime) || FRAGMENT_URL.test(url))) return {ytdlp: true};
  if (media && (!size || size >= MEDIA_MIN_BYTES)) return {item: {type: 'file', mime, size}};
  return null;
}

function labelOf(url, type) {
  let name = '';
  try { name = decodeURIComponent(baseName(new URL(url).pathname)); } catch { /* keep the fallback */ }
  return name || (type === 'hls' ? 'Stream' : type === 'page' ? 'Video manifest' : 'Video file');
}

async function noteMedia(details) {
  if (!(details.tabId >= 0) || (details.statusCode !== 200 && details.statusCode !== 206)) return;
  let found;
  try { found = classify(details); } catch { return; }
  if (!found) return;
  await queued(async () => {
    const entry = await mediaOf(details.tabId);
    if (found.ytdlp) entry.ytdlp = true;
    if (found.item) {
      const url = details.url.split('#')[0];
      const known = entry.items.find(i => i.url === url);
      if (known) known.size = Math.max(known.size || 0, found.item.size || 0);
      else entry.items.push({id: shortHash(url), url, label: labelOf(url, found.item.type), t: Date.now(), ...found.item});
      if (entry.items.length > MAX_ITEMS) entry.items.splice(0, entry.items.length - MAX_ITEMS);
    }
    await session.set({[mediaKey(details.tabId)]: entry});
  });
  await refreshBadge(details.tabId);
}

chrome.webRequest.onHeadersReceived.addListener(details => { noteMedia(details).catch(() => {}); },
  {urls: ['<all_urls>'], types: ['media', 'xmlhttprequest', 'other']}, ['responseHeaders']);

// A page navigation (a main-frame request followed by the tab loading) empties the list; earlier items go, newer ones stay.
chrome.tabs.onUpdated.addListener((tabId, change) => {
  if (change.status !== 'loading') return;
  queued(async () => {
    const nav = (await session.get('nav:' + tabId))['nav:' + tabId];
    if (typeof nav !== 'number' || Date.now() - nav > 10000) return;
    await session.remove('nav:' + tabId);
    const entry = await mediaOf(tabId);
    const items = entry.items.filter(i => i.t >= nav);
    if (items.length === entry.items.length && !entry.ytdlp) return;
    await session.set({[mediaKey(tabId)]: {items, ytdlp: false}});
  }).then(() => refreshBadge(tabId)).catch(() => {});
});
chrome.tabs.onRemoved.addListener(tabId => { session.remove([mediaKey(tabId), 'nav:' + tabId]).catch(() => {}); });

// ---------- what to send for a video

function bestMedia(entry) {
  const hls = entry.items.find(i => i.type === 'hls');
  if (hls) return hls;
  const files = entry.items.filter(i => i.type === 'file').sort((a, b) => (b.size || 0) - (a.size || 0));
  return files[0] || null;
}

async function tabInfo(tabId) {
  try { return await chrome.tabs.get(tabId); } catch { return {}; }
}

// Sends one detected item for a tab. With MP3 chosen a plain video file goes to yt-dlp as well (Delta hands a
// stream playlist to yt-dlp by itself).
async function sendItem(item, tab, source) {
  const format = await chosenFormat();
  const kind = item.type === 'hls' ? 'hls' : item.type === 'page' || format === 'mp3' ? 'page' : 'auto';
  return deliver({url: item.url, kind, source, referrer: tab.url, title: kind === 'auto' ? undefined : tab.title, size: item.size || undefined, format},
    {tabId: tab.id, name: item.label});
}

async function sendPage(tab, source) {
  if (!isWeb(tab.url)) return {ok: false, message: 'Open the page with the video first.'};
  return deliver({url: tab.url, kind: 'page', source, referrer: tab.url, title: tab.title, format: await chosenFormat()}, {tabId: tab.id, name: tab.title});
}

// YouTube and Google pages that only list videos: sending one would save something other than the video meant.
function isListing(url) {
  try {
    const {hostname, pathname} = new URL(url);
    if (/(^|\.)youtube\.com$/i.test(hostname)) return !/^\/(watch$|shorts\/|live\/|embed\/|clip\/)/.test(pathname);
    return /^(www\.)?google(\.com?)?\.[a-z]{2,3}$/i.test(hostname) && /^\/(search)?$/.test(pathname);
  } catch { return false; }
}

// The "Download this video" choice (context menu 3rd entry and the overlay): a thumbnail preview is the page it
// links to (link, from the overlay), an http(s) source is the file itself, anything else (blob:, MediaSource) is
// the best media seen on the tab, else the page through yt-dlp.
async function sendVideo({src, link, tab, source}) {
  if (isWeb(link)) {
    const format = await chosenFormat();
    const file = /\.(mp4|m4v|webm|mov|mkv|mp3|m4a|ogg|flac|wav)$/.test(pathOf(link));
    const kind = isHlsUrl(link) ? 'hls' : file && format !== 'mp3' ? 'auto' : 'page';
    // No title: the tab's belongs to the list of thumbnails, not to this video.
    return deliver({url: link, kind, source, referrer: tab.url, format}, {tabId: tab.id});
  }
  if (isListing(tab.url)) {
    const message = 'Delta could not tell which video this is. Open the video, then download it.';
    // Recorded like any other failed send, so the toolbar window can say why nothing arrived.
    await chrome.storage.local.set({lastResult: {ok: false, code: 'no-link', message, name: tab.title || '', time: Date.now()}});
    notify(message);
    flashBadge(false, tab.id);
    return {ok: false, message};
  }
  if (isWeb(src)) {
    const format = await chosenFormat();
    const kind = isHlsUrl(src) ? 'hls' : format === 'mp3' ? 'page' : 'auto';
    return deliver({url: src, kind, source, referrer: tab.url, title: kind === 'auto' ? undefined : tab.title, format}, {tabId: tab.id});
  }
  const best = bestMedia(await mediaOf(tab.id));
  return best ? sendItem(best, tab, source) : sendPage(tab, source);
}

async function handleMenuClick(info, tab) {
  tab = tab || (await tabInfo(await activeTabId()));
  const page = isWeb(info.pageUrl) ? info.pageUrl : tab.url;
  switch (info.menuItemId) {
    case 'delta-link':
    case 'delta-magnet': {
      const url = info.linkUrl || info.srcUrl;
      const kind = isWeb(url) && isHlsUrl(url) ? 'hls' : 'auto';
      return deliver({url, kind, source: 'menu', referrer: page, title: kind === 'hls' ? tab.title : undefined,
        format: kind === 'hls' ? await chosenFormat() : undefined}, {tabId: tab.id});
    }
    case 'delta-video': return sendVideo({src: info.srcUrl, tab: {...tab, url: page}, source: 'menu'});
    case 'delta-page': return sendPage({...tab, url: page}, 'menu');
  }
}
chrome.contextMenus.onClicked.addListener((info, tab) => { handleMenuClick(info, tab).catch(() => {}); });

// ---------- messages from the popup and the content script

async function status(tabId) {
  const [ping, local, entry, tab, format] = await Promise.all([
    sendNative({v: 2, action: 'ping'}), chrome.storage.local.get(['catching', 'lastResult']), mediaOf(tabId), tabInfo(tabId), formatChoice()
  ]);
  return {ping, catching: local.catching !== false, lastResult: local.lastResult || null, media: entry, tab: {id: tab.id, url: tab.url, title: tab.title}, format};
}

async function handleMessage(message, sender) {
  const tabId = message.tabId ?? sender.tab?.id;
  switch (message.action) {
    case 'download': {
      const url = typeof message.url === 'string' ? message.url.trim() : '';
      if (!isWeb(url) && !isMagnet(url)) return {ok: false, message: 'Paste one HTTP, HTTPS or magnet link.'};
      const kind = isWeb(url) && isHlsUrl(url) ? 'hls' : 'auto';
      return deliver({url, kind, source: 'popup', format: kind === 'hls' ? await chosenFormat() : undefined});
    }
    case 'status': return status(tabId);
    case 'send-media': {
      const item = (await mediaOf(tabId)).items.find(i => i.id === message.id);
      return item ? sendItem(item, await tabInfo(tabId), 'media') : {ok: false, message: 'That video is no longer on the page.'};
    }
    case 'send-page': return sendPage(await tabInfo(tabId), 'popup');
    case 'alt': await session.set({alt: Date.now()}); return {ok: true};
    case 'magnet': {
      const url = message.url;
      if (!isMagnet(url)) return {ok: false, message: 'Delta can\'t use this link.'};
      const result = await deliver({url, source: 'magnet-click'}, {tabId});
      // Delta did not take it: open the magnet the usual way so nothing is lost.
      if (!result.ok && tabId != null) chrome.tabs.update(tabId, {url}).catch(() => {});
      return result;
    }
    case 'overlay': return sendVideo({src: message.src, link: message.link, tab:{...(await tabInfo(tabId)), id: tabId}, source: 'overlay'});
  }
  return {ok: false, message: 'Unknown request.'};
}

chrome.runtime.onMessage.addListener((message, sender, respond) => {
  if (sender.id !== chrome.runtime.id || !message || typeof message.action !== 'string') return false;
  handleMessage(message, sender).then(respond, () => respond({ok: false, message: 'Delta did not answer. Try again.'}));
  return true;
});
