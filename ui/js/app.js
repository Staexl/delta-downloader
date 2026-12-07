// Delta Downloader interface. The page is a view: every fact shown comes from the engine's
// snapshot, and every action is a command sent through the bridge.
import { call, onEvent } from './bridge.js';
import * as fmt from './format.js';
import { createMidnightScene } from './scene-midnight.js';
import { createGridScene } from './scene-grid.js';
import { createOceanScene } from './scene-ocean.js';
import { createConcert } from './scene-caramella.js';

const $ = (selector, scope = document) => scope.querySelector(selector);
const $$ = (selector, scope = document) => [...scope.querySelectorAll(selector)];
const root = document.documentElement;
const icon = (name) => `<svg class="icon" aria-hidden="true"><use href="#i-${name}"/></svg>`;
const escapeHtml = (text) => String(text ?? '').replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
const store = {
  get(key, fallback) { try { return localStorage.getItem(key) ?? fallback; } catch (error) { return fallback; } },
  set(key, value) { try { localStorage.setItem(key, value); } catch (error) { /* private mode */ } },
};

const ACTIVE = new Set(['downloading', 'connecting', 'waiting', 'seeding']);
const RUNNING = new Set(['downloading', 'connecting', 'waiting', 'seeding', 'queued']);
const TABS = [
  { id: 'all', label: 'All', test: () => true },
  { id: 'active', label: 'Active', test: (job) => ACTIVE.has(job.status) },
  { id: 'queued', label: 'Queued', test: (job) => job.status === 'queued' },
  { id: 'paused', label: 'Paused', test: (job) => job.status === 'paused' },
  { id: 'completed', label: 'Completed', test: (job) => job.status === 'completed' },
  { id: 'failed', label: 'Failed', test: (job) => job.status === 'error' },
];
const STATUS = {
  queued: { word: 'Queued', icon: 'clock', order: 3 },
  connecting: { word: 'Connecting', order: 1 },
  downloading: { word: 'Downloading', order: 0 },
  paused: { word: 'Paused', icon: 'pause', order: 4 },
  completed: { word: 'Completed', icon: 'check', order: 7 },
  error: { word: 'Failed', icon: 'alert', order: 5 },
  waiting: { word: 'Waiting for server', icon: 'clock', order: 2 },
  seeding: { word: 'Seeding', icon: 'up', order: 6 },
};
const THEMES = {
  midnight: { caption: '#071426', text: '#e4eefc', dark: true },
  caramella: { caption: '#ffe2f7', text: '#351149', dark: false },
  grid: { caption: '#ffffff', text: '#0b0b0c', dark: false },
  ocean: { caption: '#18111d', text: '#fbeef6', dark: true },
};

// Stream jobs (2.1): "hls" is a native stream playlist, "media" a page video handed to yt-dlp.
const KIND_LABEL = { hls: 'Stream', media: 'Video page' };
const isStream = (job) => job.kind === 'hls' || job.kind === 'media';
const TOOLS_PANE = 'Browser and video';
const TOOL_HINT = /yt-dlp|ffmpeg|winget/i;
// yt-dlp's last step (2.2): joining video and sound, converting to MP3 or finishing a single file.
const isMerging = (job) => job.kind === 'media' && job.status === 'downloading' && /^(merging|converting|finishing)/i.test(job.detail || '');
/** What a stream job is saved as (2.2): "best", a height cap such as "720p", or "mp3". */
const formatOf = (job) => (isStream(job) && job.format ? job.format : 'best');
const formatLabel = (format) => (format === 'mp3' ? 'MP3 audio' : format === 'best' ? 'Best quality' : `Up to ${format}`);
const MERGE_NOTE = {
  Converting: 'ffmpeg is making the MP3 with title and cover art.',
  Merging: 'ffmpeg is joining the video and sound into one file.',
  Finishing: 'yt-dlp is putting the finished video in place.',
};
/** The Add dialog's hint under "Save as". */
const formatHint = (format) => (format === 'mp3' ? 'Sound only: yt-dlp and ffmpeg make an MP3 with the title, artist and cover art.'
  : format === 'best' ? 'The best picture and sound on offer.' : `Up to ${format}: the largest size that fits.`);
const needsTool = (job) => isStream(job) && job.status === 'error' && TOOL_HINT.test(job.error || '');
/** The segment counts of a stream job, or null while the engine has not read the playlist yet. */
const segmentsOf = (job) => (job.segments && job.segments.total > 0 ? job.segments : null);
/** The address worth copying or opening: a page video's page, otherwise the job's own link. */
const linkOf = (job) => (job.kind === 'media' ? job.page || job.url : job.url);
const streamHost = (job) => fmt.hostOf(linkOf(job));
/** Native streams only know their size as an estimate until they finish, so their progress follows the segments. */
const liveSegments = (job) => (job.kind === 'hls' && job.status !== 'completed' ? segmentsOf(job) : null);
const hasProgress = (job) => Boolean(liveSegments(job)) || job.total > 0;
function progressOf(job) {
  const segments = liveSegments(job);
  return segments ? fmt.fraction(segments.done, segments.total) : fmt.fraction(job.done, job.total);
}
function percentOf(job) {
  if (!hasProgress(job) || isMerging(job)) return '';
  const segments = liveSegments(job);
  return segments ? fmt.percentText(segments.done, segments.total) : fmt.percentText(job.done, job.total);
}
const isEstimate = (job) => job.kind === 'hls' && job.status !== 'completed' && job.total > 0;
/** "Segment 120 of 480": the engine's own words when it sends them, otherwise built from the counts. */
function segmentText(job) {
  if (/^segment/i.test(job.detail || '')) return job.detail;
  const segments = segmentsOf(job);
  return segments ? `Segment ${segments.done} of ${segments.total}` : '';
}

const state = {
  jobs: [],
  byId: new Map(),
  selection: new Set(),
  cursor: null,
  filter: 'all',
  category: 'all',
  query: '',
  sort: { key: 'added', dir: 'desc' },
  settings: null,
  detail: null,
  inspectorTab: 'overview',
  inspectorOpen: store.get('delta-inspector', 'off') === 'on',
  totalHistory: [],
  downloadDir: '',
  primed: false,
};

/* ------------------------------------------------------------------ toasts */

function toast(text, { kind = 'info', action = null, timeout = 5200 } = {}) {
  const item = document.createElement('div');
  item.className = 'toast';
  item.dataset.kind = kind;
  item.innerHTML = `${icon(kind === 'error' ? 'alert' : kind === 'ok' ? 'check' : 'info')}<p>${escapeHtml(text)}</p>`;
  const dismiss = () => {
    if (item.classList.contains('leaving')) return;
    item.classList.add('leaving');
    item.addEventListener('animationend', () => item.remove(), { once: true });
  };
  if (action) {
    const button = document.createElement('button');
    button.type = 'button';
    button.className = 'btn subtle';
    button.textContent = action.label;
    button.addEventListener('click', () => { dismiss(); action.run(); });
    item.append(button);
  }
  $('#toasts').append(item);
  setTimeout(dismiss, timeout);
}

async function run(cmd, args) {
  try {
    return await call(cmd, args);
  } catch (error) {
    toast(error.message, { kind: 'error' });
    return null;
  }
}

/* ------------------------------------------------------------------ derived job text */

function typeTile(job) {
  const category = job.kind === 'torrent' ? 'torrent' : job.category;
  const fallback = job.kind === 'hls' ? 'hls' : job.kind === 'media' ? (formatOf(job) === 'mp3' ? 'mp3' : 'vid') : 'file';
  const label = job.kind === 'torrent' && job.files !== 1 ? 'tor' : (fmt.extension(job.name) || fallback).slice(0, 4);
  return { category, label };
}

function statusWord(job) {
  if (job.choose && job.status !== 'error') return 'Choose files';
  if (job.status === 'waiting' && job.retryIn > 0) return `Retry in ${fmt.duration(job.retryIn)}`;
  if (job.status === 'connecting' && job.retries > 0) return 'Reconnecting';
  if (isMerging(job)) return /^converting/i.test(job.detail) ? 'Converting' : /^finishing/i.test(job.detail) ? 'Finishing' : 'Merging';
  return STATUS[job.status].word;
}

function subline(job) {
  if (job.status === 'error') return job.error || 'The transfer could not be completed.';
  if (job.kind === 'hls' && ['downloading', 'connecting', 'paused', 'queued'].includes(job.status)) {
    const text = segmentText(job);
    if (text) return `${text} · ${streamHost(job)}`;
  }
  if (job.detail && job.status !== 'completed') return job.detail;
  if (isStream(job)) return `${KIND_LABEL[job.kind]} · ${streamHost(job)}`;
  if (job.kind === 'torrent') {
    if (job.status === 'downloading' || job.status === 'seeding') return `Torrent · ${fmt.plural(job.peers, 'peer')} · ${fmt.plural(job.seeds, 'seed')}`;
    return job.files > 1 ? `Torrent · ${job.files} files` : 'Torrent';
  }
  const host = fmt.hostOf(job.url);
  return job.mirrors ? `${host} · ${fmt.plural(job.mirrors, 'mirror')}` : host;
}

function sizeText(job) {
  if (job.total > 0) return `${isEstimate(job) ? '~' : ''}${fmt.bytes(job.total)}`;
  return job.done > 0 ? fmt.bytes(job.done) : '';
}

function speedText(job) {
  if (job.status === 'downloading') return fmt.speed(job.rate);
  if (job.status === 'seeding') return job.upSpeed > 0 ? `↑ ${fmt.speed(job.upSpeed)}` : '';
  return '';
}

function etaText(job) {
  if (job.status === 'downloading') return fmt.duration(job.eta);
  return '';
}

function toggleAction(job) {
  if (job.choose) return { icon: 'folder', title: 'Choose files', act: 'choose' };
  if (job.status === 'completed') return { icon: 'folder', title: 'Show in folder', act: 'reveal' };
  if (RUNNING.has(job.status)) return { icon: 'pause', title: job.status === 'seeding' ? 'Stop seeding' : 'Pause', act: 'pause' };
  return { icon: 'play', title: job.status === 'error' ? 'Retry' : 'Resume', act: 'start' };
}

/* ------------------------------------------------------------------ list: filter, sort, rows */

function visibleJobs() {
  const tab = TABS.find((entry) => entry.id === state.filter) || TABS[0];
  const query = state.query.trim().toLowerCase();
  const list = state.jobs.filter((job) => {
    if (!tab.test(job)) return false;
    if (state.category === 'torrent' ? job.kind !== 'torrent' : state.category !== 'all' && job.category !== state.category) return false;
    return !query || job.name.toLowerCase().includes(query) || job.url.toLowerCase().includes(query) || (job.page || '').toLowerCase().includes(query);
  });
  const direction = state.sort.dir === 'asc' ? 1 : -1;
  const value = {
    name: (job) => job.name.toLowerCase(),
    size: (job) => job.total,
    status: (job) => STATUS[job.status].order,
    progress: (job) => progressOf(job),
    speed: (job) => job.rate,
    eta: (job) => (Number.isFinite(job.eta) ? job.eta : Infinity),
    added: (job) => job.added || job.id,
  }[state.sort.key];
  return list.sort((a, b) => {
    const left = value(a), right = value(b);
    if (left < right) return -direction;
    if (left > right) return direction;
    return a.id - b.id;
  });
}

const rowCache = new Map();

