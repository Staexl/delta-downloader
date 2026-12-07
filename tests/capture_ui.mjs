// Regenerates the interface screenshots from the mock engine, reproducibly.
// Default output is build\grab-ui; evidence\release-2.0\ui is the frozen 2.0 record, pass --out to write there on purpose.
//   node tests/capture_ui.mjs [--out <dir>] [--only <substring>] [--edge <path>]
// Serves ui\ on 127.0.0.1 (port 0), drives headless Edge over DevTools with a fresh browser context per
// capture (so no localStorage leaks between states), drives every state through the page's debug handle
// instead of mock.js's 700 ms timer, keeps real scrollbars, and writes <theme>-<state>.png plus index.json.
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const uiDir = path.resolve(here, '..', 'ui');
const args = process.argv.slice(2);
const opt = (name, fallback) => { const i = args.indexOf(`--${name}`); return i >= 0 ? args[i + 1] : fallback; };
const outDir = path.resolve(opt('out', path.join(here, '..', 'build', 'grab-ui')));
const only = opt('only', '');
const EDGE = opt('edge', ['C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', 'C:/Program Files/Microsoft/Edge/Application/msedge.exe'].find((p) => fs.existsSync(p)));
fs.mkdirSync(outDir, { recursive: true });

const types = { '.html': 'text/html; charset=utf-8', '.js': 'text/javascript; charset=utf-8', '.css': 'text/css; charset=utf-8', '.webp': 'image/webp', '.png': 'image/png', '.svg': 'image/svg+xml', '.woff2': 'font/woff2', '.ttf': 'font/ttf', '.json': 'application/json' };
const server = http.createServer((req, res) => {
  const rel = decodeURIComponent(new URL(req.url, 'http://x').pathname).replace(/^\/+/, '') || 'index.html';
  const file = path.resolve(uiDir, rel);
  if (!file.startsWith(uiDir) || !fs.existsSync(file) || fs.statSync(file).isDirectory()) { res.writeHead(404); res.end(); return; }
  res.writeHead(200, { 'content-type': types[path.extname(file).toLowerCase()] || 'application/octet-stream', 'cache-control': 'no-store' });
  fs.createReadStream(file).pipe(res);
});
await new Promise((r) => server.listen(0, '127.0.0.1', r));
const base = `http://127.0.0.1:${server.address().port}/index.html`;

const profile = fs.mkdtempSync(path.join(os.tmpdir(), 'delta-cap-'));
const edge = spawn(EDGE, ['--headless=new', '--disable-gpu', `--user-data-dir=${profile}`, '--remote-debugging-port=0', '--no-first-run', 'about:blank'], { stdio: 'ignore' });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
let wsUrl = null;
for (let i = 0; i < 80 && !wsUrl; i++) {
  await sleep(250);
  try {
    const port = fs.readFileSync(path.join(profile, 'DevToolsActivePort'), 'utf8').split('\n')[0];
    wsUrl = (await (await fetch(`http://127.0.0.1:${port}/json/version`)).json()).webSocketDebuggerUrl;
  } catch { /* not up yet */ }
}
if (!wsUrl) { edge.kill(); server.close(); throw new Error('Edge did not start'); }
const ws = new WebSocket(wsUrl);
await new Promise((r) => (ws.onopen = r));
let nextId = 0;
const pending = new Map();
ws.onmessage = (m) => { const d = JSON.parse(m.data); if (d.id && pending.has(d.id)) { pending.get(d.id)(d); pending.delete(d.id); } };
const send = (method, params = {}, sessionId) => new Promise((res, rej) => {
  const id = ++nextId;
  pending.set(id, (d) => (d.error ? rej(new Error(`${method}: ${d.error.message}`)) : res(d.result)));
  ws.send(JSON.stringify({ id, method, params, sessionId }));
});

