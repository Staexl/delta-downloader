// Messaging with the native host. Inside Delta the page talks to the C engine through
// WebView2; opened in a plain browser (development) it talks to a simulated engine instead.

const host = window.chrome && window.chrome.webview;
const pending = new Map();
const listeners = new Set();
let nextId = 1;
let simulated = null;

export const isNative = Boolean(host);

function publish(message) {
  listeners.forEach((listener) => listener(message));
}

if (host) {
  host.addEventListener('message', (event) => {
    const message = event.data;
    if (!message) return;
    if (message.event) { publish(message); return; }
    const waiter = pending.get(message.id);
    if (!waiter) return;
    pending.delete(message.id);
    if (message.ok) waiter.resolve(message);
    else waiter.reject(new Error(message.error || 'The request could not be completed.'));
  });
}

/** Sends one command and resolves with the reply; rejects with the engine's message on failure. */
export async function call(cmd, args = {}) {
  if (!host) {
    if (!simulated) simulated = (await import('./mock.js')).createMock(publish);
    const reply = await simulated.handle(cmd, args);
    if (!reply.ok) throw new Error(reply.error || 'The request could not be completed.');
    return reply;
  }
  const id = nextId++;
  return new Promise((resolve, reject) => {
    pending.set(id, { resolve, reject });
    host.postMessage({ id, cmd, ...args });
  });
}

/** Subscribes to unsolicited host events such as { event: "clipboard", text }. */
export function onEvent(listener) {
  listeners.add(listener);
}
