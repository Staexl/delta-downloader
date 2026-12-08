// Loopback fixture for the extension harness (stdlib only). Pages and files, all on 127.0.0.1; the same server is also
// reachable as "localhost" so a redirect can cross to a second cookie host.
import { createServer } from 'node:http';

const bytes = (n, fill = 0x41) => Buffer.alloc(n, fill);
const BIG = bytes(600 * 1024);          // a "video" large enough to be listed (>= 200 KB)
const SMALL = bytes(40 * 1024);
const TORRENT = Buffer.from('d8:announce20:http://127.0.0.1/ann4:infod6:lengthi5e4:name4:test12:piece lengthi16384e6:pieces20:' + 'x'.repeat(20) + 'ee');

export async function startFixture() {
  const log = [];            // every request: {method, url, host, cookie}
  let port = 0;
  const html = (body, title = 'Fixture') => `<!doctype html><meta charset="utf-8"><title>${title}</title><body style="margin:0;font:16px sans-serif;background:#223">${body}</body>`;
  const pages = {
    '/': () => html('<h1 style="color:#fff">Fixture</h1>'),
    '/links.html': () => html(`<p><a id="dl" href="/dl/attach.bin" style="color:#9cf">attachment</a>
      <a id="redir" href="/dl/redirect" style="color:#9cf">redirect</a>
      <a id="tor" href="/t/sample.torrent" style="color:#9cf">torrent</a>
      <a id="mag" href="magnet:?xt=urn:btih:${'a'.repeat(40)}&dn=fixture" style="color:#9cf">magnet</a></p>
      <form id="post" method="POST" action="/dl/post"><button id="postgo">post</button></form>`),
    '/video.html': () => html(`<video id="big" src="/media/clip.mp4" width="640" height="360" controls muted style="display:block"></video>
      <video id="small" src="/media/small.mp4" width="160" height="90" muted style="display:block"></video>
      <script>
        fetch('/media/master.m3u8').then(r => r.text());
        fetch('/media/stream.mpd').then(r => r.text());
        fetch('/media/seg1.ts').then(r => r.arrayBuffer());
      </script>`, 'Video page'),
    // Hover previews: one inside its link and dropped when the pointer leaves it (as YouTube does), one laid over its link.
    '/thumbs.html': () => html(`<a id="card" href="/watch/inside" style="display:block;width:400px">
        <video id="inside" src="/media/clip.mp4" width="400" height="225" muted style="display:block"></video></a>
      <div style="position:relative;width:400px;height:225px;margin-top:40px"><a href="/watch/under" style="display:block;width:400px;height:225px"></a>
        <video id="over" src="/media/clip.mp4" width="400" height="225" muted style="position:absolute;left:0;top:0"></video></div>
      <script>document.getElementById('card').addEventListener('mouseleave', () => document.getElementById('inside').removeAttribute('src'));</script>`, 'Thumbnail list'),
    '/cookies.html': () => html('cookies'),
  };

  const server = createServer((req, res) => {
    const url = new URL(req.url, 'http://x');
    log.push({ method: req.method, url: req.url, host: req.headers.host, cookie: req.headers.cookie || '', referer: req.headers.referer || '' });
    const send = (status, headers, body) => { res.writeHead(status, headers); res.end(body); };
    const host = (req.headers.host || '').split(':')[0];
    if (pages[url.pathname]) {
      return send(200, { 'Content-Type': 'text/html; charset=utf-8',
        'Set-Cookie': [`sid=fx-${host}; Path=/; HttpOnly`, `theme=dark; Path=/`, `deep=1; Path=/dl`] }, pages[url.pathname]());
    }
    if (url.pathname === '/dl/attach.bin' || url.pathname === '/dl/post' || url.pathname === '/dl/final.bin') {
      const body = bytes(300 * 1024, 0x42);
      return send(200, { 'Content-Type': 'application/x-delta-fixture', 'Content-Length': body.length,
        'Content-Disposition': 'attachment; filename="fixture-report.delta"', 'Set-Cookie': `seen=${host}; Path=/dl` }, body);
    }
    if (url.pathname === '/dl/redirect') {
      return send(302, { Location: `http://localhost:${port}/dl/final.bin` }, '');
    }
    if (url.pathname === '/t/sample.torrent') {
      return send(200, { 'Content-Type': 'application/x-bittorrent', 'Content-Length': TORRENT.length,
        'Content-Disposition': 'attachment; filename="sample.torrent"' }, TORRENT);
    }
    if (url.pathname === '/media/clip.mp4' || url.pathname === '/media/small.mp4') {
      const body = url.pathname.endsWith('small.mp4') ? SMALL : BIG;
      const range = /bytes=(\d+)-(\d*)/.exec(req.headers.range || '');
      if (range) {
        const start = Number(range[1]), end = range[2] ? Math.min(Number(range[2]), body.length - 1) : body.length - 1;
        return send(206, { 'Content-Type': 'video/mp4', 'Accept-Ranges': 'bytes', 'Content-Range': `bytes ${start}-${end}/${body.length}`,
          'Content-Length': end - start + 1 }, body.subarray(start, end + 1));
      }
      return send(200, { 'Content-Type': 'video/mp4', 'Accept-Ranges': 'bytes', 'Content-Length': body.length }, body);
    }
    if (url.pathname === '/media/master.m3u8') {
      return send(200, { 'Content-Type': 'application/vnd.apple.mpegurl' }, '#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=800000\nlow.m3u8\n');
    }
    if (url.pathname === '/media/stream.mpd') {
      return send(200, { 'Content-Type': 'application/dash+xml' }, '<?xml version="1.0"?><MPD xmlns="urn:mpeg:dash:schema:mpd:2011"/>');
    }
    if (url.pathname === '/media/seg1.ts') return send(200, { 'Content-Type': 'video/mp2t' }, bytes(300 * 1024));
    send(404, { 'Content-Type': 'text/plain' }, 'not found');
  });
  await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));
  port = server.address().port;
  return {
    port, log,
    base: `http://127.0.0.1:${port}`, altBase: `http://localhost:${port}`,
    close: () => new Promise((resolve) => { server.closeAllConnections?.(); server.close(resolve); }),
  };
}
