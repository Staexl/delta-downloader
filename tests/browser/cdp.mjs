// Minimal Chrome DevTools pipe client (stdlib only). Chrome reads commands on fd 3 and writes on fd 4,
// messages are JSON separated by NUL bytes.
import { spawn } from 'node:child_process';

export const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

export function launchChrome({ exe, profile, args = [], env = process.env }) {
  const chrome = spawn(exe, [
    `--user-data-dir=${profile}`, '--remote-debugging-pipe', '--enable-unsafe-extension-debugging',
    '--no-first-run', '--no-default-browser-check', '--disable-sync', ...args,
  ], { env, stdio: ['ignore', 'ignore', 'ignore', 'pipe', 'pipe'] });
  const toChrome = chrome.stdio[3], fromChrome = chrome.stdio[4];
  let nextId = 1, buffer = '';
  const pending = new Map(), events = [], listeners = [];
  fromChrome.on('data', (chunk) => {
    buffer += chunk.toString('utf8');
    let end;
    while ((end = buffer.indexOf('\0')) >= 0) {
      const message = JSON.parse(buffer.slice(0, end));
      buffer = buffer.slice(end + 1);
      if (message.id && pending.has(message.id)) { pending.get(message.id)(message); pending.delete(message.id); }
      else { events.push(message); for (const l of listeners) l(message); }
    }
  });
  function send(method, params = {}, sessionId, timeout = 30000) {
    const id = nextId++;
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => { pending.delete(id); reject(new Error('timeout ' + method)); }, timeout);
      pending.set(id, (message) => {
        clearTimeout(timer);
        message.error ? reject(new Error(method + ': ' + message.error.message)) : resolve(message.result);
      });
      toChrome.write(JSON.stringify({ id, method, params, ...(sessionId ? { sessionId } : {}) }) + '\0');
    });
  }
  async function evaluate(sessionId, expression, { timeout = 60000, userGesture = false, contextId } = {}) {
    const result = await send('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true, userGesture, ...(contextId ? { contextId } : {}) }, sessionId, timeout);
    if (result.exceptionDetails) throw new Error('exception: ' + (result.exceptionDetails.exception?.description || result.exceptionDetails.text));
    return result.result.value;
  }
  async function attach(targetId) {
    return (await send('Target.attachToTarget', { targetId, flatten: true })).sessionId;
  }
  async function findTarget(predicate, ms = 20000) {
    const end = Date.now() + ms;
    while (Date.now() < end) {
      const { targetInfos } = await send('Target.getTargets');
      const target = targetInfos.find(predicate);
      if (target) return target;
      await sleep(200);
    }
    throw new Error('target not found');
  }
  async function close() {
    try { await send('Browser.close', {}, undefined, 10000); } catch {}
    await sleep(1000);
    try { chrome.kill(); } catch {}
  }
  return { chrome, send, evaluate, attach, findTarget, close, events, onEvent: (fn) => listeners.push(fn) };
}
