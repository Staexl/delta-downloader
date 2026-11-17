const input = document.getElementById('url');
const status = document.getElementById('result');
const LINK = /^(https?:\/\/|magnet:\?)\S+$/i;

document.getElementById('current').addEventListener('click', async () => {
  const [tab] = await chrome.tabs.query({active: true, currentWindow: true});
  input.value = tab?.url || '';
  input.focus();
});

document.getElementById('send').addEventListener('click', async event => {
  const link = input.value.trim();
  if (!LINK.test(link)) { status.textContent = 'Paste one HTTP, HTTPS or magnet link.'; input.focus(); return; }
  event.target.disabled = true;
  status.textContent = 'Sending…';
  try {
    const response = await chrome.runtime.sendMessage({action: 'download', url: link});
    status.textContent = response?.message || 'Delta did not answer. Try again.';
    if (response?.ok) input.value = '';
  } catch { status.textContent = 'Could not reach the extension. Reload it in the browser\'s extensions page.'; }
  finally { event.target.disabled = false; }
});

// The result of the last right-click send (shown once, then cleared with the badge).
chrome.storage.local.get('lastResult', value => {
  if (!value.lastResult) return;
  status.textContent = value.lastResult.message;
  chrome.storage.local.remove('lastResult');
  chrome.action.setBadgeText({text: ''});
});
