// Test helper: lets the harness start a download from an extension other than Delta's (byExtensionId must be set).
globalThis.startDownload = (url) => chrome.downloads.download({ url, conflictAction: 'uniquify' });
// Only one onDeterminingFilename listener is allowed per extension, so this one watches what Chrome hands out.
globalThis.seen = [];
chrome.downloads.onDeterminingFilename.addListener((i) => {
  globalThis.seen.push({ filename: i.filename, mime: i.mime, byExtensionId: i.byExtensionId || '', url: i.url, finalUrl: i.finalUrl, referrer: i.referrer, fileSize: i.fileSize, totalBytes: i.totalBytes });
});
globalThis.events = [];
chrome.downloads.onCreated.addListener((i) => globalThis.events.push({ e: 'created', id: i.id, url: i.url, state: i.state, by: i.byExtensionId || '' }));
chrome.downloads.onChanged.addListener((d) => globalThis.events.push({ e: 'changed', ...d }));
chrome.downloads.onErased.addListener((id) => globalThis.events.push({ e: 'erased', id }));
