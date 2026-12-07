// Simulated engine for developing the interface in a plain browser. It is never loaded inside
// Delta itself (bridge.js imports it only when no native host exists). All data here is synthetic.

const MIB = 1024 * 1024;

export function createMock(publish) {
  const now = Date.now();
  let nextId = 20;
  const settings = {
    downloadDir: 'E:\\Downloads\\Delta', maxParallel: 3, connections: 4, speedLimit: 0, uploadLimit: 0,
    scheduleEnabled: false, scheduleStart: 60, scheduleEnd: 420, proxy: '', clipboardMonitor: false,
    autoRetry: true, retryLimitMinutes: 0, resumeOnStart: false, torrentPort: 51413, torrentIncoming: true,
    torrentMaxPeers: 60, seedRatio: 0, theme: (typeof localStorage !== 'undefined' && localStorage.getItem('delta-theme')) || 'midnight',
    magnetHandler: false, torrentHandler: false,
  };
  const job = (fields) => ({
    kind: 'http', category: 'Other', status: 'paused', total: 0, done: 0, speed: 0, connections: 4, resumable: true,
    added: now - fields.id * 3600e3, error: '', detail: '', retries: 0, retryIn: 0, hasHash: false, hashVerified: false,
    mirrors: 0, mirrorIndex: 0, path: `E:\\Downloads\\Delta\\${fields.name}`, ...fields,
  });
  const jobs = [
    job({ id: 1, name: 'Blender-4.3-windows-x64.zip', url: 'https://download.blender.org/release/Blender4.3/blender-4.3.0-windows-x64.zip', category: 'Archives', status: 'downloading', total: 4.1 * 1024 * MIB, done: 2.54 * 1024 * MIB, target: 16.4 * MIB }),
    job({ id: 2, name: 'debian-13.2.0-amd64-netinst.iso', url: 'magnet:?xt=urn:btih:6f84758b0ddd8dc05840bf932a77935d8b5b8b93&dn=debian-13.2.0-amd64-netinst.iso', kind: 'torrent', status: 'downloading', total: 790 * MIB, done: 212 * MIB, target: 6.2 * MIB, peers: 34, seeds: 21, uploaded: 38 * MIB, upSpeed: 310 * 1024, files: 1 }),
    job({ id: 3, name: 'Lecture-07-Signals-and-Systems.mp4', url: 'https://media.example.edu/courses/ee210/lecture-07.mp4', category: 'Videos', status: 'waiting', total: 1.2 * 1024 * MIB, done: 0.61 * 1024 * MIB, retries: 3, retryUntil: now + 19000, detail: 'The server is not answering. Your partial file is kept and Delta retries by itself.', mirrors: 1 }),
    job({ id: 4, name: 'Design-assets-2026.zip', url: 'https://cdn.example.com/packs/design-assets-2026.zip', category: 'Archives', status: 'paused', total: 842 * MIB, done: 320 * MIB }),
    job({ id: 5, name: 'Project-archive.7z', url: 'https://files.example.org/archive/project-archive.7z', category: 'Archives', status: 'queued', total: 1.2 * 1024 * MIB, done: 0, detail: '' }),
    job({ id: 6, name: 'Reference-guide.pdf', url: 'https://docs.example.com/reference-guide.pdf', category: 'Documents', status: 'completed', total: 12.8 * MIB, done: 12.8 * MIB, hasHash: true, hashVerified: true }),
    job({ id: 7, name: 'Open Movie Collection', url: 'torrent:Open Movie Collection', kind: 'torrent', status: 'seeding', total: 2.3 * 1024 * MIB, done: 2.3 * 1024 * MIB, peers: 9, seeds: 0, uploaded: 1.4 * 1024 * MIB, upSpeed: 820 * 1024, files: 14, path: 'E:\\Downloads\\Delta\\Open Movie Collection' }),
    job({ id: 8, name: 'setup-tool-3.2.exe', url: 'https://downloads.example.net/tools/setup-tool-3.2.exe', category: 'Programs', status: 'error', total: 0, done: 0, error: 'The server did not provide a valid download response (HTTP 404).' }),
    job({ id: 9, name: 'Synthwave-mix-vol-4.flac', url: 'https://audio.example.com/mixes/synthwave-vol-4.flac', category: 'Music', status: 'completed', total: 388 * MIB, done: 388 * MIB }),
    job({ id: 10, name: 'Holiday-photos-2026.zip', url: 'https://share.example.com/a/holiday-photos-2026.zip', category: 'Images', status: 'completed', total: 96 * MIB, done: 96 * MIB }),
    // 2.1 stream jobs. Older (higher id) than the jobs above, so the default list keeps its first ten rows.
    // "hls": native stream, size is an estimate until it finishes; "media": a page video handed to yt-dlp.
    job({ id: 11, name: 'Keynote-recording-2026.ts', url: 'https://stream.example.com/vod/keynote-2026/master.m3u8', kind: 'hls', format: '1080p', category: 'Videos', status: 'downloading', total: 1.1 * 1024 * MIB, done: 0.43 * 1024 * MIB, segments: { done: 188, total: 480 }, detail: 'Segment 188 of 480', target: 5.2 * MIB, connections: 4, page: 'https://events.example.com/keynote-2026' }),
    job({ id: 12, name: 'Lecture 12 - Fourier Transforms [a8f3k29Lm0Q].mp4', url: 'https://www.youtube.com/watch?v=a8f3k29Lm0Q', page: 'https://www.youtube.com/watch?v=a8f3k29Lm0Q', kind: 'media', tool: 'yt-dlp', format: 'best', category: 'Videos', status: 'downloading', total: 286 * MIB, done: 121 * MIB, target: 3.4 * MIB, connections: 1 }),
    job({ id: 13, name: 'Studio Tour 2026 [Zq81xPw03Td].mp4', url: 'https://vimeo.com/884455667', page: 'https://vimeo.com/884455667', kind: 'media', tool: 'yt-dlp', format: 'best', category: 'Videos', status: 'downloading', total: 612 * MIB, done: 612 * MIB, detail: 'Merging video and sound', hold: true, connections: 1 }),
    job({ id: 14, name: 'Concert-recording.ts', url: 'https://cdn.example.net/vod/concert/index.m3u8?token=abc', kind: 'hls', format: 'best', category: 'Videos', status: 'waiting', total: 2.4 * 1024 * MIB, done: 0.9 * 1024 * MIB, segments: { done: 312, total: 830 }, retries: 2, retryUntil: now + 24000, detail: 'The server is not answering. Your partial file is kept and Delta retries by itself.', connections: 4 }),
    job({ id: 15, name: 'Conference talk', url: 'https://www.youtube.com/watch?v=Xr7Pq02mBvE', page: 'https://www.youtube.com/watch?v=Xr7Pq02mBvE', kind: 'media', tool: 'yt-dlp', format: 'best', category: 'Videos', status: 'error', error: 'Install yt-dlp: winget install yt-dlp.yt-dlp', connections: 1 }),
    job({ id: 16, name: 'Product-demo-reel.ts', url: 'https://assets.example.com/video/demo-reel/playlist.m3u8', kind: 'hls', format: 'best', category: 'Videos', status: 'completed', total: 318 * MIB, done: 318 * MIB, segments: { done: 214, total: 214 }, page: 'https://example.com/demo', connections: 4 }),
    job({ id: 17, name: 'Intro to Operating Systems [kP02mZxQw9c].mp4', url: 'https://www.youtube.com/watch?v=kP02mZxQw9c', page: 'https://www.youtube.com/watch?v=kP02mZxQw9c', kind: 'media', tool: 'yt-dlp', format: '720p', category: 'Videos', status: 'completed', total: 164 * MIB, done: 164 * MIB, connections: 1 }),
    job({ id: 18, name: 'Webinar-replay', url: 'https://live.example.org/replay/index.m3u8', kind: 'hls', format: 'best', category: 'Videos', status: 'error', error: 'This stream keeps its sound separately. Install yt-dlp and ffmpeg (Settings shows how) to save it.', connections: 4 }),
    job({ id: 19, name: 'Lo-fi study mix [Hq8Lr2Zt0sA].mp3', url: 'https://www.youtube.com/watch?v=Hq8Lr2Zt0sA', page: 'https://www.youtube.com/watch?v=Hq8Lr2Zt0sA', kind: 'media', tool: 'yt-dlp', format: 'mp3', category: 'Music', status: 'downloading', total: 58 * MIB, done: 58 * MIB, detail: 'Converting to MP3', hold: true, connections: 1 }),
  ];
  // Tools the engine finds (2.1 getTools). Preview: #tools=ok (default) | ytdlp (yt-dlp missing) | ffmpeg (ffmpeg missing) | none (both missing).
  const toolsMode = new URLSearchParams(location.hash.slice(1)).get('tools') || 'ok';
  const tools = {
    ytdlp: toolsMode === 'ok' || toolsMode === 'ffmpeg' ? { found: true, path: 'C:\\Users\\you\\AppData\\Local\\Microsoft\\WinGet\\Links\\yt-dlp.exe', version: '2025.11.12' } : { found: false, path: '', version: '' },
    ffmpeg: toolsMode === 'none' || toolsMode === 'ffmpeg' ? { found: false, path: '' } : { found: true, path: 'C:\\Users\\you\\AppData\\Local\\Microsoft\\WinGet\\Links\\ffmpeg.exe' },
  };
  let stamp = performance.now();

  function advance() {
    const current = performance.now();
    const seconds = Math.min(2, (current - stamp) / 1000);
    stamp = current;
    for (const entry of jobs) {
      if (entry.status === 'downloading' && entry.hold) {
        entry.speed = 0;   // a phase without byte progress, such as merging video and sound
      } else if (entry.status === 'downloading') {
        const wobble = 0.82 + Math.random() * 0.36;
        entry.speed = (entry.target || 4 * MIB) * wobble;
        entry.done = Math.min(entry.total, entry.done + entry.speed * seconds);
        if (entry.kind === 'torrent') { entry.uploaded += (entry.upSpeed || 0) * seconds; entry.peers = 30 + Math.round(Math.random() * 8); }
        if (entry.segments) {
          entry.segments.done = Math.min(entry.segments.total, Math.floor(entry.segments.total * entry.done / entry.total));
          entry.detail = `Segment ${entry.segments.done} of ${entry.segments.total}`;
        }
        if (entry.done >= entry.total) { entry.status = 'completed'; entry.speed = 0; entry.detail = ''; if (entry.segments) entry.segments.done = entry.segments.total; }
      } else {
        entry.speed = 0;
        if (entry.status === 'seeding') entry.uploaded += (entry.upSpeed || 0) * seconds;
      }
      if (entry.status === 'waiting') {
        entry.retryIn = Math.max(0, Math.ceil((entry.retryUntil - Date.now()) / 1000));
        if (!entry.retryIn) { entry.retries += 1; entry.retryUntil = Date.now() + Math.min(60000, 3000 * 2 ** entry.retries); }
      } else entry.retryIn = 0;
    }
  }

  const find = (id) => jobs.find((entry) => entry.id === id);
  const torrentFiles = (entry) => Array.from({ length: entry.files || 1 }, (_, index) => {
    const size = entry.total / (entry.files || 1);
    return { path: entry.files > 1 ? `Open Movie Collection\\Film ${String(index + 1).padStart(2, '0')}\\movie-${index + 1}.mkv` : entry.name, size, done: size * Math.min(1, entry.done / entry.total), wanted: index !== 3 };
  });

  const commands = {
    init: () => ({ version: '2.0.0-preview', settings }),
    getSettings: () => ({ settings }),
    setSettings: ({ settings: next }) => { Object.assign(settings, next); return { settings }; },
    associate: ({ kind, on }) => { settings[kind === 'magnet' ? 'magnetHandler' : 'torrentHandler'] = on; return { settings }; },
    snapshot: () => { advance(); return { jobs: jobs.map((entry) => ({ ...entry })), diskFree: 182.4 * 1024 * MIB, downloadDir: settings.downloadDir, speedLimit: settings.speedLimit }; },
    detail: ({ job: id }) => {
      const entry = find(id);
      if (!entry) return { ok: false, error: 'That download is no longer in the list.' };
      if (entry.choose) return { job: id, files: Date.now() >= entry.listAt ? PICK_FILES : [], peers: [], trackers: [], pieces: [] };
      if (entry.kind === 'hls' || entry.kind === 'media') return { job: id };
      if (entry.kind === 'http') {
        const size = entry.total / 4;
        const shares = [1.18, 1.02, 0.82, 0.98];
        return { job: id, expectedHash: entry.hasHash ? '9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08' : '',
          segments: entry.total ? shares.map((share) => ({ size, done: Math.min(size, (entry.done / 4) * share) })) : [],
          mirrorList: entry.mirrors ? 'https://mirror.example.org/courses/ee210/lecture-07.mp4' : '' };
      }
      return { job: id, infoHash: '6f84758b0ddd8dc05840bf932a77935d8b5b8b93', files: torrentFiles(entry),
        peers: entry.status === 'downloading' || entry.status === 'seeding' ? Array.from({ length: 12 }, (_, index) => ({ address: `185.21.${40 + index}.${17 + index * 7}:${6881 + index}`, client: ['qBittorrent 5.0', 'Transmission 4.0', 'libtorrent 2.0', 'Deluge 2.1'][index % 4], down: index < 7 ? (0.3 + Math.random()) * MIB : 0, up: index % 3 ? 0 : 40 * 1024, percent: index < 8 ? 100 : 37 + index * 4, flags: 0 })) : [],
        trackers: [{ url: 'http://bttracker.debian.org:6969/announce', state: 1, peers: 48, message: '' }, { url: 'udp://tracker.opentrackr.org:1337/announce', state: 1, peers: 112, message: '' }, { url: 'udp://tracker.example.net:6969/announce', state: 2, peers: 0, message: 'No reply' }],
        pieces: Array.from({ length: 240 }, (_, index) => (index / 240 < entry.done / entry.total ? 255 : Math.random() < 0.06 ? 120 : 0)) };
    },
    start: ({ ids }) => { ids.forEach((id) => { const entry = find(id); if (entry && entry.status !== 'completed') { entry.status = entry.total && entry.target ? 'downloading' : entry.status === 'error' ? 'error' : 'downloading'; entry.target = entry.target || 5 * MIB; if (!entry.total) { entry.status = 'error'; } entry.detail = ''; } }); return {}; },
    pause: ({ ids }) => { ids.forEach((id) => { const entry = find(id); if (entry && entry.status !== 'completed') entry.status = entry.status === 'seeding' ? 'completed' : 'paused'; }); return {}; },
    remove: ({ ids }) => { ids.forEach((id) => { const index = jobs.findIndex((entry) => entry.id === id); if (index >= 0) jobs.splice(index, 1); }); return {}; },
    startAll: () => { jobs.forEach((entry) => { if (entry.status === 'paused' || entry.status === 'queued') { entry.status = 'downloading'; entry.target = entry.target || 5 * MIB; } }); return {}; },
    pauseAll: () => { jobs.forEach((entry) => { if (entry.status !== 'completed' && entry.status !== 'error') entry.status = entry.status === 'seeding' ? 'completed' : 'paused'; }); return {}; },
    add: ({ urls, start }) => ({
      results: urls.map((url) => {
        const magnet = url.startsWith('magnet:');
        const name = magnet ? (decodeURIComponent((url.match(/dn=([^&]+)/) || [])[1] || 'New torrent')) : decodeURIComponent(url.split('/').pop().split('?')[0] || 'download');
        const entry = job({ id: nextId++, name, url, kind: magnet ? 'torrent' : 'http', status: start ? 'downloading' : 'paused', total: 640 * MIB, done: 0, target: 7 * MIB, added: Date.now(), peers: 0, seeds: 0, uploaded: 0, upSpeed: 0, files: 1 });
        jobs.push(entry);
        return { url, job: entry.id, error: '' };
      }),
      added: urls.length,
    }),
    getTools: () => ({ ytdlp: { ...tools.ytdlp }, ffmpeg: { ...tools.ffmpeg } }),
    // The real engine refuses a page video when yt-dlp is missing (bridge error text from the contract).
    // 2.2: format "best" | "2160p" ... "360p" | "mp3"; an MP3 is made by yt-dlp with ffmpeg, from a playlist too.
    addStream: ({ url, kind, title, dir, start, format = 'best' }) => {
      const mp3 = format === 'mp3';
      if (mp3) kind = 'media';
      if (kind === 'media' && !tools.ytdlp.found) return { ok: false, error: 'Video pages need yt-dlp. Install it with: winget install yt-dlp.yt-dlp' };
      if (mp3 && !tools.ffmpeg.found) return { ok: false, error: 'MP3 needs ffmpeg. Install it with: winget install Gyan.FFmpeg' };
      const name = title || (mp3 ? 'Page audio' : kind === 'hls' ? decodeURIComponent(url.split('?')[0].split('/').slice(-2, -1)[0] || 'stream') + '.ts' : 'Page video');
      const entry = job({ id: nextId++, name, url, kind, format, category: mp3 ? 'Music' : 'Videos', status: start ? 'downloading' : 'paused', total: kind === 'hls' ? 900 * MIB : mp3 ? 60 * MIB : 400 * MIB, done: 0, target: 4 * MIB, added: Date.now(), connections: kind === 'hls' ? 4 : 1,
        ...(kind === 'hls' ? { segments: { done: 0, total: 300 } } : { page: url, tool: 'yt-dlp' }) });
      jobs.push(entry);
      return { job: entry.id, dir };
    },
    chooseFiles: ({ job: id, start, skip = [] }) => { const entry = find(id); if (!entry || !entry.choose) return { ok: false, error: 'That torrent is no longer waiting for a choice.' }; delete entry.choose; entry.total = PICK_FILES.reduce((sum, file, index) => (skip.includes(index) ? sum : sum + file.size), 0); entry.detail = ''; entry.status = start ? 'downloading' : 'paused'; entry.target = 9 * MIB; return {}; },
    inspectTorrent: () => ({ name: 'Open Movie Collection', size: 2.3 * 1024 * MIB, infoHash: '08ada5a7a6183aae1e09d831df6748d566095a10', hasMetadata: true, fileCount: 6,
      files: Array.from({ length: 6 }, (_, index) => ({ path: `Film ${String(index + 1).padStart(2, '0')}\\movie-${index + 1}.mkv`, size: (2.3 * 1024 * MIB) / 6 })) }),
    addTorrent: ({ start }) => { const entry = job({ id: nextId++, name: 'Open Movie Collection (2)', url: 'torrent:Open Movie Collection', kind: 'torrent', status: start ? 'downloading' : 'paused', total: 2.3 * 1024 * MIB, done: 0, target: 9 * MIB, added: Date.now(), peers: 0, seeds: 0, uploaded: 0, upSpeed: 0, files: 6 }); jobs.push(entry); return { job: entry.id }; },
    setUrl: ({ job: id, url }) => { const entry = find(id); if (entry) { entry.url = url; entry.status = 'downloading'; entry.target = 6 * MIB; entry.detail = ''; } return {}; },
    setMirrors: ({ job: id, mirrors }) => { const entry = find(id); if (entry) entry.mirrors = mirrors.split('\n').filter(Boolean).length; return {}; },
    setWanted: () => ({}),
    pickFolder: () => ({ path: 'E:\\Downloads\\Chosen folder' }),
    pickTorrent: () => ({ path: 'E:\\Downloads\\example.torrent' }),
    export: () => ({ path: 'E:\\Downloads\\Delta-downloads.json' }),
    import: () => ({ imported: 2, note: '' }),
    open: () => ({}), reveal: () => ({}), copy: () => ({}), theme: () => ({}), openUrl: () => ({}), devtools: () => ({}),
  };

  // A magnet that is waiting for its files to be chosen (the list "arrives" after a moment).
  const PICK_FILES = [['Season 1\\Episode 01.mkv', 820], ['Season 1\\Episode 02.mkv', 790], ['Season 1\\Episode 03.mkv', 805], ['Season 1\\Subtitles\\Episode 01.en.srt', 0.06],
    ['Season 1\\Subtitles\\Episode 02.en.srt', 0.05], ['Extras\\Making of.mp4', 310], ['Extras\\Posters\\poster.jpg', 2.4], ['readme.txt', 0.004]].map(([path, mib]) => ({ path, size: Math.round(mib * MIB), done: 0, wanted: true }));
  const addChoice = (wait = 1200) => {
    const entry = job({ id: nextId++, name: 'Open Series (Season 1)', url: 'magnet:?xt=urn:btih:08ada5a7a6183aae1e09d831df6748d566095a10', kind: 'torrent', status: 'connecting', total: 0, done: 0, added: Date.now(), peers: 6, seeds: 4, uploaded: 0, upSpeed: 0, files: 8, path: 'E:\\Downloads\\Delta\\Open Series (Season 1)', detail: 'Getting torrent details from 6 peers' });
    entry.choose = true; entry.listAt = Date.now() + wait; jobs.unshift(entry);
    return entry;
  };

  // Lets a developer exercise host events from the console: __deltaMock.clipboard('https://…')
  window.__deltaMock = { clipboard: (text) => publish({ event: 'clipboard', text }), jobs, tools, magnet: (wait) => { const entry = addChoice(wait); publish({ event: 'external', ok: true, job: entry.id, choose: true }); return entry.id; } };

  // Preview states for visual review, e.g. index.html#theme=caramella&select=2&tab=peers&dialog=add
  const preview = new URLSearchParams(location.hash.slice(1));
  if (preview.get('theme')) settings.theme = preview.get('theme');
  if (preview.get('dialog')) {
    // Still captures of dialogs must not catch the opening animation half way.
    const still = document.createElement('style');
    still.textContent = '.sheet[open], .sheet[open]::backdrop { animation: none !important; }';
    document.head.append(still);
  }
  if (preview.get('empty')) jobs.length = 0;
  if (preview.get('pick')) addChoice(preview.get('pick') === 'waiting' ? 1e9 : 0);
  if (preview.get('only') === 'streams') jobs.splice(0, jobs.length, ...jobs.filter((entry) => entry.kind === 'hls' || entry.kind === 'media'));
  setTimeout(() => {
    const app = window.__delta;
    if (!app) return;
    if (preview.get('select')) app.select(Number(preview.get('select')));
    if (preview.get('tab')) app.inspectorTab(preview.get('tab'));
    if (preview.get('dialog') === 'add') app.openAdd({ text: preview.get('text') || '', torrent: preview.get('torrent') ? { file: 'preview.torrent' } : null });
    if (preview.get('dialog') === 'settings') app.openSettings(preview.get('pane') || 'General');
    if (preview.get('dialog') === 'remove') app.confirmRemove([1]);
    if (preview.get('menu')) app.openMenu(640, 420, [Number(preview.get('menu'))]);
    if (preview.get('toast')) publish({ event: 'clipboard', text: 'https://example.com/file.zip' });
  }, 700);

  return {
    async handle(cmd, args) {
      const command = commands[cmd];
      if (!command) return { ok: false, error: 'Unknown request.' };
      const reply = command(args) || {};
      return reply.ok === false ? reply : { ok: true, ...reply };
    },
  };
}
