// Popup: Delta status, the catching switch, videos found on the tab, the paste box and the last result.
// Everything that talks to the native host goes through the service worker.
const $ = id => document.getElementById(id);
const LINK = /^(https?:\/\/|magnet:\?)\S+$/i;
const YTDLP_COMMAND = 'winget install yt-dlp.yt-dlp';
const FFMPEG_COMMAND = 'winget install Gyan.FFmpeg';
let tabId = null;

const call = message => chrome.runtime.sendMessage({tabId, ...message});

function showResult(result) {
  const line = $('result');
  line.textContent = result && result.message ? result.message : 'Delta did not answer. Try again.';
  line.className = 'result ' + (result && result.ok ? 'ok' : 'bad');
}

function formatSize(bytes) {
  if (!bytes) return '';
  const units = ['B', 'KB', 'MB', 'GB'];
  let n = bytes, i = 0;
  while (n >= 1024 && i < units.length - 1) { n /= 1024; i++; }
  return (n >= 100 || i === 0 ? Math.round(n) : n.toFixed(1)) + ' ' + units[i];
}

function commandRow(command) {
  const row = document.createElement('div');
  row.className = 'cmd';
  const code = document.createElement('code');
  code.textContent = command;
  const copy = document.createElement('button');
  copy.className = 'secondary';
  copy.textContent = 'Copy';
  copy.addEventListener('click', async () => {
    try { await navigator.clipboard.writeText(command); copy.textContent = 'Copied'; } catch { copy.textContent = 'Select it'; }
    setTimeout(() => { copy.textContent = 'Copy'; }, 1500);
  });
  row.append(code, copy);
  return row;
}

function renderStatus(ping) {
  const box = $('status');
  const text = $('status-text');
  const tools = $('tools');
  tools.hidden = true;
  if (!ping || !ping.ok) {
    box.className = 'status bad';
    text.textContent = ping && ping.message ? ping.message : 'Delta did not answer.';
    return;
  }
  box.className = 'status ok';
  text.textContent = 'Connected · ' + (ping.version ? 'Delta ' + ping.version : 'Delta') + (ping.running ? ' is open' : ' is closed');
  const missing = [];
  if (ping.tools && !ping.tools.ytdlp) missing.push(['yt-dlp', YTDLP_COMMAND]);
  if (ping.tools && !ping.tools.ffmpeg) missing.push(['ffmpeg', FFMPEG_COMMAND]);
  if (!missing.length) return;
  tools.hidden = false;
  $('tools-text').textContent = 'Video pages need ' + missing.map(m => m[0]).join(' and ') + '. Install once, then reopen Delta:';
  const list = $('tools-commands');
  list.replaceChildren(...missing.map(m => commandRow(m[1])));
}

const TYPE_LABEL = {file: 'File', hls: 'Stream', page: 'Manifest'};

function renderVideos(media, tab) {
  const list = $('videos');
  const items = media && media.items ? media.items : [];
  $('videos-empty').hidden = items.length > 0;
  list.replaceChildren(...items.slice().reverse().map(item => {
    const li = document.createElement('li');
    li.className = 'video';
    const chip = document.createElement('span');
    chip.className = 'chip';
    chip.textContent = TYPE_LABEL[item.type] || 'Video';
    const info = document.createElement('span');
    info.className = 'info';
    const name = document.createElement('span');
    name.className = 'name';
    name.textContent = item.label;
    name.title = item.url;
    const meta = document.createElement('span');
    meta.className = 'meta';
    meta.textContent = [formatSize(item.size), item.type === 'page' ? 'uses yt-dlp' : ''].filter(Boolean).join(' · ');
    info.append(name, meta);
    const button = document.createElement('button');
    button.textContent = 'Download';
    button.setAttribute('aria-label', 'Download ' + item.label);
    button.addEventListener('click', async () => {
      button.disabled = true;
      try { showResult(await call({action: 'send-media', id: item.id})); } finally { button.disabled = false; }
    });
    li.append(chip, info, button);
    return li;
  }));
  const page = $('page-video');
  page.disabled = !/^https?:/i.test(tab && tab.url || '');
  page.className = media && media.ytdlp ? '' : 'secondary';
}

async function refresh() {
  let state;
  try { state = await call({action: 'status'}); } catch { state = null; }
  if (!state) { renderStatus({ok: false, message: 'Could not reach the extension. Reload it in the browser\'s extensions page.'}); return; }
  renderStatus(state.ping);
  $('catching').checked = state.catching;
  renderVideos(state.media, state.tab);
  if (state.lastResult && !$('result').textContent) showResult(state.lastResult);
}

$('catching').addEventListener('change', event => { chrome.storage.local.set({catching: event.target.checked}); });

$('page-video').addEventListener('click', async event => {
  event.target.disabled = true;
  showResult({message: 'Sending…', ok: true});
  try { showResult(await call({action: 'send-page'})); } finally { event.target.disabled = false; }
});

$('current').addEventListener('click', async () => {
  const tab = tabId == null ? null : await chrome.tabs.get(tabId);
  $('url').value = tab?.url || '';
  $('url').focus();
});

$('send').addEventListener('click', async event => {
  const link = $('url').value.trim();
  if (!LINK.test(link)) { showResult({message: 'Paste one HTTP, HTTPS or magnet link.'}); $('url').focus(); return; }
  event.target.disabled = true;
  showResult({message: 'Sending…', ok: true});
  try {
    const response = await call({action: 'download', url: link});
    showResult(response);
    if (response?.ok) $('url').value = '';
  } catch { showResult({message: 'Could not reach the extension. Reload it in the browser\'s extensions page.'}); }
  finally { event.target.disabled = false; }
});

// The list follows the page while the popup is open (the harness opens this page in a tab and passes ?tab=<id>).
chrome.storage.onChanged.addListener((changes, area) => {
  if (area === 'session' && tabId != null && changes['media:' + tabId]) refresh();
});

(async () => {
  const wanted = Number(new URLSearchParams(location.search).get('tab'));
  if (wanted > 0) tabId = wanted;
  else { const [tab] = await chrome.tabs.query({active: true, currentWindow: true}); tabId = tab ? tab.id : null; }
  refresh();
})();