// Each state: name, window size, localStorage, mock hash, and a script run once the app is primed.
const STILL = "const s=document.createElement('style');s.textContent='.sheet[open],.sheet[open]::backdrop{animation:none!important}';document.head.append(s);";
const states = [
  { name: 'main', w: 1280, h: 800 },
  { name: 'empty', w: 1280, h: 800, hash: 'empty=1' },
  { name: 'compact', w: 960, h: 640 },
  { name: 'compact-details', w: 960, h: 640, run: '__delta.select(1); __delta.inspectorTab("overview");' },
  { name: 'add-dialog', w: 1280, h: 800, run: STILL + '__delta.openAdd({text:"https://example.com/downloads/archive-2026.zip"});' },
  { name: 'settings-general', w: 1280, h: 800, run: STILL + '__delta.openSettings("General");' },
  { name: 'settings-torrents', w: 1280, h: 800, run: STILL + '__delta.openSettings("Torrents");' },
  { name: 'settings-about', w: 1280, h: 800, run: STILL + '__delta.openSettings("About");' },
  { name: 'details-files', w: 1280, h: 800, run: '__delta.select(7); __delta.inspectorTab("files");' },
  { name: 'details-peers', w: 1280, h: 800, run: '__delta.select(2); __delta.inspectorTab("peers");' },
  { name: 'waiting-selected', w: 1280, h: 800, run: '__delta.select(3);' },
  { name: 'failed-selected', w: 1280, h: 800, run: '__delta.select(8);' },
  { name: 'stage-hidden', w: 1280, h: 800, ls: { 'delta-stage': 'off' } },
  { name: 'wide', w: 1920, h: 1080 },
  // 2.1 stream jobs ("hls" native streams, "media" page videos via yt-dlp). hash only=streams keeps just those jobs.
  { name: 'streams-main', w: 1280, h: 800, hash: 'only=streams' },
  { name: 'streams-media', w: 1280, h: 800, hash: 'only=streams', run: '__delta.select(12);' },
  { name: 'streams-merging', w: 1280, h: 800, hash: 'only=streams', run: '__delta.select(13);' },
  { name: 'streams-waiting', w: 1280, h: 800, hash: 'only=streams', run: '__delta.select(14);' },
  { name: 'streams-tool-missing', w: 1280, h: 800, hash: 'only=streams', run: '__delta.select(15);' },
  { name: 'streams-completed', w: 1280, h: 800, hash: 'only=streams', run: '__delta.select(16);' },
  { name: 'details-hls', w: 1280, h: 800, hash: 'only=streams', run: '__delta.select(11); __delta.inspectorTab("overview");' },
  { name: 'details-media', w: 1280, h: 800, hash: 'only=streams', run: '__delta.select(12); __delta.inspectorTab("overview");' },
  { name: 'details-media-error', w: 1280, h: 800, hash: 'only=streams', run: '__delta.select(15); __delta.inspectorTab("overview");' },
  { name: 'compact-streams', w: 960, h: 640, hash: 'only=streams', run: '__delta.select(11);' },
  { name: 'compact-streams-details', w: 960, h: 640, hash: 'only=streams', run: '__delta.select(13); __delta.inspectorTab("overview");' },
  { name: 'streams-menu', w: 1280, h: 800, hash: 'only=streams', run: '__delta.select(12); __delta.openMenu(640, 360, [12]);' },
  // 2.2 formats: an MP3 being converted, a capped playlist and the Add dialog's "Save as".
  { name: 'streams-mp3', w: 1280, h: 800, hash: 'only=streams', run: '__delta.select(19);' },
  { name: 'details-mp3', w: 1280, h: 800, hash: 'only=streams', run: '__delta.select(19); __delta.inspectorTab("overview");' },
  { name: 'details-hls-capped', w: 1280, h: 800, hash: 'only=streams', run: '__delta.select(11); __delta.inspectorTab("overview");' },
  { name: 'settings-tools-found', w: 1280, h: 800, run: STILL + '__delta.openSettings("Browser and video");' },
  { name: 'settings-tools-ytdlp-missing', w: 1280, h: 800, hash: 'tools=ytdlp', run: STILL + '__delta.openSettings("Browser and video");' },
  { name: 'settings-tools-none', w: 1280, h: 800, hash: 'tools=none', run: STILL + '__delta.openSettings("Browser and video");' },
  { name: 'add-dialog-video', w: 1280, h: 800, run: STILL + '__delta.openAdd({text:"https://www.youtube.com/watch?v=a8f3k29Lm0Q"}); document.querySelector("[name=add-kind][value=media]").click();' },
  { name: 'add-dialog-playlist', w: 1280, h: 800, run: STILL + '__delta.openAdd({text:"https://stream.example.com/vod/keynote-2026/master.m3u8?token=abc"});' },
  { name: 'add-dialog-mp3', w: 1280, h: 800, run: STILL + '__delta.openAdd({text:"https://www.youtube.com/watch?v=a8f3k29Lm0Q"}); document.querySelector("[name=add-kind][value=media]").click(); const f = document.querySelector("#add-format"); f.value = "mp3"; f.dispatchEvent(new Event("change"));' },
  { name: 'add-dialog-mp3-no-ffmpeg', w: 1280, h: 800, hash: 'tools=ffmpeg', run: STILL + '__delta.openAdd({text:"https://www.youtube.com/watch?v=a8f3k29Lm0Q"}); document.querySelector("[name=add-kind][value=media]").click(); const f = document.querySelector("#add-format"); f.value = "mp3"; f.dispatchEvent(new Event("change")); document.querySelector("#add-start").click(); await new Promise(r=>setTimeout(r,400));' },
  { name: 'add-dialog-needs-tool', w: 1280, h: 800, hash: 'tools=none', run: STILL + '__delta.openAdd({text:"https://www.youtube.com/watch?v=a8f3k29Lm0Q"}); document.querySelector("[name=add-kind][value=media]").click(); document.querySelector("#add-start").click(); await new Promise(r=>setTimeout(r,400));' },
];
const themes = ['midnight', 'caramella', 'grid', 'ocean'];
const index = [];

