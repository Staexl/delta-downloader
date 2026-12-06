// Renders browser-extension\icons\icon.svg to icon-16/32/48/128.png with Chrome (transparent background).
// usage: node tests\browser\make_icons.mjs
import { mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { launchChrome } from './cdp.mjs';

const root = resolve(import.meta.dirname, '..', '..');
const svg = readFileSync(join(root, 'browser-extension', 'icons', 'icon.svg'), 'utf8');
const profile = join(root, 'tests', 'runs', 'icons-profile');
mkdirSync(profile, { recursive: true });
const browser = launchChrome({ exe: 'C:/Program Files/Google/Chrome/Application/chrome.exe', profile, args: ['--headless=new', '--hide-scrollbars'] });
try {
  const { targetId } = await browser.send('Target.createTarget', { url: 'about:blank' });
  const session = await browser.attach(targetId);
  for (const size of [16, 32, 48, 128]) {
    await browser.send('Emulation.setDeviceMetricsOverride', { width: size, height: size, deviceScaleFactor: 1, mobile: false }, session);
    await browser.send('Emulation.setDefaultBackgroundColorOverride', { color: { r: 0, g: 0, b: 0, a: 0 } }, session);
    const html = `<style>html,body{margin:0;background:transparent}svg{display:block;width:${size}px;height:${size}px}</style>${svg}`;
    await browser.evaluate(session, `document.open(); document.write(${JSON.stringify(html)}); document.close(); true`);
    const shot = await browser.send('Page.captureScreenshot', { format: 'png', fromSurface: true }, session);
    writeFileSync(join(root, 'browser-extension', 'icons', `icon-${size}.png`), Buffer.from(shot.data, 'base64'));
    console.log('icon-' + size + '.png');
  }
} finally { await browser.close(); }
