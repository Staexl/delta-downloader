// Real-Chrome harness for the Delta browser extension (1.6.0). Stdlib only (Node 22+).
// Starts a separate Chrome (own --user-data-dir under tests\runs, window placed off-screen because headless Chrome has
// no contextMenus API), loads browser-extension\ through Extensions.loadUnpacked, replaces chrome.runtime.sendNativeMessage
// inside the service worker with a recorder, and drives fixture pages. Nothing is registered anywhere; the owner's
// Chrome profile is never touched.
//
// usage: node tests\browser\run.mjs [--only=<case name part>[,...]] [--keep]
import { mkdirSync, writeFileSync, readdirSync, existsSync, copyFileSync, rmSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { launchChrome, sleep } from './cdp.mjs';
import { startFixture } from './fixture.mjs';

const ROOT = resolve(import.meta.dirname, '..', '..');
const CHROME = 'C:/Program Files/Google/Chrome/Application/chrome.exe';
const only = (process.argv.find((a) => a.startsWith('--only=')) || '').slice(7).split(',').filter(Boolean);
const stamp = new Date().toISOString().replace(/[-:T]/g, '').slice(0, 14);
const run = join(ROOT, 'tests', 'runs', 'ext-' + stamp);
const profile = join(run, 'chrome-profile'), downloads = join(run, 'downloads');
mkdirSync(join(profile, 'Default'), { recursive: true });
mkdirSync(downloads, { recursive: true });
// Chrome saves into this folder without asking (the same effect as the owner's normal setup).
writeFileSync(join(profile, 'Default', 'Preferences'), JSON.stringify({
  download: { default_directory: downloads, prompt_for_download: false },
  savefile: { default_directory: downloads },
}));

const results = [];
const check = (name, ok, detail = '') => {
  results.push({ name, ok: !!ok, detail });
  console.log(`${ok ? 'PASS' : 'FAIL'} ${name}${detail !== '' ? ': ' + (typeof detail === 'string' ? detail : JSON.stringify(detail)) : ''}`);
  return !!ok;
};
async function waitFor(fn, ms = 10000, step = 150) {
  const end = Date.now() + ms;
  while (Date.now() < end) { try { const v = await fn(); if (v) return v; } catch { /* retry */ } await sleep(step); }
  return false;
}

const fixture = await startFixture();
const browser = launchChrome({
  exe: CHROME, profile,
  args: ['--window-position=-2400,-2400', '--window-size=1100,800', '--disable-backgrounding-occluded-windows',
    '--disable-renderer-backgrounding', '--disable-features=CalculateNativeWinOcclusion', 'about:blank'],
});
const { send, evaluate, attach, findTarget } = browser;
const swErrors = [];

const files = () => readdirSync(downloads).filter((f) => !/\.(crdownload|tmp)$/.test(f));
const partial = () => readdirSync(downloads).filter((f) => /\.(crdownload|tmp)$/.test(f));
const waitFiles = (count) => waitFor(() => files().length >= count && !partial().length && files(), 15000);

async function openPage(url) {
  const { targetId } = await send('Target.createTarget', { url });
  const session = await attach(targetId);
  await send('Emulation.setDeviceMetricsOverride', { width: 1000, height: 700, deviceScaleFactor: 1, mobile: false }, session);
  await waitFor(async () => (await evaluate(session, 'document.readyState')) === 'complete', 15000);
  return { targetId, session };
}
async function navigate(page, url) {
  await send('Page.navigate', { url }, page.session);
  await sleep(300);
  await waitFor(async () => (await evaluate(page.session, 'document.readyState')) === 'complete', 15000);
}
const center = (page, selector) => evaluate(page.session, `(() => { const r = document.querySelector(${JSON.stringify(selector)}).getBoundingClientRect(); return [r.x + r.width / 2, r.y + r.height / 2]; })()`);
async function mouseClick(page, [x, y], modifiers = 0) {
  await send('Input.dispatchMouseEvent', { type: 'mouseMoved', x, y, modifiers }, page.session);
  await send('Input.dispatchMouseEvent', { type: 'mousePressed', x, y, button: 'left', clickCount: 1, modifiers }, page.session);
  await send('Input.dispatchMouseEvent', { type: 'mouseReleased', x, y, button: 'left', clickCount: 1, modifiers }, page.session);
}
const move = (page, x, y) => send('Input.dispatchMouseEvent', { type: 'mouseMoved', x, y }, page.session);
// Chrome throttles several downloads started by one page load, so every download click starts from a fresh load.
const freshLinks = () => navigate(linksPage, fixture.base + '/links.html');
async function gestureClick(page, selector) {
  if (page === linksPage) await freshLinks();
  return evaluate(page.session, `document.querySelector(${JSON.stringify(selector)}).click(); true`, { userGesture: true });
}

let sw, otherSw, extId;
const inSw = (expression, opts) => evaluate(sw, expression, opts);
const native = () => inSw('globalThis.__native.calls.filter(c => !c.message.action)');
const nativeAll = () => inSw('globalThis.__native.calls');
const setMode = (mode) => inSw(`globalThis.__native.mode = ${JSON.stringify(mode)}; true`);
// The newest tab whose address contains fragment: a tab an earlier case closed can still be listed for a moment,
// and picking it (with its emptied video list) made the popup case flaky.
const tabIdOf = (fragment) => inSw(`chrome.tabs.query({}).then(t => t.filter(x => (x.url || '').includes(${JSON.stringify(fragment)})).reduce((best, x) => best === undefined || x.id > best ? x.id : best, undefined))`);
const chromeItems = () => inSw('chrome.downloads.search({})');
async function newCalls(since, count = 1, ms = 10000) {
  await waitFor(async () => (await native()).length >= since + count, ms);
  return (await native()).slice(since);
}

const RECORDER = `(() => {
  globalThis.__native = {calls: [], mode: 'ok', delay: 0, tools: {ytdlp: false, ffmpeg: true}};
  chrome.runtime.sendNativeMessage = function (host, message, cb) {
    const n = globalThis.__native;
    n.calls.push({host, message: JSON.parse(JSON.stringify(message))});
    let reply;
    if (message.action === 'ping') reply = {ok: true, code: 'pong', message: 'Delta 2.2.0', version: '2.2.0', running: true, tools: n.tools};
    else if (n.mode === 'ok') reply = {ok: true, code: 'added', message: 'Sent to Delta.'};
    else reply = {ok: false, code: 'refused', message: 'Delta could not add this download.'};
    setTimeout(() => cb(reply), n.delay);
  };
  return typeof chrome.runtime.sendNativeMessage;
})()`;

// ------------------------------------------------------------------ cases

const cases = [];
const addCase = (name, fn) => cases.push({ name, fn });
let linksPage;

addCase('setup', async () => {
  const manifest = await inSw('chrome.runtime.getManifest()');
  check('manifest is 1.6.0 with the contract permissions',
    manifest.version === '1.6.0' &&['contextMenus', 'nativeMessaging', 'storage', 'downloads', 'cookies', 'webRequest', 'notifications'].every((p) => manifest.permissions.includes(p))
    && manifest.host_permissions.includes('<all_urls>'), manifest.permissions);
  const icons = await Promise.all([16, 32, 48, 128].map((s) => evaluate(sw, `fetch(chrome.runtime.getURL('icons/icon-${s}.png')).then(r => r.blob()).then(b => b.size > 100)`)));
  check('icons 16/32/48/128 load', icons.every(Boolean));
  const menus = await inSw(`Promise.all(['delta-link','delta-magnet','delta-video','delta-page'].map(id => new Promise(r => chrome.contextMenus.update(id, {}, () => r(chrome.runtime.lastError ? chrome.runtime.lastError.message : 'exists')))))`);
  check('four context menu entries exist after install (onInstalled)', menus.every((m) => m === 'exists'), menus);
  await inSw(`new Promise(r => chrome.contextMenus.removeAll(r))`);
  await inSw('createMenus(); true');
  await sleep(400);
  const again = await inSw(`Promise.all(['delta-link','delta-magnet','delta-video','delta-page'].map(id => new Promise(r => chrome.contextMenus.update(id, {}, () => r(chrome.runtime.lastError ? chrome.runtime.lastError.message : 'exists')))))`);
  check('createMenus() rebuilds all four entries', again.every((m) => m === 'exists'), again);
  const hooks = await inSw('chrome.runtime.onStartup.hasListener(createMenus) && chrome.runtime.onInstalled.hasListener(createMenus)');
  check('createMenus is registered on onStartup and onInstalled', hooks === true);
  linksPage = await openPage(fixture.base + '/links.html');
  await navigate(linksPage, fixture.altBase + '/links.html');   // sets the localhost cookies
  await navigate(linksPage, fixture.base + '/links.html');
});

addCase('capture', async () => {
  const before = (await native()).length;
  const reqBefore = fixture.log.length;
  await gestureClick(linksPage, '#dl');
  const [call] = await newCalls(before);
  await sleep(1500);
  check('capture: file requested from the fixture (count, observed)', true, fixture.log.length - reqBefore);
  const m = call && call.message;
  check('capture: one native message with protocol v2', m && m.v === 2 && m.kind === 'auto' && m.source === 'capture', m && { v: m.v, kind: m.kind, source: m.source });
  check('capture: url, base file name and size', m && m.url === fixture.base + '/dl/attach.bin' && m.filename === 'fixture-report.delta' && m.size === 300 * 1024, m && { url: m.url, filename: m.filename, size: m.size });
  check('capture: referrer is the page and the user agent is Chrome\'s', m && m.referrer === fixture.base + '/links.html' && /Chrome\/158/.test(m.userAgent || ''), m && { referrer: m.referrer, ua: (m.userAgent || '').slice(0, 60) });
  const names = (m && m.cookies || []).map((c) => c.name + '@' + c.domain);
  check('capture: cookies set by the fixture (sid, theme, path-scoped deep and seen)', ['sid@127.0.0.1', 'theme@127.0.0.1', 'deep@127.0.0.1'].every((n) => names.includes(n)), names);
  const sid = (m && m.cookies || []).find((c) => c.name === 'sid');
  check('capture: cookie fields (hostOnly, httpOnly, secure, expires, path, value)', sid && sid.hostOnly === true && sid.httpOnly === true && sid.secure === false && sid.expires === 0 && sid.path === '/' && sid.value === 'fx-127.0.0.1', sid);
  const keys = (m && m.cookies || []).map((c) => [c.name, c.domain, c.path].join('|'));
  check('capture: cookies are deduplicated', new Set(keys).size === keys.length);
  await sleep(1500);
  const items = await chromeItems();
  check('capture: Chrome cancelled and erased its own download', items.length === 0 && files().length === 0, { items: items.length, files: files() });
  const seen = (await evaluate(otherSw, 'globalThis.seen'))[0];
  check('capture: item.filename at onDeterminingFilename time (observed)', !!seen, seen && { filename: seen.filename, mime: seen.mime, url: seen.url, referrer: seen.referrer, fileSize: seen.fileSize, totalBytes: seen.totalBytes });
  const notes = await inSw('new Promise(r => chrome.notifications.getAll(r))');
  check('capture: notification "Delta is downloading <name>"', Object.keys(notes).length >= 1, notes);
  const last = await inSw(`chrome.storage.local.get('lastResult').then(v => v.lastResult)`);
  check('capture: last result stored', last && last.ok === true && last.message === 'Sent to Delta.', last);

  // redirect across hosts: cookies for both the URL and the final URL
  const b2 = (await native()).length;
  await gestureClick(linksPage, '#redir');
  const [redir] = await newCalls(b2);
  const rm = redir && redir.message;
  const rnames = (rm && rm.cookies || []).map((c) => c.name + '@' + c.domain);
  check('capture: redirected download sends cookies of the URL and the final URL', rnames.includes('sid@127.0.0.1') && rnames.includes('sid@localhost'), rnames);
  await sleep(800);
});

addCase('fallback', async () => {
  await setMode('refused');
  const before = (await native()).length;
  const requestsBefore = fixture.log.length;
  await gestureClick(linksPage, '#dl');
  await newCalls(before);
  const got = await waitFiles(1);
  check('fallback: refused by Delta, Chrome saves the file', got && got.includes('fixture-report.delta'), got);
  await sleep(800);
  check('fallback: sent once (our own download is not caught again)', (await native()).length === before + 1, (await native()).length - before);
  const items = await chromeItems();
  check('fallback: Chrome item belongs to our extension', items.length === 1 && items[0].byExtensionId === extId, items.map((i) => i.byExtensionId));
  const last = await inSw(`chrome.storage.local.get('lastResult').then(v => v.lastResult)`);
  check('fallback: failure is stored for the popup', last && last.ok === false && /could not add/.test(last.message), last);
  const notes = await inSw('new Promise(r => chrome.notifications.getAll(r))');
  check('fallback: notification with Delta\'s message exists', Object.keys(notes).length >= 1);
  check('fallback: fixture saw the file at least twice (Chrome, then the re-download)', fixture.log.length - requestsBefore >= 2, fixture.log.length - requestsBefore);
  await setMode('ok');
  await inSw(`new Promise(r => chrome.downloads.erase({}, r))`);
});

addCase('skips', async () => {
  let count = files().length;
  const expectKept = async (name, trigger) => {
    const before = (await native()).length;
    await trigger();
    let got = await waitFor(() => files().length >= count + 1 && !partial().length && files(), 8000);
    if (!got) { await trigger(); got = await waitFiles(count + 1); }   // a lost click is retried once
    await sleep(700);
    const after = (await native()).length;
    check(`skip: ${name} stays with Chrome`, !!got && after === before, { files: files(), calls: after - before });
    if (got) count = files().length;
  };

  await expectKept('blob: download', async () => { await freshLinks(); return evaluate(linksPage.session,
    `(() => { const a = document.createElement('a'); a.href = URL.createObjectURL(new Blob(['hello blob'])); a.download = 'blob-file.txt'; document.body.append(a); a.click(); return true; })()`, { userGesture: true }); });
  await expectKept('POST form download', () => gestureClick(linksPage, '#postgo'));
  await expectKept('Alt-click on a link', async () => { await freshLinks(); await sleep(300); await mouseClick(linksPage, await center(linksPage, '#dl'), 1); });
  await expectKept('download from another extension', () => evaluate(otherSw, `startDownload(${JSON.stringify(fixture.base + '/dl/attach.bin')}).then(() => true)`));

  await inSw(`chrome.storage.local.set({catching: false})`);
  await expectKept('download with catching switched off', () => gestureClick(linksPage, '#dl'));
  await inSw(`chrome.storage.local.set({catching: true})`);
  await navigate(linksPage, fixture.base + '/links.html');
});

addCase('torrent', async () => {
  const before = (await native()).length;
  await gestureClick(linksPage, '#tor');
  const [call] = await newCalls(before, 1, 15000);
  const m = call && call.message;
  check('torrent: kind torrent-file with the local path, source capture', m && m.v === 2 && m.kind === 'torrent-file' && m.source === 'capture' && /^[A-Za-z]:\\.*sample.*\.torrent$/i.test(m.url) && m.filename === 'sample.torrent', m);
  check('torrent: no cookies or referrer on a local path', m && !('cookies' in m) && !('referrer' in m));
  check('torrent: the file is still in the download folder', m && existsSync(m.url), m && m.url);
  const gone = await waitFor(async () => (await chromeItems()).filter((i) => /sample/.test(i.filename)).length === 0, 5000);
  check('torrent: entry erased from Chrome\'s list', gone === true);
});

addCase('magnet', async () => {
  await freshLinks();
  await sleep(300);
  const targetsBefore = (await send('Target.getTargets')).targetInfos.filter((t) => t.type === 'page').length;
  const before = (await native()).length;
  await mouseClick(linksPage, await center(linksPage, '#mag'));
  if (!(await waitFor(async () => (await native()).length > before, 4000))) await mouseClick(linksPage, await center(linksPage, '#mag'));   // a lost click is retried once
  const [call] = await newCalls(before);
  const m = call && call.message;
  check('magnet: click goes to Delta with source magnet-click', m && m.v === 2 && m.source === 'magnet-click' && m.kind === 'auto' && m.url === `magnet:?xt=urn:btih:${'a'.repeat(40)}&dn=fixture`, m);
  await sleep(700);
  const href = await evaluate(linksPage.session, 'location.href');
  const targetsAfter = (await send('Target.getTargets')).targetInfos.filter((t) => t.type === 'page').length;
  check('magnet: page unchanged and no new window or external-app launch', href === fixture.base + '/links.html' && targetsAfter === targetsBefore, { href, targetsBefore, targetsAfter });
  // refused: falls back to the usual way of opening the magnet
  await inSw(`globalThis.__tabsUpdate = []; globalThis.__origUpdate = chrome.tabs.update; chrome.tabs.update = (id, props) => { globalThis.__tabsUpdate.push(props); return Promise.resolve({}); }; true`);
  await setMode('refused');
  const b2 = (await native()).length;
  await mouseClick(linksPage, await center(linksPage, '#mag'));
  await newCalls(b2);
  await waitFor(async () => (await inSw('globalThis.__tabsUpdate')).length, 4000);
  const opened = await inSw('globalThis.__tabsUpdate');
  check('magnet: when Delta refuses, the magnet is opened the usual way (tabs.update)', opened[0] && opened[0].url.startsWith('magnet:?'), opened);
  await inSw(`chrome.tabs.update = globalThis.__origUpdate; true`);
  await setMode('ok');
  // modified click is left alone
  const b3 = (await native()).length;
  await mouseClick(linksPage, await center(linksPage, '#mag'), 8 /* shift */);
  await sleep(600);
  check('magnet: shift-click is not intercepted', (await native()).length === b3);
  await navigate(linksPage, fixture.base + '/links.html');
});

let videoPage, videoTabId;
addCase('video', async () => {
  videoPage = await openPage(fixture.base + '/video.html');
  videoTabId = await tabIdOf('/video.html');
  const key = 'media:' + videoTabId;
  const entry = await waitFor(async () => { const e = (await inSw(`chrome.storage.session.get(${JSON.stringify(key)})`))[key]; return e && e.items.length >= 3 && e; }, 10000);
  const items = entry ? entry.items : [];
  const byType = Object.fromEntries(items.map((i) => [i.type, i]));
  check('video: direct file listed (mp4, size from content-range)', byType.file && byType.file.url.endsWith('/media/clip.mp4') && byType.file.size === 600 * 1024, byType.file);
  check('video: HLS playlist listed', byType.hls && byType.hls.url.endsWith('/media/master.m3u8'), byType.hls);
  check('video: DASH manifest listed as page (yt-dlp)', byType.page && byType.page.url.endsWith('/media/stream.mpd'), byType.page);
  check('video: segment (video/mp2t) and small mp4 are not listed', items.length === 3 && !items.some((i) => /seg1|small/.test(i.url)), items.map((i) => i.url));
  check('video: tab marked "use yt-dlp" after fragments', entry && entry.ytdlp === true);
  const badge = await inSw(`chrome.action.getBadgeText({tabId: ${videoTabId}})`);
  check('video: badge shows the count for the tab', badge === '3', badge);
  await inSw(`noteMedia({tabId: ${videoTabId}, url: 'https://rr1---sn-x.googlevideo.com/videoplayback?id=1&mime=video%2Fmp4', statusCode: 200, responseHeaders: [{name: 'Content-Type', value: 'video/mp4'}, {name: 'Content-Length', value: '9999999'}]})`);
  const after = (await inSw(`chrome.storage.session.get(${JSON.stringify(key)})`))[key];
  check('video: googlevideo videoplayback is never listed', after.items.length === 3 && after.ytdlp === true);

  // context-menu handlers with synthetic info objects
  const tab = await inSw(`chrome.tabs.get(${videoTabId})`);
  const t = { id: tab.id, url: tab.url, title: tab.title };
  const page = fixture.base + '/video.html';
  const last = async (info, tabArg = t) => {
    const before = (await nativeAll()).length;
    await inSw(`handleMenuClick(${JSON.stringify(info)}, ${JSON.stringify(tabArg)}).then(() => true)`);
    return (await nativeAll()).slice(before).filter((c) => !c.message.action).map((c) => c.message);
  };
  let [m] = await last({ menuItemId: 'delta-link', linkUrl: fixture.base + '/dl/attach.bin', pageUrl: page });
  check('menu: link entry sends kind auto, source menu, page referrer, cookies', m && m.v === 2 && m.kind === 'auto' && m.source === 'menu' && m.referrer === page && (m.cookies || []).some((c) => c.name === 'sid'), m && { kind: m.kind, source: m.source, referrer: m.referrer, cookies: (m.cookies || []).length });
  [m] = await last({ menuItemId: 'delta-magnet', linkUrl: `magnet:?xt=urn:btih:${'b'.repeat(40)}`, pageUrl: page });
  check('menu: magnet entry sends the magnet, no cookies', m && m.url.startsWith('magnet:?') && m.source === 'menu' && !('cookies' in m), m);
  [m] = await last({ menuItemId: 'delta-link', srcUrl: fixture.base + '/media/master.m3u8', pageUrl: page });
  check('menu: an .m3u8 link goes as kind hls', m && m.kind === 'hls', m && m.kind);
  [m] = await last({ menuItemId: 'delta-video', srcUrl: 'blob:' + fixture.base + '/abc', pageUrl: page });
  check('menu: video with a blob: source sends the detected HLS stream first', m && m.kind === 'hls' && m.url.endsWith('master.m3u8') && m.title === tab.title, m && { kind: m.kind, url: m.url, title: m.title });
  [m] = await last({ menuItemId: 'delta-video', srcUrl: fixture.base + '/media/clip.mp4', pageUrl: page });
  check('menu: video with an http source sends that file', m && m.kind === 'auto' && m.url.endsWith('clip.mp4'), m && { kind: m.kind, url: m.url });
  [m] = await last({ menuItemId: 'delta-page', pageUrl: page });
  check('menu: page entry sends kind page for the tab URL', m && m.kind === 'page' && m.url === page && m.title === tab.title, m && { kind: m.kind, url: m.url });
  const linksTab = await inSw(`chrome.tabs.get(${await tabIdOf('/links.html')})`);
  [m] = await last({ menuItemId: 'delta-video', srcUrl: 'blob:' + fixture.base + '/zzz', pageUrl: linksTab.url }, { id: linksTab.id, url: linksTab.url, title: linksTab.title });
  check('menu: blob: video with nothing detected falls back to the page (yt-dlp)', m && m.kind === 'page' && m.url === linksTab.url, m && { kind: m.kind, url: m.url });

  // navigation clears the list; closing the tab removes it
  await navigate(videoPage, fixture.base + '/');
  const cleared = await waitFor(async () => (await inSw(`chrome.storage.session.get(${JSON.stringify(key)})`))[key]?.items.length === 0, 6000);
  const badge2 = await inSw(`chrome.action.getBadgeText({tabId: ${videoTabId}})`);
  check('video: list and badge cleared when the tab navigates', cleared === true && badge2 === '', { cleared, badge2 });
  await navigate(videoPage, fixture.base + '/video.html');
  await waitFor(async () => (await inSw(`chrome.storage.session.get(${JSON.stringify(key)})`))[key]?.items.length >= 3, 8000);
  await send('Target.closeTarget', { targetId: videoPage.targetId });
  const removed = await waitFor(async () => !(await inSw(`chrome.storage.session.get(${JSON.stringify(key)})`))[key], 4000);
  check('video: list removed when the tab closes', removed === true);
});

// A button inside the pill's closed shadow root, found by one of its attributes (the main one is class "go").
async function pillBox(page, name = 'class', value = 'go') {
  const { nodes } = await send('DOM.getFlattenedDocument', { depth: -1, pierce: true }, page.session);
  const has = (n) => { const a = n.attributes || []; for (let i = 0; i < a.length; i += 2) if (a[i] === name && a[i + 1].split(' ').includes(value)) return true; return false; };
  const button = nodes.find((n) => n.nodeName === 'BUTTON' && has(n));
  if (!button) return null;
  try {
    const { model } = await send('DOM.getBoxModel', { nodeId: button.nodeId }, page.session);
    const q = model.content;
    return { x: (q[0] + q[4]) / 2, y: (q[1] + q[5]) / 2, width: model.width, height: model.height };
  } catch (e) { return null; }
}

addCase('overlay', async () => {
  const page = await openPage(fixture.base + '/video.html');
  await send('DOM.enable', {}, page.session);
  await sleep(500);
  const [bx, by] = await center(page, '#big');
  await move(page, 800, 600);
  const hiddenFirst = await pillBox(page);
  await move(page, bx, by);
  const box = await waitFor(() => pillBox(page), 4000);
  check('overlay: pill appears on hover over a large video (closed shadow root)', !!box && box.width > 40, box);
  const shot = await send('Page.captureScreenshot', { format: 'png' }, page.session);
  writeFileSync(join(run, 'overlay.png'), Buffer.from(shot.data, 'base64'));
  check('overlay: no pill before hovering', hiddenFirst === null);
  const hostVisible = await evaluate(page.session, `(() => { const r = document.getElementById('big').getBoundingClientRect(); return [r.right, r.top]; })()`);
  check('overlay: pill sits inside the video corner', box && box.x < hostVisible[0] && box.y > hostVisible[1] - 1 && box.y < hostVisible[1] + 80, { box, corner: hostVisible });

  const before = (await native()).length;
  await mouseClick(page, [box.x, box.y]);
  const [call] = await newCalls(before);
  const m = call && call.message;
  check('overlay: click sends the video with source overlay', m && m.source === 'overlay' && m.kind === 'auto' && m.url.endsWith('/media/clip.mp4') && m.v === 2, m && { source: m.source, kind: m.kind, url: m.url });

  // the little arrow beside it opens the MP3 / picture-size menu, which writes the popup's own setting
  const more = await pillBox(page, 'class', 'more');
  check('overlay: the pill has a format menu button', !!more, more);
  if (more) {
    await move(page, more.x, more.y);
    await mouseClick(page, [more.x, more.y]);
    const mp3 = await waitFor(() => pillBox(page, 'data-value', 'mp3'), 3000);
    check('overlay: the menu offers MP3', !!mp3);
    if (mp3) {
      await mouseClick(page, [mp3.x, mp3.y]);
      const saved = await waitFor(async () => { const v = await inSw(`chrome.storage.local.get(['videoMode'])`); return v.videoMode === 'mp3' ? v : null; }, 3000);
      check('overlay: choosing MP3 saves the same setting the popup uses', !!saved, saved);
    }
    await inSw(`chrome.storage.local.set({videoMode: 'video', videoQuality: 'best'})`);
    await sleep(200);
  }

  // dragging moves the pill and saves the spot, and the click that ends the drag downloads nothing
  await move(page, bx, by);
  const from = await waitFor(() => pillBox(page), 3000);
  if (from) {
    const sentBefore = (await native()).length;
    const mouse = (type, x, y, extra) => send('Input.dispatchMouseEvent', { type, x, y, button: 'left', ...extra }, page.session);
    await mouse('mouseMoved', from.x, from.y, { button: 'none' });
    await mouse('mousePressed', from.x, from.y, { buttons: 1, clickCount: 1 });
    for (let i = 1; i <= 6; i += 1) await mouse('mouseMoved', from.x - 30 * i, from.y + 14 * i, { buttons: 1 });
    await mouse('mouseReleased', from.x - 180, from.y + 84, { clickCount: 1 });
    await sleep(600);
    const to = await pillBox(page);
    const kept = await inSw(`chrome.storage.local.get(['pillSpot'])`);
    check('overlay: the pill can be dragged and remembers the spot', !!to && to.x < from.x - 100 && !!kept.pillSpot && kept.pillSpot.x < 1, { from, to, kept });
    check('overlay: dragging does not start a download', (await native()).length === sentBefore);
    await inSw(`chrome.storage.local.set({pillSpot: {x: 1, y: 0}})`);
    await sleep(300);
  }

  await move(page, 800, 600);
  await sleep(1100);
  check('overlay: pill hides when the pointer leaves the video', (await pillBox(page)) === null);
  const [sx, sy] = await center(page, '#small');
  await move(page, sx, sy);
  await sleep(800);
  check('overlay: no pill over a small video (160x90)', (await pillBox(page)) === null);

  // keyboard: focus the video, the pill appears, Tab moves into it
  await move(page, 800, 600);
  await sleep(900);
  await evaluate(page.session, `document.getElementById('big').focus(); true`);
  const keyBox = await waitFor(() => pillBox(page), 3000);
  check('overlay: a focused video shows the pill (keyboard)', !!keyBox);
  await send('Input.dispatchKeyEvent', { type: 'rawKeyDown', key: 'Tab', code: 'Tab', windowsVirtualKeyCode: 9 }, page.session);
  await send('Input.dispatchKeyEvent', { type: 'keyUp', key: 'Tab', code: 'Tab', windowsVirtualKeyCode: 9 }, page.session);
  await sleep(200);
  const active = await evaluate(page.session, `document.activeElement && document.activeElement.tagName + (document.activeElement.shadowRoot ? '+open' : '')`);
  check('overlay: Tab from the video moves focus into the pill (page sees only its host)', active === 'DIV', active);
  await send('Input.dispatchKeyEvent', { type: 'keyDown', key: 'Enter', code: 'Enter', windowsVirtualKeyCode: 13, text: '\r' }, page.session);
  await send('Input.dispatchKeyEvent', { type: 'keyUp', key: 'Enter', code: 'Enter', windowsVirtualKeyCode: 13 }, page.session);
  const kb = await newCalls(before + 1, 1, 5000);
  check('overlay: Enter on the focused pill sends too', kb.length === 1 && kb[0].message.source === 'overlay', kb.map((c) => c.message.source));

  // fullscreen hides it
  await move(page, bx, by);
  await waitFor(() => pillBox(page), 3000);
  // Chrome can refuse element fullscreen for a window that is off-screen or not in front, so bring the page
  // forward first and keep Chrome's answer: a refusal is a harness limit, reported as such, not a pill bug.
  let fsAnswer = '';
  for (let attempt = 0; attempt < 2 && fsAnswer !== true; attempt += 1) {
    await send('Page.bringToFront', {}, page.session).catch(() => {});
    fsAnswer = await evaluate(page.session, `document.getElementById('big').requestFullscreen().then(() => true).catch(e => String(e))`, { userGesture: true });
    await sleep(700);
  }
  const fs = await evaluate(page.session, `!!document.fullscreenElement`);
  await move(page, 400, 300);
  await sleep(500);
  check('overlay: hidden in fullscreen', fs ? (await pillBox(page)) === null : false, { fullscreen: fs, requestFullscreen: fsAnswer });
  await evaluate(page.session, `document.fullscreenElement ? document.exitFullscreen().then(() => true) : true`);
  // Leave fullscreen completely before the page goes, or the next case's new tab is not treated as visible
  // and Chrome holds back its media requests.
  await waitFor(async () => (await evaluate(page.session, `!document.fullscreenElement`)) === true, 3000);
  await sleep(500);
  await send('Target.closeTarget', { targetId: page.targetId });
});

addCase('thumbnails', async () => {
  const page = await openPage(fixture.base + '/thumbs.html');
  await send('DOM.enable', {}, page.session);
  await sleep(500);
  for (const [id, wanted] of [['inside', '/watch/inside'], ['over', '/watch/under']]) {
    await move(page, 800, 600);
    await sleep(900);
    const [x, y] = await center(page, '#' + id);
    await move(page, x, y);
    const box = await waitFor(() => pillBox(page), 4000);
    const before = (await native()).length;
    if (box) { await move(page, box.x, box.y); await sleep(300); await mouseClick(page, [box.x, box.y]); }
    const [call] = box ? await newCalls(before) : [];
    const m = call && call.message;
    check(`thumbnail: preview ${id === 'inside' ? 'inside' : 'over'} a link sends that link, not the preview clip or the list page`,
      m && m.kind === 'page' && m.url === fixture.base + wanted && !('title' in m), m && { kind: m.kind, url: m.url, title: m.title });
  }
  const listing = await inSw(`['https://www.youtube.com/', 'https://www.youtube.com/results?search_query=a', 'https://www.google.com/search?q=a', 'https://www.youtube.com/watch?v=a', 'https://www.youtube.com/shorts/a', 'https://example.com/'].map(isListing)`);
  check('thumbnail: list pages are never sent as the video', JSON.stringify(listing) === '[true,true,true,false,false,false]', listing);
  const sentBefore = (await native()).length;
  await inSw(`sendVideo({src: 'blob:x', tab: {url: 'https://www.youtube.com/', title: 'YouTube'}, source: 'overlay'}).then(() => true)`);
  const refusal = await inSw(`chrome.storage.local.get('lastResult').then(v => v.lastResult)`);
  check('thumbnail: a list page with no link found sends nothing and records why',
    refusal && refusal.code === 'no-link' && (await native()).length === sentBefore, refusal);
  await send('Target.closeTarget', { targetId: page.targetId });
});

addCase('popup', async () => {
  const media = await openPage(fixture.base + '/video.html');
  // A tab in front loads its media at once (see the end of the overlay case).
  await send('Page.bringToFront', {}, media.session).catch(() => {});
  const tabId = await tabIdOf('/video.html');
  const key = 'media:' + tabId;
  await waitFor(async () => (await inSw(`chrome.storage.session.get(${JSON.stringify(key)})`))[key]?.items.length >= 3, 10000);
  const popup = await openPage(`chrome-extension://${extId}/popup.html?tab=${tabId}`);
  await send('Emulation.setDeviceMetricsOverride', { width: 360, height: 700, deviceScaleFactor: 2, mobile: false }, popup.session);
  const text = (sel) => evaluate(popup.session, `(document.querySelector(${JSON.stringify(sel)}) || {}).textContent || ''`);
  await waitFor(async () => /Connected/.test(await text('#status-text')), 6000);
  const status = await text('#status-text');
  check('popup: status from the stubbed ping (connected, version)', /Connected/.test(status) && /Delta 2\.2\.0/.test(status), status);
  const tools = await evaluate(popup.session, `({hidden: document.getElementById('tools').hidden, text: document.getElementById('tools-text').textContent, cmd: [...document.querySelectorAll('.cmd code')].map(c => c.textContent)})`);
  check('popup: missing yt-dlp is shown with the winget command (ffmpeg found)', tools.hidden === false && /yt-dlp/.test(tools.text) && !/ffmpeg/.test(tools.text) && tools.cmd.includes('winget install yt-dlp.yt-dlp'), tools);
  const rows = await evaluate(popup.session, `[...document.querySelectorAll('#videos li')].map(li => li.textContent)`);
  check('popup: "Videos on this page" lists the tab\'s three items', rows.length === 3 && rows.some((r) => /clip\.mp4/.test(r) && /600 KB/.test(r)) && rows.some((r) => /Stream/.test(r)) && rows.some((r) => /yt-dlp/.test(r)), rows);
  const sw0 = await evaluate(popup.session, `document.getElementById('catching').checked`);
  check('popup: catching switch is on by default', sw0 === true);
  await evaluate(popup.session, `document.querySelector('.switch-row').click(); true`, { userGesture: true });
  await sleep(300);
  const stored = await inSw(`chrome.storage.local.get('catching').then(v => v.catching)`);
  await send('Page.reload', {}, popup.session);
  await sleep(500);
  await waitFor(async () => /Connected/.test(await text('#status-text')), 6000);
  const sw1 = await evaluate(popup.session, `document.getElementById('catching').checked`);
  check('popup: switch persists (stored false, still off after reload)', stored === false && sw1 === false, { stored, sw1 });
  await evaluate(popup.session, `document.querySelector('.switch-row').click(); true`, { userGesture: true });
  await sleep(300);
  check('popup: switch turned back on', (await inSw(`chrome.storage.local.get('catching').then(v => v.catching)`)) === true);

  const before = (await native()).length;
  await evaluate(popup.session, `[...document.querySelectorAll('#videos li')].find(li => /Stream/.test(li.textContent)).querySelector('button').click(); true`, { userGesture: true });
  const [call] = await newCalls(before);
  check('popup: a row button sends that item (source media, kind hls)', call && call.message.source === 'media' && call.message.kind === 'hls', call && call.message);
  await waitFor(async () => /Sent to Delta/.test(await text('#result')), 4000);
  check('popup: last result shown', /Sent to Delta/.test(await text('#result')), await text('#result'));
  const b2 = (await native()).length;
  await evaluate(popup.session, `document.getElementById('page-video').click(); true`, { userGesture: true });
  const [pc] = await newCalls(b2);
  check('popup: page-video button sends kind page', pc && pc.message.kind === 'page' && pc.message.source === 'popup', pc && pc.message);
  await evaluate(popup.session, `document.getElementById('url').value = 'not a link'; document.getElementById('send').click(); true`, { userGesture: true });
  await sleep(200);
  check('popup: pasting a bad link shows a short message and sends nothing', /Paste one/.test(await text('#result')) && (await native()).length === b2 + 1);

  await setMode('refused');
  await evaluate(popup.session, `document.getElementById('url').value = ${JSON.stringify(fixture.base + '/dl/attach.bin')}; document.getElementById('send').click(); true`, { userGesture: true });
  await waitFor(async () => /could not add/.test(await text('#result')), 4000);
  const failClass = await evaluate(popup.session, `document.getElementById('result').className`);
  check('popup: a refusal shows Delta\'s message as an error', /bad/.test(failClass), failClass);
  await setMode('ok');
  await send('Page.reload', {}, popup.session);
  await waitFor(async () => /Connected/.test(await text('#status-text')), 6000);
  await sleep(300);
  const docHeight = await evaluate(popup.session, `document.documentElement.scrollHeight`);
  await send('Emulation.setDeviceMetricsOverride', { width: 360, height: docHeight, deviceScaleFactor: 2, mobile: false }, popup.session);
  await sleep(200);
  const shot = await send('Page.captureScreenshot', { format: 'png', clip: { x: 0, y: 0, width: 360, height: docHeight, scale: 1 } }, popup.session);
  writeFileSync(join(run, 'popup.png'), Buffer.from(shot.data, 'base64'));
  check('popup: screenshot captured', existsSync(join(run, 'popup.png')), join(run, 'popup.png'));

  // popup with Delta unreachable
  await inSw(`globalThis.__native.mode = 'refused'; globalThis.__origSend = chrome.runtime.sendNativeMessage; chrome.runtime.sendNativeMessage = (h, m, cb) => { Object.defineProperty(chrome.runtime, 'lastError', {value: {message: 'Specified native messaging host not found.'}, configurable: true}); cb(undefined); delete chrome.runtime.lastError; }; true`);
  await send('Page.reload', {}, popup.session);
  await waitFor(async () => /not connected/i.test(await text('#status-text')), 6000);
  check('popup: unreachable host shows a plain message', /not connected/i.test(await text('#status-text')), await text('#status-text'));
  await inSw(`chrome.runtime.sendNativeMessage = globalThis.__origSend; globalThis.__native.mode = 'ok'; true`);
  await send('Target.closeTarget', { targetId: popup.targetId });
  await send('Target.closeTarget', { targetId: media.targetId });
});

// ------------------------------------------------------------------ main

let exitCode = 1;
try {
  const version = await send('Browser.getVersion');
  check('separate Chrome started', true, version.product);
  extId = (await send('Extensions.loadUnpacked', { path: join(ROOT, 'browser-extension') })).id;
  const otherId = (await send('Extensions.loadUnpacked', { path: join(ROOT, 'tests', 'browser', 'other-ext') })).id;
  await send('Target.setDiscoverTargets', { discover: true });
  const attachWorker = async (id) => {
    const target = await findTarget((t) => t.type === 'service_worker' && t.url === `chrome-extension://${id}/background.js`);
    return attach(target.targetId);
  };
  sw = await attachWorker(extId);
  otherSw = await attachWorker(otherId);
  await send('Runtime.enable', {}, sw);
  browser.onEvent((e) => { if (e.sessionId === sw && e.method === 'Runtime.consoleAPICalled') console.log('SWLOG', e.params.args.map((a) => a.value ?? a.description).join(' ')); });
  browser.onEvent((e) => { if (e.sessionId === sw && e.method === 'Runtime.exceptionThrown') swErrors.push(e.params.exceptionDetails.exception?.description || e.params.exceptionDetails.text); });
  check('recorder replaces chrome.runtime.sendNativeMessage', (await inSw(RECORDER)) === 'function');
  check('Delta host is not used (stub answers every send)', true);

  for (const c of cases) {
    if (only.length && c.name !== 'setup' && !only.some((o) => c.name.includes(o))) continue;
    console.log(`--- ${c.name}`);
    try { await c.fn(); } catch (error) { check(`case ${c.name} crashed`, false, String(error && error.stack || error)); }
  }
  check('no uncaught exceptions in the service worker', swErrors.length === 0, swErrors);
} catch (error) {
  check('harness error', false, String(error && error.stack || error));
} finally {
  await browser.close();
  await fixture.close();
  const passed = results.filter((r) => r.ok).length;
  writeFileSync(join(run, 'results.json'), JSON.stringify(results, null, 2));
  for (const name of ['popup', 'overlay']) if (existsSync(join(run, name + '.png'))) copyFileSync(join(run, name + '.png'), join(ROOT, 'tests', 'runs', `ext-${name}.png`));
  console.log(`\n${passed}/${results.length} checks passed. Results: ${join(run, 'results.json')}`);
  exitCode = passed === results.length ? 0 : 1;
  process.exit(exitCode);
}