for (const theme of themes) for (const st of states) {
  const file = `${theme}-${st.name}.png`;
  if (only && !file.includes(only)) continue;
  const { browserContextId } = await send('Target.createBrowserContext');
  const { targetId } = await send('Target.createTarget', { url: 'about:blank', browserContextId });
  const { sessionId } = await send('Target.attachToTarget', { targetId, flatten: true });
  const S = (m, p) => send(m, p, sessionId);
  await S('Page.enable');
  await S('Emulation.setDeviceMetricsOverride', { width: st.w, height: st.h, deviceScaleFactor: 1, mobile: false });
  const ls = { 'delta-theme': theme, ...(st.ls || {}) };
  await S('Page.addScriptToEvaluateOnNewDocument', { source: `try{${Object.entries(ls).map(([k, v]) => `localStorage.setItem(${JSON.stringify(k)},${JSON.stringify(v)});`).join('')}}catch(e){}` });
  await S('Page.navigate', { url: `${base}#theme=${theme}${st.hash ? `&${st.hash}` : ''}` });
  const ready = await S('Runtime.evaluate', {
    expression: `(async()=>{ for (let i=0;i<80 && !(window.__delta&&__delta.state.primed);i++) await new Promise(r=>setTimeout(r,100)); if(!(window.__delta&&__delta.state.primed)) return 'not primed'; ${st.run || ''} return 'ok'; })()`,
    awaitPromise: true,
  });
  if (ready.result.value !== 'ok') throw new Error(`${file}: ${ready.result.value}`);
  await sleep(1500);   // bar easing (0.6 s), dialog layout and detail fetch settle
  const shot = await S('Page.captureScreenshot', { format: 'png' });
  fs.writeFileSync(path.join(outDir, file), Buffer.from(shot.data, 'base64'));
  index.push({ file, theme, state: st.name, window: `${st.w}x${st.h}`, captured: new Date().toISOString() });
  console.log('captured', file);
  await send('Target.closeTarget', { targetId });
  await send('Target.disposeBrowserContext', { browserContextId });
}

if (!only) fs.writeFileSync(path.join(outDir, 'index.json'), JSON.stringify(index, null, 2) + '\n');
ws.close();
edge.kill();
server.close();
await sleep(500);
try { fs.rmSync(profile, { recursive: true, force: true }); } catch { /* still locked: temp folder */ }
process.exit(0);
