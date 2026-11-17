// Delta Downloader extension 1.1.0. Sends one link at a time to the native host "com.delta.downloader"
// (the Delta executable, registered per user by install-browser.ps1). Message: {"url": "<link>"}.
// Reply: {"ok": true|false, "message": "<short text for the person>"}.
const HOST = 'com.delta.downloader';
const WEB_LINK = /^https?:\/\/\S+$/i;
const MAGNET_LINK = /^magnet:\?\S+$/i;
const SETUP_HELP = 'docs\\BROWSER_SETUP.md';

function createMenus() {
  chrome.contextMenus.removeAll(() => {
    chrome.contextMenus.create({
      id: 'delta-link', title: 'Download with Delta Downloader', contexts: ['link', 'video', 'audio', 'image'],
      targetUrlPatterns: ['http://*/*', 'https://*/*']
    }, () => void chrome.runtime.lastError);
    // Magnet links only exist as links, so this entry is for the link context alone.
    chrome.contextMenus.create({
      id: 'delta-magnet', title: 'Download with Delta Downloader', contexts: ['link'],
      targetUrlPatterns: ['magnet:*']
    }, () => void chrome.runtime.lastError);
  });
}
chrome.runtime.onInstalled.addListener(createMenus);

// Turns a failed native call into a message that says what to do next.
function failureMessage(text) {
  if (/not found/i.test(text)) return 'Delta is not connected to this browser yet. Follow ' + SETUP_HELP + ' in the Delta folder.';
  if (/forbidden/i.test(text)) return 'Delta does not recognise this extension. Run install-browser.ps1 with this extension\'s ID (see ' + SETUP_HELP + ').';
  return 'Delta did not answer. Try again, or check ' + SETUP_HELP + '.';
}

function sendToDelta(url) {
  return new Promise(resolve => {
    const link = typeof url === 'string' ? url.trim() : '';
    if (!WEB_LINK.test(link) && !MAGNET_LINK.test(link)) return resolve({ok: false, message: 'Use an HTTP, HTTPS or magnet link.'});
    chrome.runtime.sendNativeMessage(HOST, {url: link}, response => {
      const failure = chrome.runtime.lastError;
      if (failure) return resolve({ok: false, message: failureMessage(failure.message || '')});
      resolve(response && typeof response.message === 'string' ? response : {ok: false, message: 'Delta did not answer. Try again.'});
    });
  });
}

chrome.contextMenus.onClicked.addListener(async info => {
  const result = await sendToDelta(info.linkUrl || info.srcUrl);
  await chrome.storage.local.set({lastResult: result});
  chrome.action.setBadgeBackgroundColor({color: result.ok ? '#2E7D4F' : '#B53D42'});
  chrome.action.setBadgeText({text: result.ok ? '✓' : '!'});
  chrome.action.setTitle({title: result.message});
  if (result.ok) setTimeout(() => chrome.action.setBadgeText({text: ''}), 5000);
});

chrome.runtime.onMessage.addListener((message, sender, respond) => {
  if (sender.id !== chrome.runtime.id || message?.action !== 'download') return false;
  sendToDelta(message.url).then(respond);
  return true;
});