function createRow(id) {
  const element = document.createElement('div');
  element.className = 'row';
  element.setAttribute('role', 'option');
  element.dataset.id = id;
  element.innerHTML = `
    <div class="cell-name"><span class="ftype"></span><div class="name-text"><b></b><span></span></div></div>
    <div class="cell-size"></div>
    <div class="cell-status"><span class="state"></span></div>
    <div class="cell-progress"><div class="bar"><i></i></div><output></output></div>
    <div class="cell-speed"></div>
    <div class="cell-eta"></div>
    <div class="cell-actions">
      <button class="btn quiet square" type="button" data-act="toggle"></button>
      <button class="btn quiet square" type="button" data-act="more" title="More actions">${icon('more')}<span class="sr">More actions</span></button>
    </div>`;
  const entry = {
    element,
    tile: $('.ftype', element), name: $('.name-text b', element), sub: $('.name-text span', element),
    size: $('.cell-size', element), state: $('.state', element), bar: $('.bar', element), fill: $('.bar i', element),
    percent: $('output', element), speed: $('.cell-speed', element), eta: $('.cell-eta', element),
    toggle: $('[data-act="toggle"]', element), last: {},
  };
  rowCache.set(id, entry);
  return entry;
}

/** Writes a value into the DOM only when it changed since the last render. */
function put(entry, key, value, write) {
  if (entry.last[key] === value) return;
  entry.last[key] = value;
  write(value);
}

function stateMarkup(job) {
  const meta = STATUS[job.status];
  const mark = meta.icon ? icon(meta.icon) : '<i class="pulse"></i>';
  return `${mark}<span>${escapeHtml(statusWord(job))}</span>`;
}

function updateRow(entry, job) {
  const { element } = entry;
  const tile = typeTile(job);
  put(entry, 'status', job.status, (v) => { element.dataset.status = v; });
  put(entry, 'tile', `${tile.category}|${tile.label}`, () => { entry.tile.dataset.cat = tile.category; entry.tile.textContent = tile.label; });
  put(entry, 'name', job.name, (v) => { entry.name.textContent = v; entry.name.title = v; });
  put(entry, 'sub', subline(job), (v) => { entry.sub.textContent = v; entry.sub.title = v; });
  put(entry, 'size', sizeText(job), (v) => { entry.size.textContent = v; });
  put(entry, 'state', `${job.status}|${statusWord(job)}`, () => { entry.state.innerHTML = stateMarkup(job); });
  // Merging has no measurable progress: the bar sweeps like an unknown size instead of claiming a percentage.
  const unknown = (!hasProgress(job) && job.status !== 'completed') || isMerging(job);
  put(entry, 'unknown', unknown, (v) => entry.bar.classList.toggle('unknown', v));
  put(entry, 'p', progressOf(job).toFixed(4), (v) => entry.fill.style.setProperty('--p', v));
  put(entry, 'percent', percentOf(job) ? `${percentOf(job)}%` : '', (v) => { entry.percent.textContent = v; });
  put(entry, 'speed', speedText(job), (v) => { entry.speed.textContent = v; });
  put(entry, 'eta', etaText(job), (v) => { entry.eta.textContent = v; });
  const action = toggleAction(job);
  put(entry, 'toggle', `${action.icon}|${action.title}`, () => {
    entry.toggle.innerHTML = `${icon(action.icon)}<span class="sr">${action.title}</span>`;
    entry.toggle.title = action.title;
    entry.toggle.dataset.do = action.act;
  });
  put(entry, 'selected', state.selection.has(job.id), (v) => element.setAttribute('aria-selected', String(v)));
  put(entry, 'cursor', state.cursor === job.id, (v) => element.toggleAttribute('data-cursor', v));
}

let visible = [];

// The empty list shows the shape of a row without inventing any history.
const GHOST_ROW = '<div class="row ghost"><div class="cell-name"><span class="ftype"></span><div class="name-text"><b></b><span></span></div></div></div>';

function renderRows() {
  const container = $('#rows');
  visible = visibleJobs();
  const wanted = new Set(visible.map((job) => job.id));
  for (const [id, entry] of rowCache) {
    if (wanted.has(id)) continue;
    entry.element.remove();
    if (!state.byId.has(id)) rowCache.delete(id);
  }
  visible.forEach((job, index) => {
    const entry = rowCache.get(job.id) || createRow(job.id);
    updateRow(entry, job);
    // Move only rows that are out of place so running animations are not restarted.
    if (container.children[index] !== entry.element) container.insertBefore(entry.element, container.children[index] || null);
  });
  const empty = $('#empty');
  if (visible.length) { empty.hidden = true; return; }
  empty.hidden = false;
  const filtered = state.jobs.length > 0;
  const signature = filtered ? 'filtered' : root.dataset.stage === 'off' ? 'none' : 'quiet';
  if (empty.dataset.kind === signature) return;
  empty.dataset.kind = signature;
  empty.innerHTML = filtered
    ? '<h2>Nothing matches</h2><p>No download fits this search and filter.</p><button class="btn subtle" type="button" data-empty="clear">Clear search and filters</button>'
    : `<div class="ghosts" aria-hidden="true">${GHOST_ROW.repeat(3)}</div>
       <p class="quiet">Paste a link anywhere with Ctrl V, drop a .torrent file, or press Ctrl N.</p>
       ${signature === 'none' ? `<button class="btn primary" type="button" data-empty="add">${icon('plus')}Add download</button>` : ''}`;
}

function renderTabs() {
  const container = $('#tabs');
  if (!container.children.length) {
    container.innerHTML = TABS.map((tab) => `<button class="tab" type="button" role="tab" data-tab="${tab.id}">${tab.label}<span class="count">0</span></button>`).join('');
  }
  TABS.forEach((tab, index) => {
    const button = container.children[index];
    const count = state.jobs.filter(tab.test).length;
    button.setAttribute('aria-selected', String(state.filter === tab.id));
    button.lastElementChild.textContent = count;
    // Queued and Failed only earn a tab while they have something to show.
    button.hidden = (tab.id === 'queued' || tab.id === 'failed') && count === 0 && state.filter !== tab.id;
  });
  $$('#ledger-head button').forEach((button) => {
    if (button.dataset.sort === state.sort.key) button.dataset.dir = state.sort.dir;
    else delete button.dataset.dir;
  });
}

/* ------------------------------------------------------------------ stage */

const stageCard = $('#stage-card');
let stageRefs = null;

function buildStage() {
  stageCard.innerHTML = `
    <div class="now">
      <div class="now-head">
        <span class="ftype"></span>
        <div class="now-title"><h1></h1><div class="now-source"></div></div>
        <div class="now-percent"></div>
      </div>
      <dl class="now-stats"></dl>
      <p class="now-alert" hidden></p>
      <div class="now-foot">
        <div class="bar"><i></i></div>
        <div class="now-line">
          <span class="state"></span>
          <span class="now-note"></span>
          <div class="now-actions">
            <button class="btn subtle" type="button" data-stage="relink" hidden>Change link</button>
            <button class="btn subtle" type="button" data-stage="tools" hidden>Video tool settings</button>
            <button class="btn subtle" type="button" data-stage="toggle"></button>
            <button class="btn quiet square" type="button" data-stage="details" title="Details">${icon('info')}<span class="sr">Details</span></button>
            <button class="btn quiet square" type="button" data-stage="reveal" title="Show in folder">${icon('folder')}<span class="sr">Show in folder</span></button>
            <button class="btn quiet square" type="button" data-stage="more" title="More actions">${icon('more')}<span class="sr">More actions</span></button>
          </div>
        </div>
      </div>
    </div>`;
  const now = $('.now', stageCard);
  stageRefs = {
    now, tile: $('.ftype', now), title: $('h1', now), source: $('.now-source', now), percent: $('.now-percent', now),
    stats: $('.now-stats', now), alert: $('.now-alert', now), relink: $('[data-stage="relink"]', now), tools: $('[data-stage="tools"]', now), bar: $('.bar', now), fill: $('.bar i', now), state: $('.state', now), note: $('.now-note', now),
    toggle: $('[data-stage="toggle"]', now), last: {},
  };
}

function stageJob() {
  return state.byId.get(state.cursor)
    || state.jobs.find((job) => job.status === 'downloading')
    || state.jobs.find((job) => ACTIVE.has(job.status))
    || state.jobs[state.jobs.length - 1]
    || null;
}

function stat(label, value) {
  return `<div class="stat"><dt>${label}</dt><dd>${value}</dd></div>`;
}

function stageStats(job) {
  const dash = '<span aria-label="none">–</span>';
  const parts = [];
  if (job.status === 'seeding') {
    const [amount, unit] = fmt.byteParts(job.upSpeed);
    parts.push(stat('Upload', `${amount}<small>${unit}/s</small>`));
  } else if (job.status === 'downloading' && job.rate > 0) {
    const [amount, unit] = fmt.byteParts(job.rate);
    parts.push(stat('Speed', `${amount}<small>${unit}/s</small>`));
  } else parts.push(stat('Speed', dash));
  if (job.status === 'waiting') parts.push(stat('Next try', job.retryIn > 0 ? fmt.duration(job.retryIn) : 'now'));
  else parts.push(stat('Time left', job.status === 'downloading' && fmt.duration(job.eta) ? fmt.duration(job.eta) : dash));
  if (isEstimate(job)) parts.push(stat('Size', `${fmt.bytes(job.done)}<small>of ~${fmt.bytes(job.total)}</small>`));
  else if (job.total > 0 && job.done < job.total) parts.push(stat('Size', `${fmt.bytes(job.done)}<small>of ${fmt.bytes(job.total)}</small>`));
  else parts.push(stat('Size', job.total > 0 ? fmt.bytes(job.total) : job.done > 0 ? fmt.bytes(job.done) : 'Unknown'));
  if (job.kind === 'torrent') {
    parts.push(stat('Peers', ACTIVE.has(job.status) ? `${job.peers}<small>${fmt.plural(job.seeds, 'seed')}</small>` : dash));
    parts.push(stat('Uploaded', fmt.bytes(job.uploaded)));
  } else if (job.kind === 'hls') {
    const segments = segmentsOf(job);
    parts.push(stat('Segments', segments ? `${segments.done}<small>of ${segments.total}</small>` : dash));
  } else if (job.kind === 'media') {
    parts.push(stat('Format', escapeHtml(formatLabel(formatOf(job)))));
  } else {
    parts.push(stat('Connections', job.status === 'downloading' ? String(job.connections) : dash));
  }
  return parts.join('');
}

function stageNote(job) {
  if (job.status === 'error') return job.error;
  if (job.kind === 'hls' && /^segment/i.test(job.detail || '') && job.status !== 'waiting') return '';   // the Segments stat says it
  if (isMerging(job)) return MERGE_NOTE[statusWord(job)];   // the status word already names the step
  if (job.detail) return job.detail;
  if (job.status === 'completed') return job.hashVerified ? `Checksum verified · ${job.path}` : job.path;
  if (job.status === 'paused') return job.kind === 'http' && !job.resumable && job.done > 0 ? 'This server does not confirm resume; the download may restart.' : 'Kept on disk. Resume when you are ready.';
  if (job.status === 'queued') return 'Waiting for a free slot or the schedule.';
  return '';
}

/** A failed download, or one waiting out a dropped server, shows its reason where the stats would be. */
function stageAlert(job) {
  if (job.status === 'error') return job.error || 'The transfer could not be completed.';
  if (job.status === 'waiting' && job.retries > 0) return job.detail || 'The server is not answering. Your partial file is kept and Delta retries by itself.';
  return '';
}

function renderStage() {
  const job = stageJob();
  if (!job) {
    if (stageCard.dataset.mode !== 'empty') {
      stageCard.dataset.mode = 'empty';
      stageRefs = null;
      stageCard.innerHTML = `
        <div class="stage-empty">
          <h1>Your next download starts here</h1>
          <p>Paste a web link or a magnet link, or drop a .torrent file on this window.</p>
          <button class="btn primary" type="button" data-stage="add">${icon('plus')}Add download</button>
        </div>`;
    }
    return null;
  }
  if (stageCard.dataset.mode !== 'job') { stageCard.dataset.mode = 'job'; buildStage(); }
  const refs = stageRefs;
  const tile = typeTile(job);
  put(refs, 'id', job.id, () => {
    stageCard.dataset.job = job.id;
    // A different download must not make the bar slide from the previous one's progress.
    refs.fill.style.transition = 'none';
    requestAnimationFrame(() => requestAnimationFrame(() => { refs.fill.style.transition = ''; }));
  });
  put(refs, 'status', job.status, (v) => { refs.now.dataset.status = v; });
  put(refs, 'tile', `${tile.category}|${tile.label}`, () => { refs.tile.dataset.cat = tile.category; refs.tile.textContent = tile.label; });
  put(refs, 'title', job.name, (v) => { refs.title.textContent = v; refs.title.title = v; });
  const source = job.kind === 'torrent' ? (job.files > 1 ? `Torrent · ${job.files} files` : 'Torrent')
    : isStream(job) ? `${KIND_LABEL[job.kind]} · ${streamHost(job)}` : fmt.hostOf(job.url);
  const sourceIcon = job.kind === 'torrent' ? 'magnet' : job.kind === 'hls' ? 'stream' : job.kind === 'media' ? 'video' : 'link';
  put(refs, 'source', `${sourceIcon}|${source}`, () => {
    refs.source.innerHTML = `${icon(sourceIcon)}<span>${escapeHtml(source)}</span>`;
    refs.source.title = isStream(job) ? linkOf(job) : '';
  });
  const percent = percentOf(job);
  put(refs, 'percent', percent, (v) => { refs.percent.innerHTML = v ? `${v}<small>%</small>` : ''; });
  put(refs, 'stats', stageStats(job), (v) => { refs.stats.innerHTML = v; });
  put(refs, 'unknown', (!hasProgress(job) && job.status !== 'completed') || isMerging(job), (v) => refs.bar.classList.toggle('unknown', v));
  put(refs, 'p', progressOf(job).toFixed(4), (v) => refs.fill.style.setProperty('--p', v));
  put(refs, 'state', `${job.status}|${statusWord(job)}`, () => { refs.state.innerHTML = stateMarkup(job); });
  const alert = stageAlert(job);
  put(refs, 'alert', alert, (v) => {
    refs.alert.textContent = v; refs.alert.title = v;
    refs.alert.hidden = !v; refs.stats.hidden = Boolean(v); refs.note.hidden = Boolean(v);
  });
  put(refs, 'relink', Boolean(alert) && job.kind === 'http', (v) => { refs.relink.hidden = !v; });
  put(refs, 'tools', needsTool(job), (v) => { refs.tools.hidden = !v; });
  put(refs, 'note', stageNote(job), (v) => { refs.note.textContent = v; refs.note.title = v; });
  const action = job.choose ? { label: 'Choose files', icon: 'folder', act: 'choose' }
    : job.status === 'completed' ? { label: 'Open', icon: 'open', act: 'open' }
    : RUNNING.has(job.status) ? { label: job.status === 'waiting' ? 'Pause' : job.status === 'seeding' ? 'Stop seeding' : 'Pause', icon: 'pause', act: 'pause' }
    : { label: job.status === 'error' ? 'Retry' : 'Resume', icon: 'play', act: 'start' };
  put(refs, 'toggle', `${action.act}|${action.label}`, () => { refs.toggle.innerHTML = `${icon(action.icon)}${action.label}`; refs.toggle.dataset.do = action.act; });
  return job;
}

/* ------------------------------------------------------------------ scenes */

const midnight = createMidnightScene($('#scene'));
const concert = createConcert($('.concert'));
const grid = createGridScene($('#scene-grid'));

/** Everything the Grid scene draws, taken from the snapshot: the selected file's bytes as lanes, plus the queue. */
function gridModel(job) {
  const sized = state.jobs.filter((entry) => entry.total > 0);
  const totalBytes = sized.reduce((sum, entry) => sum + entry.total, 0);
  const model = {
    selected: null,
    jobs: state.jobs.map((entry) => ({
      id: entry.id, name: entry.name, status: entry.status, progress: entry.status === 'completed' ? 1 : progressOf(entry),
      known: entry.total > 0 || entry.kind === 'hls', rate: entry.rate, kind: entry.kind, category: entry.category,
    })),
    totalRate: state.jobs.reduce((sum, entry) => sum + (entry.status === 'downloading' ? entry.rate : 0), 0),
    history: state.totalHistory,
    historyCount: state.historyCount || 0,
    queueProgress: totalBytes > 0 ? sized.reduce((sum, entry) => sum + Math.min(entry.done, entry.total), 0) / totalBytes : 0,
  };
  if (!job) return model;
  const known = job.total > 0 || job.kind === 'hls';
  const progress = job.status === 'completed' ? 1 : known ? progressOf(job) : 0;
  const detail = state.detail && state.detail.job === job.id ? state.detail : null;
  let lanes = [];
  if (known) {
    if (job.kind === 'http' && detail && detail.segments && detail.segments.length) lanes = detail.segments.map((segment) => fmt.fraction(segment.done, segment.size));
    else if (job.kind === 'torrent') lanes = new Array(Math.max(1, Math.min(8, job.peers || 1))).fill(progress);
    else lanes = new Array(Math.max(1, Math.min(8, job.connections || 1))).fill(progress);
    if (job.status === 'completed') lanes = lanes.map(() => 1);
  }
  model.selected = {
    id: job.id, name: job.name, kind: job.kind, category: job.category, status: job.status, word: typeTile(job).label.toUpperCase(),
    progress, known, rate: job.rate, upRate: job.status === 'seeding' ? job.upSpeed || 0 : 0, lanes, detail: job.detail || '',
  };
  return model;
}

const ocean = createOceanScene($('#scene-ocean'));

/** The Ocean Drive model: the selected job, every job, and the totals, all straight from the snapshot. */
function oceanModel(job, lanes) {
  const known = (entry) => entry.total > 0 || entry.kind === 'hls';
  const doneOf = (entry) => (entry.status === 'completed' ? 1 : progressOf(entry));
  const jobs = state.jobs.map((entry) => ({ id: entry.id, name: entry.name, status: entry.status, progress: doneOf(entry), known: known(entry), rate: entry.rate || 0, kind: entry.kind, category: entry.category }));
  let selected = null;
  if (job) {
    selected = { id: job.id, name: job.name, kind: job.kind, category: job.category, status: job.status, progress: doneOf(job), known: known(job),
      rate: job.rate || 0, upRate: job.status === 'seeding' ? job.upSpeed || 0 : 0, detail: job.detail || '',
      // The engine still says 'downloading' while ffmpeg converts or merges: the blade names the real step, like the card.
      phase: isMerging(job) ? statusWord(job).toLowerCase() : '',
      // Torrents and streams carry no per-segment data: every lane sits at the job's progress.
      lanes: job.kind === 'torrent' ? new Array(Math.max(1, lanes.length)).fill(doneOf(job)) : lanes };
  }
  const totalRate = state.jobs.reduce((sum, entry) => sum + (entry.status === 'downloading' ? entry.rate || 0 : 0), 0);
  const sized = state.jobs.filter(known);
  const total = sized.reduce((sum, entry) => sum + (entry.kind === 'hls' && entry.segments ? entry.segments.total : entry.total), 0);
  const done = sized.reduce((sum, entry) => sum + (entry.kind === 'hls' && entry.segments ? entry.segments.done : entry.status === 'completed' ? entry.total : entry.done), 0);
  return { selected, jobs, totalRate, history: state.totalHistory, queueProgress: total > 0 ? Math.min(1, done / total) : 0 };
}


function updateScenes(job) {
  const moving = state.jobs.some((entry) => entry.status === 'downloading' && entry.rate > 0);
  concert.update({ active: moving, history: state.totalHistory });
  grid.update(gridModel(job));
  if (!job) { midnight.update({ active: false, done: false, failed: false, progress: 0, lanes: [], rate: 0 }); ocean.update(oceanModel(null, [])); return; }
  let lanes;
  const detail = state.detail && state.detail.job === job.id ? state.detail : null;
  if (job.kind === 'http' && detail && detail.segments && detail.segments.length) lanes = detail.segments.map((segment) => fmt.fraction(segment.done, segment.size));
  else if (job.kind === 'torrent') lanes = new Array(Math.max(1, Math.min(8, job.peers || 1))).fill(0);
  else lanes = new Array(Math.max(1, job.connections || 1)).fill(progressOf(job));
  midnight.update({
    active: job.status === 'downloading' && job.rate > 0,
    done: job.status === 'completed' || job.status === 'seeding',
    failed: job.status === 'error',
    progress: job.status === 'completed' ? 1 : progressOf(job),
    lanes,
    rate: job.rate,
  });
  ocean.update(oceanModel(job, lanes));
}

function applyMotion() {
  const full = root.dataset.motion !== 'reduced' && !document.hidden && root.dataset.stage !== 'off'
    && getComputedStyle($('#stage')).display !== 'none'
    && !document.querySelector('dialog[open]')
    && !window.matchMedia('(prefers-reduced-motion: reduce)').matches;
  midnight.setRunning(full && root.dataset.theme === 'midnight');
  concert.setRunning(full && root.dataset.theme === 'caramella');
  grid.setRunning(full && root.dataset.theme === 'grid');
  ocean.setRunning(full && root.dataset.theme === 'ocean');
}

/* ------------------------------------------------------------------ inspector */

const INSPECTOR_TABS = {
  http: [['overview', 'Overview'], ['connections', 'Connections'], ['sources', 'Sources']],
  torrent: [['overview', 'Overview'], ['files', 'Files'], ['peers', 'Peers'], ['trackers', 'Trackers']],
  // Streams have no connection lanes or mirrors to list, so they only get the overview.
  hls: [['overview', 'Overview']],
  media: [['overview', 'Overview']],
};

function fact(label, value) {
  return `<dt>${label}</dt><dd>${value}</dd>`;
}

function copyButton(act = 'copy') {
  return `<button class="btn subtle" type="button" data-inspect="${act}">Copy</button>`;
}

function inspectorOverview(job, detail) {
  const rows = [];
  const mono = (text) => `<span class="mono">${escapeHtml(text)}</span>`;
  if (job.kind === 'media') {
    rows.push(fact('Page', `${mono(linkOf(job))}${copyButton()}<button class="btn subtle" type="button" data-inspect="open-page">Open</button>`));
    if (job.url && job.url !== linkOf(job)) rows.push(fact('Link', mono(job.url)));
  } else if (job.kind === 'hls') {
    rows.push(fact('Stream', `${mono(job.url)}${copyButton()}`));
    if (job.page) rows.push(fact('Page', `${mono(job.page)}<button class="btn subtle" type="button" data-inspect="open-page">Open</button>`));
  } else {
    const linkLabel = job.kind === 'torrent' ? (job.url.startsWith('magnet:') ? 'Magnet' : 'Torrent') : 'Link';
    const linkValue = job.kind === 'torrent' && !job.url.startsWith('magnet:') ? escapeHtml(job.name) : mono(job.url);
    rows.push(fact(linkLabel, `${linkValue}${copyButton()}`));
  }
  rows.push(fact('Saved to', `${escapeHtml(job.path)}<button class="btn subtle" type="button" data-inspect="reveal">Show in folder</button>`));
  // A stream's segment progress has its own row below, so the status line does not repeat it.
  const problem = job.status === 'error' ? job.error : job.kind === 'hls' && job.status !== 'waiting' && /^segment/i.test(job.detail || '') ? '' : job.detail;
  const toolButton = needsTool(job) ? '<button class="btn subtle" type="button" data-inspect="tools">Open video tool settings</button>' : '';
  const statusText = isMerging(job) ? escapeHtml(job.detail) : `${escapeHtml(statusWord(job))}${problem ? ` · ${escapeHtml(problem)}` : ''}`;
  rows.push(fact('Status', `${statusText}${toolButton}`));
  rows.push(fact('Added', escapeHtml(fmt.dateTime(job.added))));
  if (job.kind === 'http') {
    rows.push(fact('Resume', job.status === 'completed' ? 'Not needed' : job.resumable ? 'Supported. Safe to pause or lose the connection.' : job.done > 0 || job.status === 'downloading' ? 'Not confirmed by this server. An interruption restarts the file.' : 'Checked when the download starts.'));
    if (job.hasHash) rows.push(fact('Checksum', job.hashVerified ? 'Verified' : `Will be verified when the file is complete <span class="mono">${escapeHtml(detail?.expectedHash || '')}</span>`));
  } else if (job.kind === 'hls') {
    const segments = segmentsOf(job);
    if (segments) rows.push(fact('Segments', job.status === 'completed' ? `${segments.total} joined into one file` : `${segments.done} of ${segments.total} saved · size is an estimate until the last one`));
    if (formatOf(job) !== 'best') rows.push(fact('Quality', escapeHtml(`Up to ${job.format}, the largest picture in the playlist that fits`)));
    rows.push(fact('Resume', job.status === 'completed' ? 'Not needed' : 'Finished segments are kept. Pausing or losing the connection continues from the next one.'));
  } else if (job.kind === 'media') {
    const mp3 = formatOf(job) === 'mp3';
    const format = formatOf(job);
    rows.push(fact('Format', escapeHtml(mp3 ? 'MP3 audio with the title, artist and cover art' : format === 'best' ? 'Best picture and sound the site offers' : `Up to ${format}, the largest size that fits`)));
    rows.push(fact('Tool', mp3 ? 'yt-dlp, with ffmpeg making the MP3' : 'yt-dlp, with ffmpeg joining video and sound'));
    rows.push(fact('Resume', job.status === 'completed' ? 'Not needed' : 'The part already saved is kept and continued.'));
  } else {
    if (detail?.infoHash) rows.push(fact('Info hash', `<span class="mono">${escapeHtml(detail.infoHash)}</span>`));
    const ratio = job.done > 0 ? (job.uploaded / job.done).toFixed(2) : '0.00';
    rows.push(fact('Shared', `${fmt.bytes(job.uploaded)} uploaded · ratio ${ratio}`));
  }
  let pieces = '';
  if (job.kind === 'torrent' && detail?.pieces?.length) {
    pieces = `<div class="pieces" aria-label="Piece map">${detail.pieces.map((value) => `<i${value >= 255 ? ' data-done' : value > 0 ? ' data-part' : ''}></i>`).join('')}</div>`;
  }
  return `<dl class="facts">${rows.join('')}</dl>${pieces}`;
}

function inspectorConnections(job, detail) {
  const segments = detail?.segments || [];
  if (!segments.length || !(job.total > 0)) return '<p class="note">Connections appear once the download has started and the server reported the file size.</p>';
  return `<div class="lanes">${segments.map((segment, index) => `
    <div class="lane" data-status="${segment.done >= segment.size ? 'completed' : job.status}">
      <b>${String(index + 1).padStart(2, '0')}</b>
      <div class="bar"><i style="--p:${fmt.fraction(segment.done, segment.size).toFixed(4)}"></i></div>
      <span>${fmt.bytes(segment.done)} of ${fmt.bytes(segment.size)}</span>
    </div>`).join('')}</div>`;
}

function inspectorSources(job, detail) {
  const mirrors = (detail?.mirrorList || '').split('\n').filter(Boolean);
  const sources = [job.url, ...mirrors];
  const rows = sources.map((url, index) => `
    <tr><td>${index === 0 ? 'Original' : `Mirror ${index}`}</td><td class="wide"><span class="mono">${escapeHtml(url)}</span></td>
    <td>${index === job.mirrorIndex && job.status !== 'completed' ? 'In use' : ''}</td></tr>`).join('');
  const change = job.status === 'completed' ? '' : `<p class="note" style="margin-top:12px">If this server stops answering, Delta keeps the partial file and retries by itself, moving to the next source when there is one.
    <button class="btn subtle" type="button" data-inspect="relink" style="margin-left:8px;height:28px">Change link or mirrors</button></p>`;
  return `<table class="table"><thead><tr><th>Source</th><th>Address</th><th></th></tr></thead><tbody>${rows}</tbody></table>${change}`;
}

function inspectorPeers(job, detail) {
  const peers = detail?.peers || [];
  if (!peers.length) return `<p class="note">${ACTIVE.has(job.status) ? 'No peers connected yet. Delta keeps asking trackers and the DHT.' : 'Peers are listed while the torrent is running.'}</p>`;
  return `<table class="table"><thead><tr><th class="wide">Address</th><th>Client</th><th class="num">Has</th><th class="num">Down</th><th class="num">Up</th></tr></thead><tbody>${peers.map((peer) => `
    <tr><td class="wide mono">${escapeHtml(peer.address)}</td><td>${escapeHtml(peer.client || 'Unknown')}</td><td class="num">${peer.percent}%</td>
    <td class="num">${fmt.speed(peer.down) || '–'}</td><td class="num">${fmt.speed(peer.up) || '–'}</td></tr>`).join('')}</tbody></table>`;
}

function inspectorTrackers(job, detail) {
  const trackers = detail?.trackers || [];
  if (!trackers.length) return '<p class="note">This torrent lists no trackers. Peers are found through the DHT.</p>';
  const words = ['Not contacted yet', 'Working', 'Not answering'];
  return `<table class="table"><thead><tr><th class="wide">Tracker</th><th>State</th><th class="num">Peers</th><th>Message</th></tr></thead><tbody>${trackers.map((tracker) => `
    <tr><td class="wide mono">${escapeHtml(tracker.url)}</td><td>${words[tracker.state] || ''}</td><td class="num">${tracker.state === 1 ? tracker.peers : ''}</td><td>${escapeHtml(tracker.message)}</td></tr>`).join('')}</tbody></table>`;
}

/** The file list keeps its DOM between updates so a click on a checkbox is never lost to a re-render. */
function renderFiles(body, job, detail) {
  const files = detail?.files || [];
  if (!files.length) {
    body.innerHTML = `<p class="note">${job.files ? 'Reading the file list…' : 'The file list arrives with the torrent details from the first peers.'}</p>`;
    return;
  }
  const key = `files|${job.id}|${files.length}`;
  if (body.dataset.key !== key) {
    body.dataset.key = key;
    body.innerHTML = `<table class="table"><thead><tr><th>File</th><th>Size</th><th>Progress</th></tr></thead><tbody>${files.map((file, index) => `
      <tr data-index="${index}"><td class="wide"><label><input type="checkbox" data-file="${index}"><span title="${escapeHtml(file.path)}">${escapeHtml(file.path)}</span></label></td>
      <td>${fmt.bytes(file.size)}</td><td><div class="bar thin"><i></i></div><output></output></td></tr>`).join('')}</tbody></table>`;
  }
  $$('tbody tr', body).forEach((row, index) => {
    const file = files[index];
    if (!file) return;
    const box = $('input', row);
    if (document.activeElement !== box) box.checked = Boolean(file.wanted);
    row.dataset.status = file.done >= file.size ? 'completed' : file.wanted ? job.status : 'paused';
    $('.bar i', row).style.setProperty('--p', fmt.fraction(file.done, file.size).toFixed(4));
    $('output', row).textContent = file.wanted ? `${fmt.percentText(file.done, file.size || 1)}%` : 'Skipped';
  });
}

function renderInspector() {
  const panel = $('#inspector');
  const job = state.byId.get(state.cursor);
  if (!job || !state.inspectorOpen) { panel.hidden = true; root.dataset.inspector = 'off'; return; }
  panel.hidden = false;
  root.dataset.inspector = 'on';
  const tabs = INSPECTOR_TABS[job.kind] || INSPECTOR_TABS.http;
  if (!tabs.some(([id]) => id === state.inspectorTab)) state.inspectorTab = 'overview';
  const bar = $('#inspector-tabs');
  const tabKey = `${job.kind}|${state.inspectorTab}`;
  if (bar.dataset.key !== tabKey) {
    bar.dataset.key = tabKey;
    bar.innerHTML = tabs.map(([id, label]) => `<button class="tab" type="button" role="tab" data-itab="${id}" aria-selected="${id === state.inspectorTab}">${label}</button>`).join('');
  }
  const body = $('#inspector-body');
  const detail = state.detail && state.detail.job === job.id ? state.detail : null;
  if (state.inspectorTab === 'files') { renderFiles(body, job, detail); return; }
  const html = {
    overview: inspectorOverview, connections: inspectorConnections, sources: inspectorSources,
    peers: inspectorPeers, trackers: inspectorTrackers,
  }[state.inspectorTab](job, detail);
  // Skip identical markup so text selections and hover states survive the refresh.
  if (body.dataset.key === html) return;
  body.dataset.key = html;
  const scroll = body.scrollTop;
  body.innerHTML = html;
  body.scrollTop = scroll;
}

/* ------------------------------------------------------------------ status bar */

function renderStatus(reply) {
  const down = state.jobs.reduce((sum, job) => sum + (job.status === 'downloading' ? job.rate : 0), 0);
  const up = state.jobs.reduce((sum, job) => sum + (job.kind === 'torrent' ? job.upSpeed || 0 : 0), 0);
  $('#status-down b').textContent = fmt.speed(down) || '0 B/s';
  $('#status-up').hidden = !(up > 0);
  $('#status-up b').textContent = fmt.speed(up);
  $('#status-folder').textContent = `Saving to ${state.downloadDir}`;
  $('#status-free').textContent = reply && reply.diskFree ? `${fmt.bytes(reply.diskFree)} free` : '';
  const active = state.jobs.filter((job) => ACTIVE.has(job.status)).length;
  const notes = [];
  if (active) notes.push(`${active} active`);
  if (reply && reply.speedLimit > 0) notes.push(`Limit ${fmt.bytes(reply.speedLimit * 1024)}/s`);
  $('#status-note').textContent = notes.join(' · ');
  $('#btn-resume-all').disabled = !state.jobs.some((job) => ['paused', 'queued', 'error'].includes(job.status));
  $('#btn-pause-all').disabled = !state.jobs.some((job) => RUNNING.has(job.status));
}

/* ------------------------------------------------------------------ snapshot loop */

function applySnapshot(reply) {
  const seen = new Set();
  const finished = [];
  for (const job of reply.jobs) {
    seen.add(job.id);
    const previous = state.byId.get(job.id);
    const smooth = previous ? previous.rate : 0;
    job.rate = job.status === 'downloading' ? (smooth > 0 ? smooth * 0.55 + job.speed * 0.45 : job.speed) : 0;
    job.eta = job.rate > 0 && job.total > job.done ? (job.total - job.done) / job.rate : NaN;
    if (state.primed && previous && previous.status !== 'completed' && previous.status !== 'seeding' && (job.status === 'completed' || job.status === 'seeding')) finished.push(job);
    state.byId.set(job.id, job);
  }
  for (const id of [...state.byId.keys()]) {
    if (seen.has(id)) continue;
    state.byId.delete(id);
    state.selection.delete(id);
    if (state.cursor === id) state.cursor = null;
  }
  state.jobs = reply.jobs;
  state.downloadDir = reply.downloadDir || state.downloadDir;
  state.primed = true;
  finished.forEach((job) => toast(`Finished: ${job.name}`, { kind: 'ok', action: { label: 'Show', run: () => run('reveal', { job: job.id }) } }));
  renderAll(reply);
}

let lastReply = null;

function renderAll(reply = lastReply) {
  lastReply = reply;
  renderTabs();
  renderRows();
  const job = renderStage();
  updateScenes(job);
  renderInspector();
  renderStatus(reply);
  followPicker();
}

let refreshing = false;

async function refresh() {
  if (refreshing) return;
  refreshing = true;
  try {
    applySnapshot(await call('snapshot'));
  } catch (error) { /* the next tick tries again */ }
  refreshing = false;
}

async function refreshDetail() {
  const job = state.byId.get(state.cursor) || stageJob();
  if (!job) { state.detail = null; return; }
  try {
    state.detail = await call('detail', { job: job.id });
    renderInspector();
  } catch (error) { state.detail = null; }
}

function sampleHistory() {
  const down = state.jobs.reduce((sum, job) => sum + (job.status === 'downloading' ? job.rate : 0), 0);
  state.historyCount = (state.historyCount || 0) + 1;
  state.totalHistory.push(down);
  if (state.totalHistory.length > 60) state.totalHistory.shift();
}

/* ------------------------------------------------------------------ selection and actions */

function select(id, { shiftKey = false, ctrlKey = false } = {}) {
  if (shiftKey && state.cursor != null) {
    const ids = visible.map((job) => job.id);
    const from = ids.indexOf(state.cursor), to = ids.indexOf(id);
    if (from >= 0 && to >= 0) {
      state.selection = new Set(ids.slice(Math.min(from, to), Math.max(from, to) + 1));
      state.cursor = id;
    }
  } else if (ctrlKey) {
    if (state.selection.has(id)) state.selection.delete(id); else state.selection.add(id);
    state.cursor = id;
  } else {
    state.selection = new Set([id]);
    state.cursor = id;
  }
  state.detail = state.detail && state.detail.job === state.cursor ? state.detail : null;
  renderAll();
  refreshDetail();
}

function clearSelection() {
  state.selection.clear();
  state.cursor = null;
  renderAll();
}

async function jobsCommand(cmd, ids) {
  if (!ids.length) return;
  await run(cmd, { ids });
  refresh();
}

function toggleJobs(ids) {
  const jobs = ids.map((id) => state.byId.get(id)).filter(Boolean);
  const pausable = jobs.filter((job) => RUNNING.has(job.status)).map((job) => job.id);
  const waiting = jobs.find((job) => job.choose);
  if (waiting && jobs.length === 1) { openPicker(waiting.id); return; }
  const startable = jobs.filter((job) => !job.choose && !RUNNING.has(job.status) && job.status !== 'completed').map((job) => job.id);
  if (pausable.length) jobsCommand('pause', pausable);
  else jobsCommand('start', startable);
}

let confirmed = null;   // what the confirmation dialog does when its action button is pressed

function confirmRemove(ids) {
  const jobs = ids.map((id) => state.byId.get(id)).filter(Boolean);
  if (!jobs.length) return;
  const unfinished = jobs.filter((job) => job.status !== 'completed' && job.status !== 'seeding').length;
  $('#confirm-title').textContent = jobs.length === 1 ? 'Remove this download?' : `Remove ${jobs.length} downloads?`;
  const name = jobs.length === 1 ? `“${jobs[0].name}” leaves the list.` : 'They leave the list.';
  $('#confirm-text').textContent = `${name} Finished files stay on disk.${unfinished ? ` Data already downloaded for ${unfinished === 1 ? 'the unfinished one' : `the ${unfinished} unfinished ones`} is deleted.` : ''}`;
  $('#confirm-ok').textContent = 'Remove';
  confirmed = () => jobsCommand('remove', jobs.map((job) => job.id));
  showDialog($('#dlg-confirm'));
}

async function perform(action, id, anchor) {
  const job = state.byId.get(id);
  if (!job) return;
  if (action === 'toggle') action = anchor?.dataset.do || toggleAction(job).act;
  if (action === 'pause' || action === 'start') await jobsCommand(action, [id]);
  else if (action === 'reveal') await run('reveal', { job: id });
  else if (action === 'open') await run('open', { job: id });
  else if (action === 'copy') { if (await run('copy', { text: linkOf(job) })) toast('Link copied', { kind: 'ok', timeout: 2200 }); }
  else if (action === 'open-page') await run('openUrl', { url: linkOf(job) });
  else if (action === 'tools') openSettings(TOOLS_PANE);
  else if (action === 'choose') openPicker(id);
  else if (action === 'relink') openLinkDialog(job);
  else if (action === 'details') toggleDetails(id);
  else if (action === 'remove') confirmRemove([id]);
  else if (action === 'more') {
    if (!state.selection.has(id)) select(id);
    const box = anchor.getBoundingClientRect();
    openMenu(box.right - 216, box.bottom + 4, [...state.selection]);
  }
}

function setInspector(open) {
  state.inspectorOpen = open;
  store.set('delta-inspector', open ? 'on' : 'off');
  renderInspector();
  applyMotion();   // short windows hide the stage while the details are open
  if (open) rowCache.get(state.cursor)?.element.scrollIntoView({ block: 'nearest' });
}

/** Shows the details panel for a download, or hides it when it already shows that download. */
function toggleDetails(id) {
  const showing = state.inspectorOpen && state.cursor === id;
  if (state.cursor !== id) select(id);
  setInspector(!showing);
  if (!showing) refreshDetail();
}

/* ------------------------------------------------------------------ context menu */

const menu = $('#menu');
let menuOpener = null;   // what had the focus when the menu opened

function closeMenu() { menu.hidden = true; }

/** Closes the menu by keyboard or by choosing an entry: the focus goes back to what opened it
 *  instead of staying on a hidden entry, so a keyboard user keeps their place. */
function dismissMenu() {
  const owned = menu.contains(document.activeElement);
  closeMenu();
  if (owned && menuOpener && menuOpener.isConnected) menuOpener.focus();
}

function openMenu(x, y, ids) {
  const jobs = ids.map((id) => state.byId.get(id)).filter(Boolean);
  if (!jobs.length) return;
  const single = jobs.length === 1 ? jobs[0] : null;
  const items = [];
  const add = (label, glyph, action, options = {}) => items.push({ label, glyph, action, ...options });
  if (jobs.some((job) => RUNNING.has(job.status))) add('Pause', 'pause', () => jobsCommand('pause', jobs.filter((job) => RUNNING.has(job.status)).map((job) => job.id)));
  const startable = jobs.filter((job) => !job.choose && !RUNNING.has(job.status) && job.status !== 'completed');
  if (single && single.choose) add('Choose files', 'folder', () => openPicker(single.id));
  if (startable.length) add(startable.every((job) => job.status === 'error') ? 'Retry' : 'Resume', 'play', () => jobsCommand('start', startable.map((job) => job.id)));
  if (single && single.status === 'waiting') add('Retry now', 'refresh', () => jobsCommand('start', [single.id]));
  if (single) {
    items.push(null);
    if (single.status === 'completed' || single.status === 'seeding') add('Open', 'open', () => perform('open', single.id));
    add('Details', 'info', () => { if (state.cursor !== single.id) select(single.id); setInspector(true); refreshDetail(); });
    add('Show in folder', 'folder', () => perform('reveal', single.id));
    add(single.kind === 'torrent' ? 'Copy magnet or name' : single.kind === 'media' ? 'Copy page link' : 'Copy link', 'copy', () => perform('copy', single.id));
    if (single.kind === 'http' && single.status !== 'completed') add('Change link or mirrors', 'layers', () => openLinkDialog(single));
    if (needsTool(single)) add('Video tool settings', 'settings', () => openSettings(TOOLS_PANE));
  }
  items.push(null);
  add(jobs.length === 1 ? 'Remove from list' : `Remove ${jobs.length} downloads`, 'trash', () => confirmRemove(jobs.map((job) => job.id)), { danger: true });
  menu.innerHTML = '';
  items.forEach((item, index) => {
    if (!item) { if (index && items[index - 1]) menu.append(document.createElement('hr')); return; }
    const button = document.createElement('button');
    button.type = 'button';
    button.setAttribute('role', 'menuitem');
    if (item.danger) button.className = 'danger';
    button.innerHTML = `${icon(item.glyph)}${escapeHtml(item.label)}`;
    button.addEventListener('click', () => { dismissMenu(); item.action(); });
    menu.append(button);
  });
  if (!menu.contains(document.activeElement)) menuOpener = document.activeElement;
  menu.hidden = false;
  const box = menu.getBoundingClientRect();
  menu.style.left = `${Math.max(8, Math.min(x, window.innerWidth - box.width - 8))}px`;
  menu.style.top = `${Math.max(8, Math.min(y, window.innerHeight - box.height - 8))}px`;
  menu.querySelector('button')?.focus();
}

/* ------------------------------------------------------------------ dialogs */

function showDialog(dialog) {
  closeMenu();
  if (!dialog.open) dialog.showModal();
  applyMotion();
}

function showError(element, message) {
  element.textContent = message || '';
  element.hidden = !message;
  // A missing video tool is fixed in Settings, so the add dialog offers the way there.
  if (element.id === 'add-error') $('#add-tools-row').hidden = !(message && TOOL_HINT.test(message));
}

// ---- files and folders (the add dialog and the picker)

/** Checkboxes for a torrent's files, grouped into the folders their paths name. data-pick is the file's index. */
function fileTree(files) {
  const top = { folders: new Map(), entries: [], size: 0 };
  files.forEach((file, index) => {
    const parts = file.path.split(/[\\/]/).filter(Boolean);
    const name = parts.pop() || file.path;
    let folder = top;
    for (const part of parts) {
      let next = folder.folders.get(part);
      if (!next) { next = { name: part, folders: new Map(), entries: [], size: 0 }; folder.folders.set(part, next); folder.entries.push(next); }
      next.size += file.size;
      folder = next;
    }
    folder.entries.push({ name, index, size: file.size, path: file.path, wanted: file.wanted !== false });
  });
  const draw = (folder) => folder.entries.map((entry) => (entry.folders
    ? `<details open><summary>${icon('chevron-down')}<input type="checkbox" data-folder checked aria-label="Everything in ${escapeHtml(entry.name)}"><span>${escapeHtml(entry.name)}</span><small>${fmt.bytes(entry.size)}</small></summary><div class="inside">${draw(entry)}</div></details>`
    : `<label><input type="checkbox" data-pick="${entry.index}"${entry.wanted ? ' checked' : ''}><span title="${escapeHtml(entry.path)}">${escapeHtml(entry.name)}</span><small>${fmt.bytes(entry.size)}</small></label>`)).join('');
  return draw(top);
}

/** Keeps folder boxes in step with their files after one box changed. */
function syncTree(scope, changed) {
  if (changed.hasAttribute('data-folder')) changed.closest('details').querySelectorAll('input').forEach((box) => { box.checked = changed.checked; box.indeterminate = false; });
  [...scope.querySelectorAll('details')].reverse().forEach((folder) => {
    const boxes = [...folder.querySelectorAll('[data-pick]')], on = boxes.filter((box) => box.checked).length;
    const head = folder.querySelector('summary [data-folder]');
    head.checked = on > 0 && on === boxes.length;
    head.indeterminate = on > 0 && on < boxes.length;
  });
}

// ---- the picker: a magnet or .torrent that arrived waits here until the files are chosen
const pickDialog = $('#dlg-pick');
let pick = null;              // { id, files: [] once the list is known }
const pickLater = new Set();  // closed without an answer: the row still offers "Choose files"

function openPicker(id) {
  const job = state.byId.get(id);
  if (!job || !job.choose) return;
  pickLater.delete(id);
  pick = { id, files: null, loading: false };
  $('#pick-name').textContent = job.name;
  $('#pick-name').title = job.name;
  $('#pick-tree').innerHTML = '';
  $('#pick-dir').textContent = job.path ? `Saves to ${job.path}` : '';
  paintPicker(job);
  showDialog(pickDialog);
  loadPicker();
}

function paintPicker(job) {
  const known = Boolean(pick.files);
  $('#pick-wait').hidden = known;
  $('#pick-tools').hidden = !known || pick.files.length < 2;
  $('#pick-tree').hidden = !known;
  $('#pick-wait-text').textContent = job.status === 'error' ? job.error : job.status === 'paused' ? 'Paused before the file list arrived.' : `${job.detail || 'Getting the file list'}. Nothing is downloaded until you choose.`;
  $('#pick-start').textContent = known ? 'Download' : 'Download everything';
  $('#pick-paused').hidden = !known;
  if (!known) { $('#pick-summary').textContent = 'Magnet link'; $('#pick-start').disabled = false; return; }
  const boxes = $$('#pick-tree [data-pick]');
  const chosen = boxes.filter((box) => box.checked);
  const size = chosen.reduce((sum, box) => sum + pick.files[box.dataset.pick].size, 0);
  $('#pick-summary').textContent = `${chosen.length} of ${fmt.plural(boxes.length, 'file')} · ${fmt.bytes(size)}`;
  $('#pick-start').disabled = $('#pick-paused').disabled = chosen.length === 0;
}

async function loadPicker() {
  if (!pick || pick.files || pick.loading) return;
  const wanted = pick;
  wanted.loading = true;
  try {
    const detail = await call('detail', { job: wanted.id });
    if (pick === wanted && detail.files && detail.files.length) {
      wanted.files = detail.files;
      $('#pick-tree').innerHTML = fileTree(detail.files);
      syncTree($('#pick-tree'), $('#pick-tree'));
      const job = state.byId.get(wanted.id);
      if (job) { $('#pick-name').textContent = job.name; paintPicker(job); }
    }
  } catch (error) { /* the next snapshot tries again */ }
  wanted.loading = false;
}

/** Runs with every snapshot: opens the picker for a newcomer, fills it in, and drops it when its job is gone. */
function followPicker() {
  if (pickDialog.open && pick) {
    const job = state.byId.get(pick.id);
    if (!job || !job.choose) { pick = null; pickDialog.close(); return; }
    paintPicker(job);
    loadPicker();
    return;
  }
  if (document.querySelector('dialog[open]')) return;
  const next = state.jobs.find((job) => job.choose && !pickLater.has(job.id));
  if (next) openPicker(next.id);
}

async function answerPicker(start) {
  if (!pick) return;
  const { id } = pick;
  const skip = $$('#pick-tree [data-pick]').filter((box) => !box.checked).map((box) => Number(box.dataset.pick));
  pick = null;
  pickDialog.close();
  await run('chooseFiles', { job: id, skip, start });
  await refresh();
  if (state.byId.has(id)) select(id);
}

// ---- add download
const addDialog = $('#dlg-add');
let addTorrent = null;   // { source: { file } | { data }, info }

function parseLinks(text) {
  const web = [], magnets = [], unknown = [];
  text.split(/\r?\n/).map((line) => line.trim()).filter(Boolean).forEach((line) => {
    if (/^https?:\/\/\S+$/i.test(line)) web.push(line);
    else if (/^magnet:\?\S+$/i.test(line)) magnets.push(line);
    else unknown.push(line);
  });
  return { web, magnets, unknown };
}

/** A link whose path ends in .m3u8 is a stream playlist (the query string does not count). */
function isPlaylist(url) {
  try { return new URL(url).pathname.toLowerCase().endsWith('.m3u8'); } catch (error) { return false; }
}

/** What a single web link will be added as: a file, a page video (yt-dlp) or a stream playlist. */
function addKind(web) {
  if (web.length !== 1) return 'file';
  if (isPlaylist(web[0])) return 'hls';
  return $('[name="add-kind"]:checked')?.value === 'media' ? 'media' : 'file';
}

function updateAddForm() {
  const { web, magnets, unknown } = parseLinks($('#add-links').value);
  const parts = [];
  const playlists = web.filter(isPlaylist).length;
  if (web.length - playlists) parts.push(fmt.plural(web.length - playlists, 'web link'));
  if (playlists) parts.push(fmt.plural(playlists, 'stream playlist'));
  if (magnets.length) parts.push(fmt.plural(magnets.length, 'magnet link'));
  if (unknown.length) parts.push(`${fmt.plural(unknown.length, 'line')} not recognised`);
  $('#add-summary').textContent = parts.length ? parts.join(' · ') : 'Web links (http, https) and magnet links are recognised automatically.';
  const singleWeb = web.length === 1 && !magnets.length && !unknown.length && !addTorrent;
  const kind = singleWeb ? addKind(web) : 'file';
  // The video-page choice only makes sense for exactly one web link; a playlist link is recognised by itself.
  $('#add-kind-field').hidden = !singleWeb;
  $('#add-kind-choice').hidden = kind === 'hls';
  $('#add-kind-hint').hidden = kind !== 'hls';
  $('#add-kind-label').textContent = kind === 'hls' ? 'Stream playlist (.m3u8)' : 'This link is';
  // Stream playlists and page videos can be capped to a picture height or saved as MP3 (2.2).
  $('#add-format-field').hidden = !(playlists + (singleWeb && kind === 'media' ? 1 : 0));
  $('#add-format-hint').textContent = formatHint($('#add-format').value);
  $('#add-name-field').hidden = !singleWeb;
  $('#add-name-label').textContent = kind === 'file' ? 'File name' : 'Title';
  $('#add-name').placeholder = kind === 'file' ? 'Keep the name the server suggests' : 'Keep the title the stream or page gives';
  $('#add-more').hidden = !singleWeb || kind !== 'file';
  const ready = Boolean(addTorrent) || ((web.length || magnets.length) && !unknown.length);
  $('#add-start').disabled = !ready;
  $('#add-paused').disabled = !ready;
}

function renderAddTorrent() {
  const card = $('#add-torrent');
  if (!addTorrent) { card.hidden = true; card.innerHTML = ''; updateAddForm(); return; }
  const { info } = addTorrent;
  card.hidden = false;
  const files = info.files || [];
  const more = info.fileCount > files.length ? `<p class="hint" style="padding:6px 0">…and ${info.fileCount - files.length} more files, all selected.</p>` : '';
  card.innerHTML = `
    <div class="torrent-head">
      <span class="ftype" data-cat="torrent">tor</span>
      <div><b title="${escapeHtml(info.name)}">${escapeHtml(info.name)}</b><span id="add-torrent-summary"></span></div>
      <button class="btn quiet square" type="button" id="add-torrent-remove" title="Remove this torrent">${icon('x')}<span class="sr">Remove this torrent</span></button>
    </div>
    ${files.length > 1 ? `<div class="torrent-files">${fileTree(files)}${more}</div>` : ''}`;
  updateTorrentSummary();
  updateAddForm();
}

function updateTorrentSummary() {
  if (!addTorrent) return;
  const files = addTorrent.info.files || [];
  const boxes = $$('#add-torrent [data-pick]');
  let size = addTorrent.info.size, count = addTorrent.info.fileCount;
  boxes.forEach((box) => { if (!box.checked) { size -= files[box.dataset.pick].size; count -= 1; } });
  $('#add-torrent-summary').textContent = `${fmt.plural(count, 'file')} · ${fmt.bytes(size)}`;
  $('#add-start').disabled = $('#add-paused').disabled = count === 0;
}

async function loadTorrent(source) {
  try {
    const info = await call('inspectTorrent', source);
    addTorrent = { source, info };
    showError($('#add-error'), '');
    renderAddTorrent();
  } catch (error) {
    showError($('#add-error'), error.message);
  }
}

function openAdd({ text = '', torrent = null } = {}) {
  $('#add-links').value = text;
  $('#add-dir').value = state.settings?.downloadDir || state.downloadDir;
  $('#add-name').value = '';
  $('#add-hash').value = '';
  $('#add-mirrors').value = '';
  $('#add-connections').value = '0';
  $('#add-more').open = false;
  $$('[name="add-kind"]').forEach((radio) => { radio.checked = radio.value === 'file'; });
  $('#add-format').value = 'best';
  showError($('#add-error'), '');
  addTorrent = null;
  renderAddTorrent();
  showDialog(addDialog);
  if (torrent) loadTorrent(torrent);
  $('#add-links').focus();
}

async function submitAdd(start) {
  const { web, magnets, unknown } = parseLinks($('#add-links').value);
  const errorBox = $('#add-error');
  if (unknown.length) { showError(errorBox, `This line is not a web or magnet link: ${unknown[0]}`); return; }
  const dir = $('#add-dir').value.trim();
  if (!dir) { showError(errorBox, 'Choose a folder to save to.'); return; }
  const problems = [];
  let added = 0, lastId = 0;
  if (addTorrent) {
    const skip = $$('#add-torrent [data-pick]').filter((box) => !box.checked).map((box) => Number(box.dataset.pick));
    try {
      const reply = await call('addTorrent', { ...addTorrent.source, dir, start, skip });
      added += 1; lastId = reply.job;
    } catch (error) { problems.push(error.message); }
  }
  // Stream playlists and page videos have their own command; everything else goes through the normal add.
  const single = web.length === 1 && !magnets.length;
  const streams = web.filter((url) => isPlaylist(url) || (single && addKind(web) === 'media'));
  const format = $('#add-format').value;
  for (const url of streams) {
    const title = single ? $('#add-name').value.trim() : '';
    try {
      const reply = await call('addStream', { url, kind: isPlaylist(url) ? 'hls' : 'media', ...(title ? { title } : {}), ...(format !== 'best' ? { format } : {}), dir, start });
      added += 1; lastId = reply.job;
    } catch (error) { problems.push(error.message); }
  }
  const urls = [...web.filter((url) => !streams.includes(url)), ...magnets];
  if (urls.length) {
    try {
      const reply = await call('add', {
        urls, dir, start,
        name: single ? $('#add-name').value.trim() : '',
        connections: single ? Number($('#add-connections').value) : 0,
        hash: single ? $('#add-hash').value.trim() : '',
        mirrors: single ? $('#add-mirrors').value : '',
      });
      reply.results.forEach((result) => { if (result.job) { added += 1; lastId = result.job; } else problems.push(result.error); });
    } catch (error) { problems.push(error.message); }
  }
  if (!added) { showError(errorBox, problems[0] || 'Nothing could be added.'); return; }
  addDialog.close();
  if (problems.length) toast(`${fmt.plural(added, 'download')} added. ${fmt.plural(problems.length, 'link')} skipped: ${problems[0]}`, { kind: 'error', timeout: 9000 });
  await refresh();
  if (lastId && state.byId.has(lastId)) { state.filter = 'all'; select(lastId); rowCache.get(lastId)?.element.scrollIntoView({ block: 'nearest' }); }
}

// ---- change link / mirrors
const linkDialog = $('#dlg-link');
let linkJob = null;

async function openLinkDialog(job) {
  linkJob = job;
  $('#link-lead').textContent = `“${job.name}” keeps its ${fmt.bytes(job.done)} already downloaded.`;
  $('#link-url').value = job.url;
  showError($('#link-error'), '');
  let mirrors = '';
  try { mirrors = (await call('detail', { job: job.id })).mirrorList || ''; } catch (error) { /* list stays empty */ }
  $('#link-mirrors').value = mirrors;
  showDialog(linkDialog);
  $('#link-url').select();
}

async function submitLink() {
  const url = $('#link-url').value.trim();
  try {
    await call('setMirrors', { job: linkJob.id, mirrors: $('#link-mirrors').value });
    if (url !== linkJob.url) await call('setUrl', { job: linkJob.id, url, start: true });
    else await call('start', { ids: [linkJob.id] });
    linkDialog.close();
    toast('Sources updated. Resuming.', { kind: 'ok', timeout: 3000 });
    refresh();
  } catch (error) {
    showError($('#link-error'), error.message);
  }
}

// ---- settings
const settingsDialog = $('#dlg-settings');
const minutesToTime = (minutes) => `${String(Math.floor(minutes / 60)).padStart(2, '0')}:${String(minutes % 60).padStart(2, '0')}`;
const timeToMinutes = (text) => { const [h, m] = (text || '0:0').split(':').map(Number); return (h || 0) * 60 + (m || 0); };

function showPane(name) {
  $$('#settings-panes section').forEach((section) => section.classList.toggle('on', section.dataset.pane === name));
  $$('#settings-nav button').forEach((button) => button.setAttribute('aria-current', String(button.dataset.pane === name)));
}

/** Fields that only matter while their switch is on are disabled, not just left looking active. */
function syncDependents() {
  $('#set-start').disabled = $('#set-end').disabled = !$('#set-schedule').checked;
  $('#set-retry-limit').disabled = !$('#set-retry').checked;
  $('#set-port').disabled = !$('#set-incoming').checked;
}

// ---- video tools (Settings, Browser and video)
const TOOL_INFO = [
  { key: 'ytdlp', name: 'yt-dlp', command: 'winget install yt-dlp.yt-dlp', why: 'Saves video pages such as YouTube.', missing: 'Without it, video pages cannot be added.' },
  { key: 'ffmpeg', name: 'ffmpeg', command: 'winget install Gyan.FFmpeg', why: 'Joins video and sound into one file.', missing: 'Without it, a video page is saved as one combined file, often in lower quality.' },
];

function toolMarkup(info, tool) {
  if (tool.found) {
    const detail = [tool.version, tool.path].filter(Boolean);
    return `<div class="tool" data-found="true">
      <div class="tool-head"><b>${info.name}</b><span class="state" data-status="completed">${icon('check')}<span>Found${tool.version ? ` · ${escapeHtml(tool.version)}` : ''}</span></span></div>
      ${tool.path ? `<p class="tool-path mono" title="${escapeHtml(tool.path)}">${escapeHtml(tool.path)}</p>` : ''}
      ${detail.length ? '' : `<p class="hint">${info.why}</p>`}
    </div>`;
  }
  return `<div class="tool" data-found="false">
    <div class="tool-head"><b>${info.name}</b><span class="state" data-status="waiting">${icon('alert')}<span>Not installed</span></span></div>
    <p class="hint">${info.why} ${info.missing}</p>
    <div class="tool-cmd"><code class="mono" title="Run this in a terminal">${info.command}</code><button class="btn subtle" type="button" data-copy="${info.command}">${icon('copy')}Copy</button></div>
  </div>`;
}

/** Asks the engine which tools it finds. Looked up on every call, so "Check again" sees a fresh install. */
async function loadTools() {
  const box = $('#tools-box');
  const button = $('#tools-check');
  button.disabled = true;
  try {
    const tools = await call('getTools');
    box.innerHTML = TOOL_INFO.map((info) => toolMarkup(info, tools[info.key] || { found: false })).join('');
  } catch (error) {
    box.innerHTML = '<div class="tool"><p class="hint">Delta could not check for the video tools. Try again in a moment.</p></div>';
  }
  button.disabled = false;
}

function openSettings(pane = 'General') {
  const s = state.settings;
  if (!s) return;
  const nav = $('#settings-nav');
  if (!nav.children.length) {
    nav.innerHTML = $$('#settings-panes section').map((section) => `<button type="button" data-pane="${section.dataset.pane}">${section.dataset.pane}</button>`).join('');
  }
  $('#set-dir').value = s.downloadDir;
  $$('[name="set-theme"]').forEach((radio) => { radio.checked = radio.value === root.dataset.theme; });
  $$('[name="set-motion"]').forEach((radio) => { radio.checked = radio.value === (root.dataset.motion === 'reduced' ? 'reduced' : 'full'); });
  $('#set-clipboard').checked = s.clipboardMonitor;
  $('#set-parallel').value = s.maxParallel;
  $('#set-connections').value = s.connections;
  $('#set-limit').value = s.speedLimit;
  $('#set-uplimit').value = s.uploadLimit;
  $('#set-resume').checked = s.resumeOnStart;
  $('#set-retry').checked = s.autoRetry;
  $('#set-retry-limit').value = s.retryLimitMinutes;
  const seed = $('#set-seed');
  if (![...seed.options].some((option) => Number(option.value) === s.seedRatio)) seed.add(new Option(`Share until ratio ${(s.seedRatio / 100).toFixed(1)}`, s.seedRatio));
  seed.value = String(s.seedRatio);
  $('#set-peers').value = s.torrentMaxPeers;
  $('#set-port').value = s.torrentPort;
  $('#set-incoming').checked = s.torrentIncoming;
  $('#set-magnet').checked = s.magnetHandler;
  $('#set-torrent-files').checked = s.torrentHandler;
  $('#set-schedule').checked = s.scheduleEnabled;
  $('#set-start').value = minutesToTime(s.scheduleStart);
  $('#set-end').value = minutesToTime(s.scheduleEnd);
  $('#set-proxy').value = s.proxy;
  $('#about-version').textContent = state.version;
  syncDependents();
  showError($('#settings-error'), '');
  $('#tools-box').innerHTML = '<div class="tool"><p class="hint">Looking for yt-dlp and ffmpeg…</p></div>';
  loadTools();
  showPane(pane);
  showDialog(settingsDialog);
  settingsDialog.focus();
}

async function submitSettings() {
  const theme = $('[name="set-theme"]:checked')?.value || root.dataset.theme;
  const motion = $('[name="set-motion"]:checked')?.value || 'full';
  const number = (selector) => Number($(selector).value) || 0;
  const settings = {
    downloadDir: $('#set-dir').value.trim(),
    clipboardMonitor: $('#set-clipboard').checked,
    maxParallel: number('#set-parallel'), connections: number('#set-connections'),
    speedLimit: number('#set-limit'), uploadLimit: number('#set-uplimit'),
    resumeOnStart: $('#set-resume').checked,
    autoRetry: $('#set-retry').checked, retryLimitMinutes: number('#set-retry-limit'),
    seedRatio: number('#set-seed'), torrentMaxPeers: number('#set-peers'), torrentPort: number('#set-port'),
    torrentIncoming: $('#set-incoming').checked,
    scheduleEnabled: $('#set-schedule').checked,
    scheduleStart: timeToMinutes($('#set-start').value), scheduleEnd: timeToMinutes($('#set-end').value),
    proxy: $('#set-proxy').value.trim(),
    theme,
  };
  try {
    let reply = await call('setSettings', { settings });
    for (const [kind, box, key] of [['magnet', '#set-magnet', 'magnetHandler'], ['torrent', '#set-torrent-files', 'torrentHandler']]) {
      if ($(box).checked !== state.settings[key]) reply = await call('associate', { kind, on: $(box).checked });
    }
    state.settings = reply.settings;
    setMotion(motion);
    setTheme(theme);
    settingsDialog.close();
    toast('Settings saved', { kind: 'ok', timeout: 2400 });
    refresh();
  } catch (error) {
    showError($('#settings-error'), error.message);
  }
}

/* ------------------------------------------------------------------ theme and motion */

const THEME_ORDER = ['midnight', 'caramella', 'grid', 'ocean'];

function setTheme(name, announce = true) {
  if (!THEMES[name]) name = 'midnight';
  root.dataset.theme = name;
  store.set('delta-theme', name);
  if (state.settings) state.settings.theme = name;
  const colours = THEMES[name];
  if (announce) call('theme', { name, caption: colours.caption, text: colours.text, dark: colours.dark }).catch(() => {});
  applyMotion();
  renderAll();
}

function setMotion(value) {
  root.dataset.motion = value === 'reduced' ? 'reduced' : 'full';
  store.set('delta-motion', root.dataset.motion);
  applyMotion();
}

function setStage(on) {
  root.dataset.stage = on ? 'on' : 'off';
  $('#empty').dataset.kind = '';
  store.set('delta-stage', root.dataset.stage);
  const button = $('#btn-stage');
  button.title = on ? 'Hide the stage' : 'Show the stage';
  applyMotion();
  if (state.primed) renderAll();
}

/* ------------------------------------------------------------------ events */

function wire() {
  $('#btn-add').addEventListener('click', () => openAdd());
  $('#btn-settings').addEventListener('click', () => openSettings());
  $('#btn-theme').addEventListener('click', () => setTheme(THEME_ORDER[(THEME_ORDER.indexOf(root.dataset.theme) + 1) % THEME_ORDER.length]));
  $('#btn-resume-all').addEventListener('click', async () => { await run('startAll'); refresh(); });
  $('#btn-pause-all').addEventListener('click', async () => { await run('pauseAll'); refresh(); });
  $('#btn-stage').addEventListener('click', () => setStage(root.dataset.stage === 'off'));
  $('#btn-inspector-close').addEventListener('click', () => setInspector(false));
  $('#status-folder').addEventListener('click', () => { const job = stageJob(); if (job) run('reveal', { job: job.id }); });

  $('#search').addEventListener('input', (event) => { state.query = event.target.value; renderAll(); });
  $('#category').addEventListener('change', (event) => { state.category = event.target.value; renderAll(); });
  $('#tabs').addEventListener('click', (event) => {
    const tab = event.target.closest('[data-tab]');
    if (tab) { state.filter = tab.dataset.tab; renderAll(); }
  });
  $('#ledger-head').addEventListener('click', (event) => {
    const button = event.target.closest('[data-sort]');
    if (!button) return;
    const key = button.dataset.sort;
    state.sort = state.sort.key === key ? { key, dir: state.sort.dir === 'asc' ? 'desc' : 'asc' } : { key, dir: key === 'name' ? 'asc' : 'desc' };
    renderAll();
  });

  const rows = $('#rows');
  rows.addEventListener('click', (event) => {
    const row = event.target.closest('.row');
    if (!row) { clearSelection(); return; }
    const id = Number(row.dataset.id);
    const button = event.target.closest('[data-act]');
    if (button) { perform(button.dataset.act, id, button); return; }
    select(id, event);
  });
  rows.addEventListener('dblclick', (event) => {
    const row = event.target.closest('.row');
    if (!row || event.target.closest('[data-act]')) return;
    const job = state.byId.get(Number(row.dataset.id));
    if (job) perform(job.status === 'completed' ? 'open' : 'toggle', job.id);
  });
  rows.addEventListener('contextmenu', (event) => {
    event.preventDefault();
    const row = event.target.closest('.row');
    if (!row) return;
    const id = Number(row.dataset.id);
    if (!state.selection.has(id)) select(id);
    openMenu(event.clientX, event.clientY, [...state.selection]);
  });
  $('#empty').addEventListener('click', (event) => {
    const kind = event.target.closest('[data-empty]')?.dataset.empty;
    if (kind === 'add') openAdd();
    if (kind === 'clear') {
      state.query = ''; state.filter = 'all'; state.category = 'all';
      $('#search').value = ''; $('#category').value = 'all';
      renderAll();
    }
  });

  stageCard.addEventListener('click', (event) => {
    const button = event.target.closest('[data-stage]');
    if (!button) return;
    if (button.dataset.stage === 'add') { openAdd(); return; }
    const id = Number(stageCard.dataset.job);
    if (button.dataset.stage === 'toggle') perform(button.dataset.do, id);
    else perform(button.dataset.stage, id, button);
  });

  $('#inspector-tabs').addEventListener('click', (event) => {
    const tab = event.target.closest('[data-itab]');
    if (tab) { state.inspectorTab = tab.dataset.itab; $('#inspector-body').dataset.key = ''; renderInspector(); }
  });
  $('#inspector-body').addEventListener('click', (event) => {
    const action = event.target.closest('[data-inspect]')?.dataset.inspect;
    if (action && state.cursor != null) perform(action, state.cursor);
  });
  $('#inspector-body').addEventListener('change', async (event) => {
    const box = event.target.closest('[data-file]');
    if (!box || state.cursor == null) return;
    await run('setWanted', { job: state.cursor, index: Number(box.dataset.file), wanted: box.checked });
    refreshDetail();
    refresh();
  });

  // dialogs
  $$('dialog [data-close]').forEach((button) => button.addEventListener('click', () => button.closest('dialog').close()));
  $('#add-links').addEventListener('input', updateAddForm);
  $('#add-browse').addEventListener('click', async () => {
    const reply = await run('pickFolder', { current: $('#add-dir').value });
    if (reply?.path) $('#add-dir').value = reply.path;
  });
  $('#add-torrent-file').addEventListener('click', async () => {
    const reply = await run('pickTorrent');
    if (reply?.path) loadTorrent({ file: reply.path });
  });
  $('#add-torrent').addEventListener('click', (event) => {
    if (event.target.closest('#add-torrent-remove')) { addTorrent = null; renderAddTorrent(); }
  });
  $('#add-torrent').addEventListener('change', (event) => { syncTree($('#add-torrent'), event.target); updateTorrentSummary(); });
  const repaintPicker = () => { const job = pick && state.byId.get(pick.id); if (job) paintPicker(job); };
  const pickEvery = (on) => { $$('#pick-tree [data-pick]').forEach((box) => { box.checked = on; }); syncTree($('#pick-tree'), $('#pick-tree')); repaintPicker(); };
  $('#pick-tree').addEventListener('change', (event) => { syncTree($('#pick-tree'), event.target); repaintPicker(); });
  $('#pick-all').addEventListener('click', () => pickEvery(true));
  $('#pick-none').addEventListener('click', () => pickEvery(false));
  $('#pick-start').addEventListener('click', (event) => { event.preventDefault(); answerPicker(true); });
  $('#pick-paused').addEventListener('click', () => answerPicker(false));
  $('#pick-cancel').addEventListener('click', async () => {
    const id = pick && pick.id;
    pick = null;
    pickDialog.close();
    if (id) await jobsCommand('remove', [id]);
  });
  // Closing without an answer keeps the torrent waiting; nothing is downloaded meanwhile.
  pickDialog.addEventListener('close', () => { if (pick) { pickLater.add(pick.id); pick = null; } });
  $('#add-form').addEventListener('submit', (event) => { event.preventDefault(); submitAdd(true); });
  $('#add-paused').addEventListener('click', () => submitAdd(false));
  $('#add-links').addEventListener('keydown', (event) => { if (event.key === 'Enter' && event.ctrlKey) { event.preventDefault(); submitAdd(true); } });
  $('#link-form').addEventListener('submit', (event) => { event.preventDefault(); submitLink(); });
  $('#dlg-confirm form').addEventListener('submit', (event) => {
    event.preventDefault();
    const action = confirmed;
    confirmed = null;
    $('#dlg-confirm').close();
    if (action) action();
  });
  $('#settings-form').addEventListener('submit', (event) => { event.preventDefault(); submitSettings(); });
  $('#settings-nav').addEventListener('click', (event) => { const pane = event.target.closest('[data-pane]')?.dataset.pane; if (pane) showPane(pane); });
  ['#set-schedule', '#set-retry', '#set-incoming'].forEach((id) => $(id).addEventListener('change', syncDependents));
  $('#set-browse').addEventListener('click', async () => {
    const reply = await run('pickFolder', { current: $('#set-dir').value });
    if (reply?.path) $('#set-dir').value = reply.path;
  });
  $('#tools-check').addEventListener('click', loadTools);
  $('#tools-box').addEventListener('click', async (event) => {
    const text = event.target.closest('[data-copy]')?.dataset.copy;
    if (text && await run('copy', { text })) toast('Command copied. Paste it in a terminal.', { kind: 'ok', timeout: 2600 });
  });
  $('#add-open-tools').addEventListener('click', () => { addDialog.close(); openSettings(TOOLS_PANE); });
  $$('[name="add-kind"]').forEach((radio) => radio.addEventListener('change', updateAddForm));
  $('#add-format').addEventListener('change', updateAddForm);
  $('#set-export-json').addEventListener('click', () => exchange('export', { format: 'json' }));
  $('#set-export-csv').addEventListener('click', () => exchange('export', { format: 'csv' }));
  $('#set-import').addEventListener('click', () => exchange('import'));

  // menu dismissal
  document.addEventListener('pointerdown', (event) => { if (!menu.hidden && !menu.contains(event.target)) closeMenu(); }, true);
  window.addEventListener('blur', closeMenu);
  window.addEventListener('resize', closeMenu);
  rows.addEventListener('scroll', closeMenu);

  window.matchMedia('(max-height: 760px)').addEventListener('change', applyMotion);
  window.matchMedia('(prefers-reduced-motion: reduce)').addEventListener('change', applyMotion);
  $$('dialog').forEach((dialog) => dialog.addEventListener('close', applyMotion));
  document.addEventListener('keydown', onKey);
  document.addEventListener('paste', onPaste);
  // A minimised window stops polling; catch up the moment it is shown again.
  document.addEventListener('visibilitychange', () => { applyMotion(); if (!document.hidden) { refresh(); refreshDetail(); } });
  wireDrop();
}

async function exchange(cmd, args) {
  const reply = await run(cmd, args);
  if (!reply || reply.cancelled) return;
  if (cmd === 'export') toast('Download list exported', { kind: 'ok' });
  else {
    toast(`${fmt.plural(reply.imported, 'download')} imported paused.${reply.note ? ` ${reply.note}` : ''}`, { kind: 'ok', timeout: 8000 });
    settingsDialog.close();
    refresh();
  }
}

const onButton = (event) => event.target instanceof Element && Boolean(event.target.closest('button'));

function inField(target) {
  return target instanceof HTMLElement && (target.matches('input, textarea, select') || target.isContentEditable);
}

function moveCursor(step, event) {
  if (!visible.length) return;
  const ids = visible.map((job) => job.id);
  const index = ids.indexOf(state.cursor);
  const next = ids[Math.max(0, Math.min(ids.length - 1, index < 0 ? (step > 0 ? 0 : ids.length - 1) : index + step))];
  select(next, { shiftKey: event.shiftKey });
  rowCache.get(next)?.element.scrollIntoView({ block: 'nearest' });
}

function onKey(event) {
  if (!menu.hidden && ['ArrowDown', 'ArrowUp', 'Home', 'End'].includes(event.key)) {
    event.preventDefault();
    const items = $$('button:not(:disabled)', menu);
    if (!items.length) return;
    const at = items.indexOf(document.activeElement);
    let next;
    if (event.key === 'Home') next = 0;
    else if (event.key === 'End') next = items.length - 1;
    else if (event.key === 'ArrowDown') next = at < 0 ? 0 : (at + 1) % items.length;
    else next = at < 0 ? items.length - 1 : (at - 1 + items.length) % items.length;
    items[next].focus();
    return;
  }
  if (event.key === 'Escape') {
    if (!menu.hidden) { dismissMenu(); return; }
    if (document.querySelector('dialog[open]')) return;   // the dialog handles Escape itself
    if (state.query) { state.query = ''; $('#search').value = ''; renderAll(); return; }
    clearSelection();
    return;
  }
  if (document.querySelector('dialog[open]')) return;
  if (event.ctrlKey && event.key.toLowerCase() === 'n') { event.preventDefault(); openAdd(); return; }
  if (event.ctrlKey && event.key.toLowerCase() === 'f') { event.preventDefault(); $('#search').focus(); $('#search').select(); return; }
  if (event.ctrlKey && event.key === ',') { event.preventDefault(); openSettings(); return; }
  if (inField(event.target)) return;
  if (event.ctrlKey && event.key.toLowerCase() === 'a') {
    event.preventDefault();
    state.selection = new Set(visible.map((job) => job.id));
    if (state.cursor == null && visible.length) state.cursor = visible[0].id;
    renderAll();
    return;
  }
  const ids = [...state.selection];
  if (event.key === 'ArrowDown') { event.preventDefault(); moveCursor(1, event); }
  else if (event.key === 'ArrowUp') { event.preventDefault(); moveCursor(-1, event); }
  else if (event.key === ' ' && ids.length && !onButton(event)) { event.preventDefault(); toggleJobs(ids); }
  else if (event.key === 'Delete' && ids.length) { event.preventDefault(); confirmRemove(ids); }
  else if (event.key === 'Enter' && state.cursor != null && !onButton(event)) {
    const job = state.byId.get(state.cursor);
    if (job) perform(job.status === 'completed' ? 'open' : 'toggle', job.id);
  }
}

function onPaste(event) {
  if (inField(event.target) || document.querySelector('dialog[open]')) return;
  const text = (event.clipboardData?.getData('text') || '').trim();
  if (!text) return;
  const { web, magnets } = parseLinks(text);
  if (web.length || magnets.length) { event.preventDefault(); openAdd({ text: [...web, ...magnets].join('\n') }); }
}

function wireDrop() {
  const overlay = $('#drop');
  let depth = 0;
  const relevant = (event) => [...(event.dataTransfer?.types || [])].some((type) => type === 'Files' || type === 'text/uri-list' || type === 'text/plain');
  window.addEventListener('dragenter', (event) => { if (!relevant(event)) return; event.preventDefault(); depth += 1; overlay.hidden = false; });
  window.addEventListener('dragover', (event) => { if (relevant(event)) event.preventDefault(); });
  window.addEventListener('dragleave', () => { depth = Math.max(0, depth - 1); if (!depth) overlay.hidden = true; });
  window.addEventListener('drop', async (event) => {
    if (!relevant(event)) return;
    event.preventDefault();
    depth = 0;
    overlay.hidden = true;
    const file = [...(event.dataTransfer.files || [])].find((entry) => entry.name.toLowerCase().endsWith('.torrent'));
    if (file) {
      if (file.size > 8 * 1024 * 1024) { toast('That torrent file is larger than 8 MB.', { kind: 'error' }); return; }
      const bytes = new Uint8Array(await file.arrayBuffer());
      let binary = '';
      for (let offset = 0; offset < bytes.length; offset += 0x8000) binary += String.fromCharCode(...bytes.subarray(offset, offset + 0x8000));
      openAdd({ torrent: { data: btoa(binary) } });
      return;
    }
    if (event.dataTransfer.files?.length) { toast('Only .torrent files can be dropped here.', { kind: 'error' }); return; }
    const text = event.dataTransfer.getData('text/uri-list') || event.dataTransfer.getData('text/plain');
    const { web, magnets } = parseLinks(text || '');
    if (web.length || magnets.length) openAdd({ text: [...web, ...magnets].join('\n') });
  });
}

onEvent((message) => {
  if (message.event === 'refresh') { refresh(); return; }
  if (message.event === 'clipboard') {
    const label = message.text.startsWith('magnet:') ? 'Magnet link copied' : `Link copied: ${fmt.hostOf(message.text)}`;
    toast(label, { action: { label: 'Download', run: () => openAdd({ text: message.text }) }, timeout: 9000 });
  } else if (message.event === 'external') {
    if (message.ok) {
      if (!message.choose) toast('Download added', { kind: 'ok', timeout: 3000 });
      refresh().then(() => { if (state.byId.has(message.job)) { select(message.job); if (message.choose && !document.querySelector('dialog[open]')) openPicker(message.job); } });
    }
    else toast(message.error || 'That link could not be added.', { kind: 'error' });
  }
});

// Debug handle for the developer console and the preview states in mock.js.
window.__delta = {
  state, select, openAdd, openSettings, confirmRemove, openMenu,
  inspectorTab(id) { state.inspectorTab = id; $('#inspector-body').dataset.key = ''; setInspector(true); refreshDetail(); },
};

/* ------------------------------------------------------------------ start */

async function start() {
  root.dataset.motion = store.get('delta-motion', 'full');
  setStage(store.get('delta-stage', 'on') !== 'off');
  wire();
  try {
    const init = await call('init');
    state.settings = init.settings;
    state.version = init.version;
    state.downloadDir = init.settings.downloadDir;
    setTheme(init.settings.theme);
  } catch (error) {
    toast('The download engine did not answer. Restart Delta Downloader.', { kind: 'error', timeout: 20000 });
  }
  await refresh();
  refreshDetail();
  setInterval(() => refresh(), 500);
  setInterval(() => { sampleHistory(); refreshDetail(); }, 1000);
}

start();
