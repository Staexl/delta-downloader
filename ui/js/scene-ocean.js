// Ocean Drive stage scene: an Art Deco hotel at dusk, drawn on one canvas.
// The selected download's name is a neon sign on the facade. The sign is cut into one slice per lane
// (connection, segment or peer); slice i is lit from its left edge to its real fraction, so the tubes
// light exactly as the bytes land. Only a download that is really receiving data flickers, hums or
// sways the palms; every other status is a still picture with its own look.

const TAU = Math.PI * 2;
const clamp = (v, a, b) => Math.min(b, Math.max(a, v));
const mix = (a, b, t) => a + (b - a) * t;
const hash = (n) => { const x = Math.sin(n * 127.1 + 311.7) * 43758.5453; return x - Math.floor(x); };
const seeded = (seed) => { let s = seed >>> 0; return () => ((s = (Math.imul(s, 1664525) + 1013904223) >>> 0) / 4294967296); };
const hexRgb = (h) => [1, 3, 5].map((i) => parseInt(h.slice(i, i + 2), 16));
const rgb = (c, a = 1) => `rgba(${Math.round(c[0])},${Math.round(c[1])},${Math.round(c[2])},${a})`;
const lighten = (c, t) => c.map((v) => v + (255 - v) * t);

/* ------------------------------------------------------------------ palette and geometry */

const PINK = '#f6c3d4', PINK_D = '#dea0b9', SEA = '#bfe8dc', SEA_D = '#93c8b9', CREAM = '#f8ead8', CREAM_D = '#e3cdb6';
const SKY_STOPS = [[0, '#231236'], [0.38, '#6a2a6e'], [0.72, '#d8557c'], [1, '#ff9f6b']].map(([t, h]) => [t, hexRgb(h)]);
function skyColor(t) {
  t = clamp(t, 0, 1);
  for (let i = 1; i < SKY_STOPS.length; i += 1) {
    if (t <= SKY_STOPS[i][0]) {
      const [t0, c0] = SKY_STOPS[i - 1], [t1, c1] = SKY_STOPS[i];
      const k = (t - t0) / (t1 - t0);
      return c0.map((v, j) => mix(v, c1[j], k));
    }
  }
  return SKY_STOPS[SKY_STOPS.length - 1][1];
}

const BW = 540, BH = 200;                                   // building box in units; the pavement starts at y = BH
const SIGN = { x0: 158, x1: 370, y0: 44, y1: 98 };          // the sign band's frame
const TEXT = { x0: 170, x1: 358, cy: 71, hMax: 30 };       // where the lettering may sit
const BLADE = { x0: 372, x1: 398, y0: 4, y1: 158, px0: 377, px1: 393, py0: 17, py1: 150 };
const WIN_COLS = [24, 66, 108], WIN_ROWS = [86, 124, 162], WIN_W = 26, WIN_H = 24;
const WINDOWS = WIN_ROWS.flatMap((y) => WIN_COLS.map((x) => ({ x, y })));
const IGN = 0.22;                                           // seconds a new sliver of tube flickers

const NEON = '#ff4f9a';
const BLADE_WORDS = {
  downloading: ['DOWNLOADING', 'LOADING'], connecting: ['CONNECTING', 'LINKING'], waiting: ['WAITING'], paused: ['PAUSED'],
  queued: ['QUEUED'], completed: ['SAVED'], seeding: ['SEEDING'], error: ['FAILED'],
  converting: ['CONVERTING', 'CONVERT'], merging: ['MERGING'], finishing: ['FINISHING', 'FINISH'],
};
const BLADE_COLOR = { downloading: '#5ef2e4', connecting: '#ff9a66', waiting: '#ff9a66', paused: '#ffc46b', queued: '#e6dcec', completed: '#7ff0b2', seeding: '#5ef2e4', error: '#ff4d6a',
  converting: '#c9a2ff', merging: '#c9a2ff', finishing: '#9ff0dc' };
// the facade's outer contour, left foot to right foot, for the grand-opening chase (building units)
const OUTLINE = [[8, 200], [8, 72], [92, 72], [92, 62], [142, 62], [142, 30], [146, 30], [146, 22], [149, 22], [149, 14], [155, 14], [155, 22], [158, 22], [158, 30],
  [162, 30], [162, 40], [170, 40], [170, 28], [196, 28], [196, 17], [232, 17], [232, 8], [252, 8], [252, 3], [288, 3], [288, 8], [308, 8], [308, 17], [344, 17],
  [344, 28], [370, 28], [370, 40], [372, 40], [372, 14], [376, 14], [376, 8], [380, 8], [380, 4], [390, 4], [390, 8], [394, 8], [394, 14], [398, 14], [398, 62],
  [446, 62], [446, 72], [470, 72], [470, 52], [478, 52], [478, 46], [518, 46], [518, 52], [526, 52], [526, 72], [532, 72], [532, 200]];
const OUT_LEN = (() => { const acc = [0]; for (let i = 1; i < OUTLINE.length; i += 1) acc.push(acc[i - 1] + Math.hypot(OUTLINE[i][0] - OUTLINE[i - 1][0], OUTLINE[i][1] - OUTLINE[i - 1][1])); return acc; })();
const FADE_OUT = 0.24, IGNITE = 0.82;                       // selection change: old sign fades, then the new one powers on
const OPEN_DUR = 1.25, TRIP_DUR = 0.9;
const MAX_CARS = 6;
const easeOut = (t) => 1 - Math.pow(1 - clamp(t, 0, 1), 3);
const rateLog = (r, unit = 65536) => Math.log2(1 + Math.max(0, r) / unit);
const BLADE_LEVEL = { queued: 0.5, paused: 0.85, waiting: 0.85, connecting: 0.85 };
const WINDOW_STATES = new Set(['downloading', 'connecting', 'paused', 'waiting']);

/* ------------------------------------------------------------------ monoline neon alphabet (10 units tall) */

const GLYPH_SRC = {
  A: ['M0 10 L3 0.4 L6 10 M1.3 6.8 L4.7 6.8', 6],
  B: ['M0 10 V0 H3.2 C5.6 0 5.8 1.2 5.8 2.5 C5.8 3.9 4.8 5 3.2 5 H0 M3.2 5 C5.2 5 6 6.2 6 7.5 C6 9 5.2 10 3.2 10 H0', 6],
  C: ['M5.8 2.2 C5.1 0.8 4.1 0 3 0 C1.1 0 0 2 0 5 C0 8 1.1 10 3 10 C4.1 10 5.1 9.2 5.8 7.8', 6],
  D: ['M0 0 V10 H2.6 C5.2 10 6 7.8 6 5 C6 2.2 5.2 0 2.6 0 Z', 6],
  E: ['M5.8 0 H0 V10 H5.8 M0 5 H4.6', 6],
  F: ['M5.8 0 H0 V10 M0 5 H4.6', 6],
  G: ['M5.8 2.2 C5.1 0.8 4.1 0 3 0 C1.1 0 0 2 0 5 C0 8 1.1 10 3 10 C4.9 10 6 8.4 6 6 V5.4 H3.4', 6],
  H: ['M0 0 V10 M6 0 V10 M0 5 H6', 6],
  I: ['M0 0 V10', 0],
  J: ['M6 0 V7 C6 9 5 10 3 10 C1 10 0 9 0 7', 6],
  K: ['M0 0 V10 M6 0 L0 6 M2 4.2 L6 10', 6],
  L: ['M0 0 V10 H5.6', 5.6],
  M: ['M0 10 V0 L4 6.4 L8 0 V10', 8],
  N: ['M0 10 V0 L6 10 V0', 6],
  O: ['M3 0 C0.8 0 0 2.2 0 5 C0 7.8 0.8 10 3 10 C5.2 10 6 7.8 6 5 C6 2.2 5.2 0 3 0 Z', 6],
  P: ['M0 10 V0 H3.2 C5.4 0 6 1.6 6 2.8 C6 4.2 5.2 5.6 3.2 5.6 H0', 6],
  Q: ['M3 0 C0.8 0 0 2.2 0 5 C0 7.8 0.8 10 3 10 C5.2 10 6 7.8 6 5 C6 2.2 5.2 0 3 0 Z M3.6 7.4 L6.3 10.6', 6],
  R: ['M0 10 V0 H3.2 C5.4 0 6 1.6 6 2.8 C6 4.2 5.2 5.6 3.2 5.6 H0 M3.2 5.6 L6 10', 6],
  S: ['M5.7 1.8 C5 0.5 4.1 0 3 0 C1.3 0 0.4 1.1 0.4 2.5 C0.4 3.9 1.5 4.5 3 5 C4.6 5.5 5.8 6.1 5.8 7.6 C5.8 9 4.8 10 3 10 C1.8 10 0.8 9.5 0.1 8.2', 6],
  T: ['M0 0 H6 M3 0 V10', 6],
  U: ['M0 0 V7 C0 9.2 1.1 10 3 10 C4.9 10 6 9.2 6 7 V0', 6],
  V: ['M0 0 L3 10 L6 0', 6],
  W: ['M0 0 L2 10 L4 3.2 L6 10 L8 0', 8],
  X: ['M0 0 L6 10 M6 0 L0 10', 6],
  Y: ['M0 0 L3 5 L6 0 M3 5 V10', 6],
  Z: ['M0 0 H6 L0 10 H6', 6],
  0: ['M3 0 C0.8 0 0 2.2 0 5 C0 7.8 0.8 10 3 10 C5.2 10 6 7.8 6 5 C6 2.2 5.2 0 3 0 Z', 6],
  1: ['M0 2.4 L2.4 0 V10', 2.4],
  2: ['M0.3 2.4 C0.6 0.9 1.6 0 3 0 C4.7 0 5.7 1 5.7 2.5 C5.7 4 4.6 5 3.2 6.2 L0 10 H6', 6],
  3: ['M0.3 1.6 C0.9 0.5 1.8 0 3 0 C4.6 0 5.6 1 5.6 2.4 C5.6 3.8 4.6 4.8 2.6 4.9 C4.8 4.9 6 5.9 6 7.5 C6 9 4.8 10 3 10 C1.7 10 0.7 9.5 0.1 8.4', 6],
  4: ['M4.4 10 V0 L0 7 H6', 6],
  5: ['M5.6 0 H0.7 L0.3 4.4 C1 4 1.9 3.8 3 3.8 C4.8 3.8 6 5 6 6.9 C6 8.8 4.8 10 3 10 C1.8 10 0.8 9.5 0.2 8.5', 6],
  6: ['M5.4 1 C4.7 0.3 3.9 0 3 0 C1 0 0 2.5 0 5.8 C0 8.5 1 10 3 10 C4.8 10 6 8.8 6 7 C6 5.2 4.8 4.2 3 4.2 C1.5 4.2 0.4 5 0 6.2', 6],
  7: ['M0 0 H6 L2.2 10', 6],
  8: ['M3 5 C1.4 5 0.5 4 0.5 2.6 C0.5 1 1.6 0 3 0 C4.4 0 5.5 1 5.5 2.6 C5.5 4 4.6 5 3 5 C1 5 0 6 0 7.5 C0 9 1.2 10 3 10 C4.8 10 6 9 6 7.5 C6 6 5 5 3 5 Z', 6],
  9: ['M0.6 9 C1.3 9.7 2.1 10 3 10 C5 10 6 7.5 6 4.2 C6 1.5 5 0 3 0 C1.2 0 0 1.2 0 3 C0 4.8 1.2 5.8 3 5.8 C4.5 5.8 5.6 5 6 3.8', 6],
  '.': ['M0 10 H0.01', 0],
  '-': ['M0 5 H4', 4],
};
const GLYPHS = Object.fromEntries(Object.entries(GLYPH_SRC).map(([ch, [d, w]]) => [ch, { path: new Path2D(d), w }]));
const GAP = 2.5, SPACE = 4.4;

/** The file name stem as sign lettering: 4 to 16 capitals, cut at a word where possible. */
function signText(name) {
  let s = String(name || '').replace(/\.[A-Za-z0-9]{1,5}$/, '');
  s = s.replace(/\[[^\]]*\]|\([^)]*\)/g, ' ').normalize('NFD').replace(/[̀-ͯ]/g, '');
  s = s.replace(/[_\-–—]+/g, ' ').replace(/(?<!\d)\.|\.(?!\d)/g, ' ').toUpperCase().replace(/[^A-Z0-9. ]/g, ' ').replace(/\s+/g, ' ').trim();
  if (!s) return 'DELTA';
  let out = '';
  for (const word of s.split(' ')) {
    const next = out ? `${out} ${word}` : word;
    if (next.length <= 16) out = next;
    else { if (!out) out = word.slice(0, 16); break; }
  }
  return out.replace(/[ .]+$/, '') || 'DELTA';
}

function layoutText(text) {
  const items = [];
  let x = 0;
  for (const ch of text) {
    if (ch === ' ') { x += SPACE; continue; }
    const g = GLYPHS[ch];
    if (!g) continue;
    items.push({ g, x });
    x += g.w + GAP;
  }
  return { items, width: Math.max(1, x - GAP) };
}

/* ------------------------------------------------------------------ flicker patterns */

function flick(t, seed, dur = IGN) {
  if (t >= dur) return 1;
  const p = Math.max(0, t) / dur;
  const cell = Math.floor(t * 38);
  return hash(cell * 1.37 + seed) > 0.8 - p * 0.65 ? 0.55 + 0.45 * hash(cell + seed * 3.1) : 0.07;
}
function sputter(t, seed) {
  if (t < 0 || t >= 0.5) return 0;
  const cell = Math.floor(t * 30);
  return hash(cell * 2.1 + seed) > 0.4 + (t / 0.5) * 0.6 ? 0.6 + 0.4 * hash(cell + seed) : 0;
}

/* ------------------------------------------------------------------ the scene */

export function createOceanScene(canvas) {
  const ctx = canvas.getContext('2d');
  let W = 0, H = 0, R = 1, running = false, raf = 0, last = 0, clock = 0;
  let L = null;                                  // layout
  const layers = {};
  const EMPTY = { selected: null, jobs: [], totalRate: 0, history: [], queueProgress: 0 };
  let model = EMPTY;
  const S = {
    id: null, status: '', text: 'DELTA', lanes: [], I: 0, It: 0, humK: 0, humKT: 0, humPhase: 0, humHz: 1, humA: 0.06, rate: 0,
    win: new Map(), slots: [], amp: 0, ampT: 0, palmPhase: 0, bladeKey: '', bladeT0: -9, sput: -9, sign: null, blade: null,
    bk: '', prevSign: null, prevBlade: null, selT0: -9,     // selection change: fade the old sign, ignite the new one
    cars: new Map(), beamPhase: 0.6, beamW: 0, beamWT: 0, beamOn: 0, beamOnT: 0, ripPhase: 0,
    twk: 0, twkT: 0, twkPhase: 0, night: 0, nightT: 0, jobStat: new Map(), rings: [], openT0: -9, flares: [], trip: -9, sparks: [],
  };
  const STARS = (() => { const r = seeded(7); return Array.from({ length: 52 }, () => ({ x: r(), y: r(), size: 0.5 + r() * 0.9, a: 0.2 + r() * 0.45, w: 0.6 + r() * 1.4, p: r() * TAU })); })();

  const mk = (w, h) => { const c = document.createElement('canvas'); c.width = Math.max(1, Math.round(w)); c.height = Math.max(1, Math.round(h)); return c; };

  /* ---- layout ---- */
  function layout() {
    const cardRight = 14 + Math.min(W * 0.5, 680);
    const rx0 = cardRight + 6;
    const rw = Math.max(80, W - rx0 - 8);
    const groundY = Math.round(H * 0.86);
    const margin = Math.min(54, rw * 0.1);
    const s = Math.max(0.2, Math.min((groundY - 8) / BH, (rw - margin * 2) / BW));
    const bx = rx0 + (rw - BW * s) / 2;
    const by = groundY - BH * s;
    L = { cardRight, rx0, rw, groundY, s, bx, by, sil: silhouette() };
  }
  function silhouette() {
    const p = new Path2D();
    [[150, 40, 240, 160], [170, 28, 200, 12], [196, 17, 148, 11], [232, 8, 76, 9], [252, 3, 36, 5], [8, 72, 142, 128], [92, 62, 58, 10],
      [390, 72, 142, 128], [390, 62, 56, 10], [472, 46, 52, 154], [142, 30, 20, 126], [146, 22, 12, 8], [149, 14, 6, 8],
      [372, 14, 26, 144], [376, 8, 18, 6], [380, 4, 10, 4]].forEach(([x, y, w, h]) => p.rect(x, y, w, h));
    return p;
  }
  const unitTransform = (c, scale = R) => c.setTransform(scale * L.s, 0, 0, scale * L.s, scale * L.bx, scale * L.by);

  /* ---- static layers ---- */
  function newLayer() {
    const c = mk(W * R, H * R);
    const g = c.getContext('2d');
    g.setTransform(R, 0, 0, R, 0, 0);
    return [c, g];
  }

  function buildBack() {
    const [c, g] = newLayer();
    layers.back = c;
    const gy = L.groundY;
    const sky = g.createLinearGradient(0, 0, 0, gy);
    SKY_STOPS.forEach(([t, col]) => sky.addColorStop(t, rgb(col)));
    g.fillStyle = sky;
    g.fillRect(0, 0, W, gy + 1);
    // sun glow low behind the hotel
    const cx = L.bx + BW * L.s * 0.5;
    const glow = g.createRadialGradient(cx, gy, 0, cx, gy, Math.max(W * 0.4, 260));
    glow.addColorStop(0, 'rgba(255,170,110,.55)');
    glow.addColorStop(0.35, 'rgba(255,120,120,.2)');
    glow.addColorStop(1, 'rgba(255,120,120,0)');
    g.save(); g.translate(0, gy); g.scale(1, 0.62); g.translate(0, -gy);
    g.fillStyle = glow; g.fillRect(0, 0, W, gy * 2);
    g.restore();
    // the first stars are drawn per frame (they twinkle while bytes land)
    // stratus streaks catching the last light
    g.save();
    g.filter = `blur(${2.5 * R}px)`;
    [[0.18, 0.2, 0.34, 4, 'rgba(255,140,170,.20)'], [0.46, 0.3, 0.3, 3, 'rgba(255,170,150,.22)'], [0.78, 0.16, 0.32, 3.5, 'rgba(240,130,190,.18)'], [0.62, 0.42, 0.25, 2.5, 'rgba(255,190,140,.22)'], [0.3, 0.46, 0.22, 2.5, 'rgba(255,160,150,.2)']].forEach(([fx, fy, fw, fh, col]) => {
      g.fillStyle = col;
      g.beginPath(); g.ellipse(fx * W, fy * gy, fw * W * 0.5, fh, 0, 0, TAU); g.fill();
    });
    g.restore();
    // far skyline at the horizon
    const rnd2 = seeded(21);
    g.fillStyle = 'rgba(78,30,104,.5)';
    for (let x = -10; x < W;) {
      const w = 10 + rnd2() * 26, h = 8 + rnd2() * 30 * (rnd2() > 0.8 ? 1.7 : 1);
      g.fillRect(x, gy - h, w, h + 1);
      if (rnd2() > 0.7) g.fillRect(x + w * 0.25, gy - h - 5, w * 0.5, 6);
      x += w + (rnd2() > 0.6 ? 0 : 3);
    }
    // neighbours, in hazy dusk colour, in the building's own units
    unitTransform(g);
    neighbour(g, -128, 150, 98, 3);
    neighbour(g, 524, 140, 90, 5);
  }

  function neighbour(g, x, w, top, seed) {
    const body = g.createLinearGradient(0, top, 0, BH);
    body.addColorStop(0, '#9a4f86'); body.addColorStop(0.5, '#6b3470'); body.addColorStop(1, '#3f2056');
    g.fillStyle = body;
    g.fillRect(x, top, w, BH - top);
    g.fillRect(x + w * 0.18, top - 10, w * 0.64, 11);
    g.fillRect(x + w * 0.34, top - 18, w * 0.32, 9);
    g.fillStyle = 'rgba(255,176,138,.5)';
    g.fillRect(x, top, w, 1.2); g.fillRect(x + w * 0.18, top - 10, w * 0.64, 1); g.fillRect(x + w * 0.34, top - 18, w * 0.32, 1);
    const rnd = seeded(seed * 13);
    for (let row = 0; row < 6; row += 1) {
      for (let col = 0; col < Math.floor(w / 17); col += 1) {
        g.fillStyle = rnd() > 0.14 ? 'rgba(30,14,44,.78)' : 'rgba(30,14,44,.4)';
        g.fillRect(x + 8 + col * 17, top + 10 + row * 15, 9, 9);
      }
    }
  }

  function buildRoad() {
    const [c, g] = newLayer();
    layers.road = c;
    const y0 = L.groundY, ph = H - y0;
    const asphalt = g.createLinearGradient(0, y0, 0, H);
    asphalt.addColorStop(0, '#2b1734'); asphalt.addColorStop(0.5, '#1b0f24'); asphalt.addColorStop(1, '#0f0814');
    g.fillStyle = asphalt; g.fillRect(0, y0, W, ph);
    // wet sheen carrying the horizon colour
    const sheen = g.createLinearGradient(0, y0, 0, H);
    sheen.addColorStop(0, 'rgba(255,140,120,.30)'); sheen.addColorStop(0.5, 'rgba(216,85,124,.10)'); sheen.addColorStop(1, 'rgba(216,85,124,0)');
    g.fillStyle = sheen; g.fillRect(0, y0, W, ph);
    // curb
    g.fillStyle = 'rgba(255,196,210,.34)'; g.fillRect(0, y0, W, 1.2);
    g.fillStyle = 'rgba(12,5,18,.55)'; g.fillRect(0, y0 + 1.2, W, 2.2);
    // broken highlights of a wet street
    const rnd = seeded(5);
    for (let i = 0; i < 26; i += 1) {
      const x = rnd() * W, y = y0 + 6 + rnd() * (ph - 8), w = 20 + rnd() * 80;
      const gr = g.createLinearGradient(x, 0, x + w, 0);
      gr.addColorStop(0, 'rgba(255,170,190,0)'); gr.addColorStop(0.5, `rgba(255,170,190,${(0.05 + rnd() * 0.07).toFixed(3)})`); gr.addColorStop(1, 'rgba(255,170,190,0)');
      g.fillStyle = gr; g.fillRect(x, y, w, 1);
    }
  }

  function buildFront() {
    const [c, g] = newLayer();
    layers.front = c;
    const v = g.createLinearGradient(0, 0, 0, H);
    v.addColorStop(0, 'rgba(14,5,24,.34)'); v.addColorStop(0.28, 'rgba(14,5,24,0)'); v.addColorStop(0.9, 'rgba(10,3,16,0)'); v.addColorStop(1, 'rgba(10,3,16,.45)');
    g.fillStyle = v; g.fillRect(0, 0, W, H);
    const side = g.createLinearGradient(L.rx0 - 40, 0, W, 0);
    side.addColorStop(0, 'rgba(14,5,24,.22)'); side.addColorStop(0.1, 'rgba(14,5,24,0)'); side.addColorStop(0.92, 'rgba(14,5,24,0)'); side.addColorStop(1, 'rgba(14,5,24,.3)');
    g.fillStyle = side; g.fillRect(L.rx0 - 40, 0, W, H);
  }

  /* ---- the facade ---- */
  function buildFacade() {
    const [c, g] = newLayer();
    layers.facade = c;
    unitTransform(g);
    const fill = (x, y, w, h, f) => { g.fillStyle = f; g.fillRect(x, y, w, h); };
    const vgrad = (y0, y1, stops) => { const gr = g.createLinearGradient(0, y0, 0, y1); stops.forEach(([t, col]) => gr.addColorStop(t, col)); return gr; };
    const shadowUnder = (x, y, w, h, a) => fill(x, y, w, h, vgrad(y, y + h, [[0, `rgba(44,14,66,${a})`], [1, 'rgba(44,14,66,0)']]));
    const slab = (x, y, w, h, col, hi = 'rgba(255,255,255,.65)') => {
      fill(x, y, w, h, col); fill(x, y, w, 0.9, hi); fill(x, y + h - 0.8, w, 0.8, 'rgba(70,30,80,.35)');
    };

    /* walls */
    fill(8, 72, 142, 128, PINK); fill(92, 62, 58, 10, PINK);
    fill(390, 72, 142, 128, SEA); fill(390, 62, 56, 10, SEA);
    fill(150, 40, 240, 160, CREAM); fill(170, 28, 200, 12, CREAM); fill(196, 17, 148, 11, CREAM); fill(232, 8, 76, 9, CREAM); fill(252, 3, 36, 5, SEA);

    /* stucco grain */
    g.save(); g.clip(L.sil);
    const rnd = seeded(11);
    for (let i = 0; i < 1500; i += 1) {
      g.fillStyle = rnd() > 0.5 ? 'rgba(255,255,255,.07)' : 'rgba(80,30,90,.06)';
      g.fillRect(rnd() * BW, rnd() * BH, 0.5 + rnd() * 1.2, 0.5 + rnd() * 1);
    }
    g.restore();

    /* ziggurat parapet: cornice slabs, shadows and flutes */
    [[146, 394, 40], [166, 374, 28], [192, 348, 17], [228, 312, 8]].forEach(([x0, x1, y]) => {
      shadowUnder(x0 + 4, y + 3, x1 - x0 - 8, 8, 0.4);
      slab(x0, y, x1 - x0, 3.2, CREAM_D);
    });
    slab(248, 1.5, 44, 2.5, SEA_D);
    const flutes = (x0, x1, y0, y1, step = 24) => {
      for (let x = x0; x <= x1; x += step) {
        fill(x, y0, 1, y1 - y0, 'rgba(90,40,100,.16)'); fill(x + 1, y0, 0.7, y1 - y0, 'rgba(255,255,255,.3)');
      }
    };
    flutes(198, 342, 34, 40); flutes(222, 318, 23, 28); flutes(252, 288, 12.5, 17, 18);

    /* sign band recess */
    fill(SIGN.x0, SIGN.y0, SIGN.x1 - SIGN.x0, SIGN.y1 - SIGN.y0, SEA_D);
    fill(SIGN.x0 + 2, SIGN.y0 + 2, SIGN.x1 - SIGN.x0 - 4, SIGN.y1 - SIGN.y0 - 4, CREAM);
    fill(SIGN.x0 + 4, SIGN.y0 + 4, SIGN.x1 - SIGN.x0 - 8, SIGN.y1 - SIGN.y0 - 8, vgrad(SIGN.y0, SIGN.y1, [[0, '#2e1c40'], [0.55, '#1f1230'], [1, '#170c24']]));
    shadowUnder(SIGN.x0 + 4, SIGN.y0 + 4, SIGN.x1 - SIGN.x0 - 8, 7, 0.55);
    fill(SIGN.x0 + 4, SIGN.y0 + 4, SIGN.x1 - SIGN.x0 - 8, 0.7, 'rgba(0,0,0,.4)');
    fill(SIGN.x0 + 4, SIGN.y1 - 4.7, SIGN.x1 - SIGN.x0 - 8, 0.7, 'rgba(255,214,240,.18)');
    for (const [sx, sy] of [[SIGN.x0 + 1, SIGN.y0 + 1], [SIGN.x1 - 1, SIGN.y0 + 1], [SIGN.x0 + 1, SIGN.y1 - 1], [SIGN.x1 - 1, SIGN.y1 - 1]]) {
      g.fillStyle = '#7fb9aa'; g.beginPath(); g.arc(sx, sy, 1.1, 0, TAU); g.fill();
    }
    // sign band lower trim and speed lines
    slab(SIGN.x0 - 2, SIGN.y1, SIGN.x1 - SIGN.x0 + 4, 3, CREAM_D);
    shadowUnder(SIGN.x0, SIGN.y1 + 3, SIGN.x1 - SIGN.x0, 7, 0.35);
    fill(160, 106, 210, 2, SEA_D); fill(160, 110.5, 210, 1.2, PINK_D); fill(160, 114, 210, 1.2, SEA_D);

    /* sunburst over the entrance */
    g.save();
    g.beginPath(); g.rect(240, 118, 60, 33); g.clip();
    for (let i = 0; i < 9; i += 1) {
      const a0 = Math.PI + (i / 9) * Math.PI, a1 = Math.PI + ((i + 1) / 9) * Math.PI;
      g.fillStyle = i % 2 ? PINK : SEA;
      g.beginPath(); g.moveTo(270, 151); g.arc(270, 151, 29, a0, a1); g.closePath(); g.fill();
    }
    g.strokeStyle = 'rgba(90,40,100,.28)'; g.lineWidth = 0.6;
    for (let i = 0; i <= 9; i += 1) {
      const a = Math.PI + (i / 9) * Math.PI;
      g.beginPath(); g.moveTo(270, 151); g.lineTo(270 + Math.cos(a) * 29, 151 + Math.sin(a) * 29); g.stroke();
    }
    g.fillStyle = CREAM; g.beginPath(); g.arc(270, 151, 8, Math.PI, TAU); g.fill();
    g.strokeStyle = CREAM_D; g.lineWidth = 1.4; g.beginPath(); g.arc(270, 151, 29.6, Math.PI, TAU); g.stroke();
    g.restore();

    /* entrance: canopy, doors, steps */
    shadowUnder(226, 154, 88, 9, 0.5);
    slab(222, 150, 96, 4, CREAM_D);
    fill(240, 156, 60, 44, CREAM_D);
    fill(242, 158, 56, 42, vgrad(158, 200, [[0, '#2b1a3a'], [1, '#150b20']]));
    fill(269, 158, 2, 42, CREAM_D);
    fill(242, 158, 56, 0.8, 'rgba(0,0,0,.4)');
    g.fillStyle = 'rgba(255,214,240,.1)'; g.beginPath(); g.moveTo(248, 158); g.lineTo(258, 158); g.lineTo(246, 190); g.lineTo(244, 190); g.fill();
    slab(236, 196, 68, 4, CREAM_D); slab(231, 199, 78, 1.4, CREAM_D, 'rgba(255,255,255,.4)');
    for (const sx of [229, 303]) { fill(sx, 166, 8, 9, '#3a2448'); fill(sx, 166, 8, 1, 'rgba(255,255,255,.25)'); }
    // pilasters beside the doors
    for (const px of [160, 354]) { fill(px, 124, 14, 76, PINK); flutes(px + 2, px + 11, 126, 190); }

    /* left wing: parapet and windows */
    shadowUnder(12, 75, 136, 7, 0.4); slab(6, 72, 146, 3.2, PINK_D);
    shadowUnder(94, 65, 54, 7, 0.4); slab(90, 62, 62, 3.2, PINK_D);
    WINDOWS.forEach(({ x, y }) => {
      g.fillStyle = CREAM;
      g.beginPath(); g.rect(x - 3, y - 3, WIN_W + 6, WIN_H + 6); g.rect(x, y, WIN_W, WIN_H);
      g.fill('evenodd');
      fill(x - 3, y - 3, WIN_W + 6, 0.8, 'rgba(255,255,255,.7)');
      fill(x - 4.5, y + WIN_H + 3, WIN_W + 9, 2.6, CREAM_D); fill(x - 4.5, y + WIN_H + 3, WIN_W + 9, 0.7, 'rgba(255,255,255,.6)');
      shadowUnder(x - 3, y + WIN_H + 5.6, WIN_W + 6, 5, 0.3);
    });
    WIN_ROWS.forEach((y) => {                                    // eyebrow ledges, a shadow under each
      shadowUnder(10, y - 4.5 + 3.4, 138, 9, 0.5);
      slab(6, y - 7.2, 146, 3.4, CREAM_D);
      fill(6, y - 8, 146, 0.8, 'rgba(255,255,255,.75)');
      g.fillStyle = CREAM_D; g.beginPath(); g.ellipse(6.5, y - 5.5, 1.1, 1.7, 0, 0, TAU); g.fill();
    });
    fill(8, 187, 142, 13, vgrad(187, 200, [[0, PINK_D], [1, '#c58aa4']]));
    fill(8, 187, 142, 0.8, 'rgba(255,255,255,.45)');

    /* centre body plinth */
    fill(150, 192, 240, 8, vgrad(192, 200, [[0, SEA_D], [1, '#76ad9f']]));
    fill(150, 192, 240, 0.8, 'rgba(255,255,255,.45)');

    /* right wing: speed lines, porthole, shopfront */
    shadowUnder(394, 75, 76, 7, 0.4); slab(388, 72, 86, 3.2, SEA_D);
    shadowUnder(392, 65, 52, 7, 0.4); slab(388, 62, 60, 3.2, SEA_D);
    [79, 155].forEach((y) => { shadowUnder(392, y + 0.4, 80, 9, 0.5); slab(388, y - 3.2, 86, 3.4, CREAM_D); fill(388, y - 3.6, 86, 0.8, 'rgba(255,255,255,.75)'); });
    fill(394, 132, 76, 1.8, PINK_D); fill(394, 136, 76, 1.2, SEA_D); fill(394, 139.5, 76, 1.2, PINK_D);
    // porthole
    const px = 428, py = 108;
    g.fillStyle = 'rgba(44,14,66,.4)'; g.beginPath(); g.arc(px + 0.6, py + 1.6, 19, 0, TAU); g.fill();
    g.fillStyle = CREAM; g.beginPath(); g.arc(px, py, 18.5, 0, TAU); g.fill();
    g.fillStyle = PINK_D; g.beginPath(); g.arc(px, py, 15, 0, TAU); g.fill();
    g.fillStyle = CREAM_D; g.beginPath(); g.arc(px, py, 13, 0, TAU); g.fill();
    const pg = g.createLinearGradient(px, py - 11, px, py + 11);
    pg.addColorStop(0, '#6a3a78'); pg.addColorStop(0.55, '#4a2660'); pg.addColorStop(1, '#2a1740');
    g.fillStyle = pg; g.beginPath(); g.arc(px, py, 11.2, 0, TAU); g.fill();
    g.save(); g.beginPath(); g.arc(px, py, 11.2, 0, TAU); g.clip();
    g.fillStyle = 'rgba(255,210,230,.16)'; g.beginPath(); g.moveTo(px - 12, py + 6); g.lineTo(px - 2, py - 12); g.lineTo(px + 2, py - 12); g.lineTo(px - 8, py + 12); g.fill();
    g.fillStyle = 'rgba(30,10,45,.5)'; g.fillRect(px - 12, py - 12, 24, 3.6);
    g.restore();
    g.strokeStyle = 'rgba(255,255,255,.55)'; g.lineWidth = 0.7; g.beginPath(); g.arc(px, py, 18.5, Math.PI * 1.1, Math.PI * 1.7); g.stroke();
    for (let i = 0; i < 8; i += 1) { const a = (i / 8) * TAU + 0.2; g.fillStyle = '#d7baa0'; g.beginPath(); g.arc(px + Math.cos(a) * 14, py + Math.sin(a) * 14, 0.9, 0, TAU); g.fill(); }
    // shopfront
    shadowUnder(392, 166, 80, 8, 0.45); slab(388, 161, 86, 4, SEA_D);
    for (let i = 0; i < 3; i += 1) {
      const x = 398 + i * 24;
      fill(x - 2, 168, 24, 23, CREAM);
      fill(x, 170, 20, 19, vgrad(170, 189, [[0, '#4a2a58'], [1, '#26143a']]));
      g.fillStyle = 'rgba(255,214,240,.12)'; g.beginPath(); g.moveTo(x + 2, 170); g.lineTo(x + 8, 170); g.lineTo(x + 2, 186); g.fill();
    }
    fill(390, 191, 84, 9, vgrad(191, 200, [[0, SEA_D], [1, '#76ad9f']]));
    fill(390, 191, 84, 0.8, 'rgba(255,255,255,.45)');

    /* glass-block tower */
    shadowUnder(476, 55, 44, 8, 0.4);
    slab(470, 52, 56, 3.4, CREAM_D);
    slab(478, 46, 40, 3.4, CREAM_D); fill(478, 49.4, 40, 2.6, CREAM);
    fill(472, 55, 52, 145, CREAM);
    const bl = seeded(31);
    for (let row = 0; row < 26; row += 1) {
      for (let col = 0; col < 8; col += 1) {
        const x = 478 + col * 5, y = 58 + row * 5, t = 0.1 * (bl() - 0.5);
        g.fillStyle = rgb(lighten(hexRgb('#6fb8b4'), clamp(0.12 + t, 0, 0.4)));
        g.fillRect(x + 0.4, y + 0.4, 4.2, 4.2);
        g.fillStyle = 'rgba(255,255,255,.28)'; g.fillRect(x + 0.7, y + 0.7, 1.8, 0.7);
        g.fillStyle = 'rgba(20,50,70,.25)'; g.fillRect(x + 0.4, y + 3.8, 4.2, 0.8);
      }
    }
    const cyl = g.createLinearGradient(478, 0, 518, 0);
    cyl.addColorStop(0, 'rgba(30,10,50,.5)'); cyl.addColorStop(0.18, 'rgba(30,10,50,0)'); cyl.addColorStop(0.7, 'rgba(255,255,255,.1)'); cyl.addColorStop(1, 'rgba(30,10,50,.55)');
    g.fillStyle = cyl; g.fillRect(478, 58, 40, 130);
    fill(472, 188, 52, 12, vgrad(188, 200, [[0, SEA_D], [1, '#76ad9f']])); fill(472, 188, 52, 0.8, 'rgba(255,255,255,.45)');
    slab(470, 186, 56, 3, CREAM_D);

    /* the two fins */
    const fin = (x, y0, w, y1, col, dark) => { fill(x, y0, w, y1 - y0, col); fill(x, y0, 1.6, y1 - y0, 'rgba(255,255,255,.45)'); fill(x + w - 1.6, y0, 1.6, y1 - y0, dark); };
    shadowUnder(144, 156, 16, 6, 0.35);
    fin(142, 30, 20, 156, SEA, 'rgba(70,30,80,.28)');
    fin(146, 22, 12, 30, SEA, 'rgba(70,30,80,.28)'); fin(149, 14, 6, 22, SEA, 'rgba(70,30,80,.28)');
    fill(147, 34, 1, 118, 'rgba(90,40,100,.3)'); fill(152, 34, 1, 118, 'rgba(90,40,100,.3)'); fill(155.5, 34, 1, 118, 'rgba(90,40,100,.3)');
    fill(140, 154, 24, 3.2, CREAM_D); fill(140, 154, 24, 0.8, 'rgba(255,255,255,.65)');
    // blade fin carrying the status word
    shadowUnder(374, 158, 22, 6, 0.4);
    fill(372, 14, 26, 144, CREAM); fill(376, 8, 18, 6, CREAM); fill(380, 4, 10, 4, CREAM);
    fill(372, 14, 26, 0.9, 'rgba(255,255,255,.7)'); fill(376, 8, 18, 0.9, 'rgba(255,255,255,.7)'); fill(380, 4, 10, 0.9, 'rgba(255,255,255,.7)');
    fill(372, 14, 1.4, 144, 'rgba(255,255,255,.5)'); fill(396.6, 14, 1.4, 144, 'rgba(70,30,80,.3)');
    fill(BLADE.px0 - 2, BLADE.py0 - 2, BLADE.px1 - BLADE.px0 + 4, BLADE.py1 - BLADE.py0 + 4, SEA_D);
    fill(BLADE.px0, BLADE.py0, BLADE.px1 - BLADE.px0, BLADE.py1 - BLADE.py0, vgrad(BLADE.py0, BLADE.py1, [[0, '#2e1c40'], [0.5, '#1f1230'], [1, '#170c24']]));
    fill(BLADE.px0, BLADE.py0, BLADE.px1 - BLADE.px0, 5, vgrad(BLADE.py0, BLADE.py0 + 5, [[0, 'rgba(0,0,0,.5)'], [1, 'rgba(0,0,0,0)']]));
    fill(372, 156, 26, 3, CREAM_D);

    /* dusk: the multiply pass that turns pastel stucco into evening, then the last light on the edges */
    g.save(); g.clip(L.sil);
    g.globalCompositeOperation = 'multiply';
    fill(0, 0, BW, BH, vgrad(0, BH, [[0, '#ffe6cf'], [0.2, '#fbd9de'], [0.5, '#dbb4d6'], [0.78, '#bb9ac9'], [1, '#8a6aa8']]));
    g.globalCompositeOperation = 'source-over';
    fill(0, 0, BW, 70, vgrad(0, 70, [[0, 'rgba(255,170,120,.22)'], [1, 'rgba(255,170,120,0)']]));
    fill(0, 168, BW, 32, vgrad(168, 200, [[0, 'rgba(30,10,50,0)'], [1, 'rgba(30,10,50,.45)']]));
    g.restore();
  }

  /* ---- sign and blade tube canvases ---- */
  function neonCanvases(path, w, h, tw, color) {
    const mkc = () => { const c = mk(w, h); const g = c.getContext('2d'); g.lineCap = 'round'; g.lineJoin = 'round'; return [c, g]; };
    const [dark, d] = mkc(), [lit, l] = mkc(), [core, k] = mkc();
    d.strokeStyle = 'rgba(20,10,28,.5)'; d.lineWidth = tw + 1.8; d.stroke(path);
    d.strokeStyle = 'rgba(59,37,68,.8)'; d.lineWidth = tw; d.stroke(path);
    d.save(); d.translate(-tw * 0.16, -tw * 0.2); d.strokeStyle = 'rgba(176,134,196,.46)'; d.lineWidth = Math.max(0.8, tw * 0.26); d.stroke(path); d.restore();
    const base = hexRgb(color);
    l.strokeStyle = rgb(base); l.lineWidth = tw; l.stroke(path);
    l.strokeStyle = rgb(lighten(base, 0.38)); l.lineWidth = tw * 0.62; l.stroke(path);
    k.strokeStyle = rgb(lighten(base, 0.9)); k.lineWidth = Math.max(1, tw * 0.34); k.stroke(path);
    return { dark, lit, core };
  }

  function buildSign() {
    const U = L.s * R, pad = 22;
    const text = S.text;
    const lay = layoutText(text);
    const xs = 0.82;
    const k = Math.min(TEXT.hMax / 10, (TEXT.x1 - TEXT.x0) / (lay.width * xs));
    const tw = clamp(1.25 + k * 0.38, 1.8, 3.2) * U;
    const ox = SIGN.x0 - pad, oy = SIGN.y0 - pad;
    const w = (SIGN.x1 - SIGN.x0 + pad * 2) * U, h = (SIGN.y1 - SIGN.y0 + pad * 2) * U;
    const textW = lay.width * xs * k;
    const x0 = (TEXT.x0 + TEXT.x1) / 2 - textW / 2 - ox, y0 = TEXT.cy - 5 * k - oy;
    const path = new Path2D();
    lay.items.forEach(({ g, x }) => path.addPath(g.path, { a: xs * k * U, b: 0, c: 0, d: k * U, e: (x0 + x * xs * k) * U, f: y0 * U }));
    const sets = neonCanvases(path, w, h, tw, NEON);
    const red = neonCanvases(path, w, h, tw, '#ff3b57');
    const work = () => { const c = mk(w, h); return [c, c.getContext('2d')]; };
    const [wc, wcx] = work(), [wk, wkx] = work(), [wf, wfx] = work(), [wr, wrx] = work();
    // one column per letter (split halfway between neighbours), so a new sign can power on tube by tube
    const spans = lay.items.map(({ g, x }) => [(x0 + x * xs * k) * U, (x0 + (x + g.w) * xs * k) * U]);
    const cols = spans.map(([a, b], i) => [i ? (spans[i - 1][1] + a) / 2 : 0, i < spans.length - 1 ? (b + spans[i + 1][0]) / 2 : w]);
    S.sign = { ox, oy, w, h, U, ...sets, red: red.lit, wc, wcx, wk, wkx, wf, wfx, wr, wrx,
      left: (x0 - tw / U) * U, right: (x0 + textW + tw / U) * U, tw, cols };
  }

  function bladeWord(status) {
    const options = BLADE_WORDS[status];
    if (!options) return '';
    const avail = (BLADE.py1 - BLADE.py0 - 8);
    return options.find((word) => (avail / word.length) * L.s >= 8.2) || options[options.length - 1];
  }

  function buildBlade() {
    const word = S.bladeWord;
    if (!word) { S.blade = null; return; }
    const U = L.s * R, pad = 14;
    const ox = BLADE.x0 - pad, oy = BLADE.y0 - pad;
    const w = (BLADE.x1 - BLADE.x0 + pad * 2) * U, h = (BLADE.y1 - BLADE.y0 + pad * 2) * U;
    const avail = BLADE.py1 - BLADE.py0 - 8;
    const pitch = Math.min(avail / word.length, 14.5);
    const k = pitch * 0.72 / 10;
    const startY = (BLADE.py0 + BLADE.py1) / 2 - (word.length * pitch) / 2 + (pitch - 10 * k) / 2 - oy;
    const path = new Path2D();
    [...word].forEach((ch, i) => {
      const g = GLYPHS[ch];
      if (!g) return;
      const xs = Math.min(1, 12 / Math.max(6, g.w * k));
      path.addPath(g.path, { a: k * U * xs, b: 0, c: 0, d: k * U, e: (BLADE.px0 + BLADE.px1) / 2 * U - ox * U - (g.w * k * xs * U) / 2, f: (startY + i * pitch) * U });
    });
    const tw = clamp(0.95 + k * 0.55, 1.2, 2.1) * U;
    const sets = neonCanvases(path, w, h, tw, BLADE_COLOR[S.bk] || '#5ef2e4');
    // letter rows in the blade canvas, for the roll-in
    const rows = [...word].map((_, i) => [Math.max(0, (startY + i * pitch - (pitch - 10 * k) / 2) * U), Math.min(h, (startY + (i + 1) * pitch - (pitch - 10 * k) / 2) * U)]);
    rows[0][0] = 0; rows[rows.length - 1][1] = h;
    const wk = mk(w, h), wc = mk(w, h);
    S.blade = { ox, oy, w, h, ...sets, wk, wkx: wk.getContext('2d'), wc, wcx: wc.getContext('2d'), rows, key: S.bk };
  }

  /* ---- sizing ---- */
  function resize() {
    const box = canvas.getBoundingClientRect();
    R = Math.min(window.devicePixelRatio || 1, 2);
    W = Math.max(1, Math.round(box.width));
    H = Math.max(1, Math.round(box.height));
    canvas.width = Math.round(W * R);
    canvas.height = Math.round(H * R);
    if (box.width < 20 || box.height < 20) { W = 0; return; }
    layout();
    buildBack(); buildRoad(); buildFacade(); buildFront();
    layers.refl = mk(W * R, (H - L.groundY) * R);
    layers.tmp = mk(W * R, (H - L.groundY) * R);
    S.bladeWord = bladeWord(S.bk);
    S.prevSign = null; S.prevBlade = null;
    buildSign(); buildBlade();
    draw(0);
  }

  /* ---- model ---- */
  function snapAll() {
    S.I = S.It; S.humK = S.humKT; S.amp = S.ampT;
    S.lanes.forEach((ln) => { ln.s = ln.t; ln.steady = ln.t; ln.ign = -1; });
    S.win.forEach((w) => { w.b = w.bt; w.c0 = w.c0t.slice(); w.c1 = w.c1t.slice(); });
    if (!running) {
      S.sput = -9; S.bladeT0 = -9;
      S.prevSign = null; S.prevBlade = null; S.selT0 = -9; S.trip = -9; S.sparks = []; S.rings = []; S.flares = []; S.openT0 = -9;
      S.night = S.nightT; S.twk = 0; S.beamW = 0; S.beamOn = S.beamOnT;
      S.cars.forEach((car, key) => { if (car.at === 0) S.cars.delete(key); else { car.a = 1; car.v = 0; car.brake = 1; } });
    }
  }

  /** A download finished: rain rings on the wet street, the outline chases round the hotel, flares rise. */
  function celebrate() {
    const r = seeded(Math.floor(clock * 977) + 5);
    const gy = L.groundY, ph = H - gy;
    for (let i = 0; i < 9; i += 1) S.rings.push({ x: mix(L.rx0 + 20, W - 20, r()), y: gy + 4 + r() * Math.max(2, ph - 8), t0: clock + r() * 0.75, size: 0.7 + r() * 0.6 });
    S.openT0 = clock;
    const cols = ['#5ef2e4', '#ff5fa8', '#7ff0b2', '#ffc46b', '#ff5fa8'];
    S.flares = [[34, 72], [112, 62], [418, 62], [458, 72], [540, 80]].map(([x, y], i) => ({ x, y, h: 34 + r() * 22, drift: (r() - 0.5) * 14, d: 0.1 + i * 0.08 + r() * 0.05, col: hexRgb(cols[i]) }));
  }

  function update(next) {
    const prev = model;
    model = next || EMPTY;
    const sel = model.selected;
    const id = sel ? sel.id : null;
    const same = id === S.id && id !== null;
    const status = sel ? sel.status : '';
    const animate = running && sel && status === 'downloading' && sel.rate > 0;

    // lanes: real fractions only
    let targets = [];
    if (sel) {
      const raw = sel.lanes && sel.lanes.length ? sel.lanes : [sel.progress];
      const all = status === 'completed' || status === 'seeding' || !sel.known;
      targets = raw.map((v) => (all ? 1 : clamp(v, 0, 1)));
    }
    let reset = !same || targets.length !== S.lanes.length;
    if (reset) {
      S.lanes = targets.map((t, i) => ({ t, s: t, steady: t, ign: -1, seed: i * 7.7 + 3 }));
    } else {
      targets.forEach((t, i) => {
        const ln = S.lanes[i];
        if (animate && t > ln.t + 1e-6) { if (ln.ign < 0) ln.steady = ln.s; ln.ign = 0; ln.seed = hash(clock * 13 + i) * 100; }
        ln.t = t;
      });
    }
    // sign lettering
    const text = sel ? signText(sel.name) : 'DELTA';
    if (!same) { S.sput = -9; S.trip = -9; S.sparks = []; }
    // a live job failing trips the breaker: a surge, a stutter, sparks, then the kept bytes at low glow
    if (same && S.status !== 'error' && status === 'error' && running) {
      S.trip = clock;
      if (sel.known) S.sput = clock;
      const r = seeded(Math.floor(clock * 1000));
      S.sparks = Array.from({ length: 16 }, () => ({ x: mix(SIGN.x0 + 20, SIGN.x1 - 20, r()), y: SIGN.y1 - 2, vx: (r() - 0.5) * 70, vy: -20 - r() * 50, d: r() * 0.12, life: 0.55 + r() * 0.45 }));
    }
    // blade word: the status, or the step ffmpeg is on while the engine still says 'downloading'
    const bk = sel ? (sel.phase && BLADE_WORDS[sel.phase] ? sel.phase : status) : '';
    const keyChanged = bk !== S.bk;
    const prevKey = S.bk;
    // selection change: keep the old sign and blade to fade them out, then power the new ones on
    const selChange = running && L && !same && (S.id !== null || id !== null) && S.sign;
    if (selChange) { S.prevSign = S.sign; S.prevBlade = S.blade; S.pbT0 = clock; S.sign = null; S.selT0 = clock; }
    S.id = id; S.status = status; S.bk = bk; S.rate = sel ? sel.rate : 0;
    if (keyChanged || reset || !S.bladeWord) {
      if (L) {
        if (running && same && prevKey && S.blade && !selChange) { S.prevBlade = S.blade; S.pbT0 = clock; }
        S.bladeWord = bladeWord(bk); buildBlade();
      }
      if (running && prevKey !== undefined && (same || selChange)) S.bladeT0 = clock + (selChange ? FADE_OUT : 0.16); else S.bladeT0 = -9;
    }
    // intensity of the lit tubes
    let level = 0;
    if (sel) {
      if (status === 'completed' || status === 'seeding') level = 1;
      else if (!sel.known) level = status === 'error' ? 0 : 0.15;
      else if (status === 'downloading') level = 1;
      else if (status === 'connecting' || status === 'waiting') level = 0.6;
      else if (status === 'error') level = 0.45;
      else level = 0.35;
    }
    S.It = level;
    S.humKT = animate ? 1 : 0;
    const lr = Math.log2(1 + (sel ? sel.rate : 0) / 65536);
    S.humHz = clamp(0.5 + 0.2 * lr, 0.5, 2.2);
    S.humA = clamp(0.045 + 0.014 * lr, 0.045, 0.16);
    S.ampT = running ? clamp(Math.log2(1 + model.totalRate / 131072) / 6, 0, 1) : 0;
    // searchlights: sweep speed from the total rate, parked at 0
    S.beamWT = running && model.totalRate > 0 ? clamp(0.18 + 0.075 * rateLog(model.totalRate, 131072), 0.18, 0.85) : 0;
    const anyLive = model.jobs.some((j) => j.status === 'downloading' && j.rate > 0);
    S.beamOnT = model.jobs.some((j) => j.status === 'downloading' || j.status === 'connecting' || j.status === 'seeding') ? 1 : 0.45;
    S.twkT = running && anyLive ? 1 : 0;                      // stars twinkle only while bytes land
    S.nightT = clamp(model.queueProgress || 0, 0, 1);       // more of the queue done = later, darker, more neon

    // cars: one per downloading job (up to 6), speed from that job's rate, stopped at rate 0
    const driving = model.jobs.filter((j) => j.status === 'downloading').sort((a, b) => a.id - b.id).slice(0, MAX_CARS);
    const seen = new Set();
    driving.forEach((j, i) => {
      seen.add(j.id);
      let car = S.cars.get(j.id);
      if (!car) {
        const hsh = hash(j.id * 9.13);
        car = { id: j.id, u: (i * 0.618 + hsh * 0.12) % 1, v: 0, a: running ? 0 : 1, lane: i % 2, sub: (i >> 1) % 2, brake: 1 };
        S.cars.set(j.id, car);
      }
      car.vt = j.rate > 0 ? clamp(14 + 10 * rateLog(j.rate), 14, 120) : 0;   // units per second, log of the rate
      car.at = 1;
    });
    S.cars.forEach((car) => { if (!seen.has(car.id)) car.at = 0; });

    // completion events (any job): rings on the wet street and the grand opening
    let completedNow = false;
    model.jobs.forEach((j) => {
      const was = S.jobStat.get(j.id);
      const done = j.status === 'completed' || j.status === 'seeding';
      if (was && was !== 'completed' && was !== 'seeding' && done) completedNow = true;
      S.jobStat.set(j.id, j.status);
    });
    if (completedNow && running && L) celebrate();

    // windows: one per other job that is downloading, connecting, paused or waiting
    const others = model.jobs.filter((j) => j.id !== id && WINDOW_STATES.has(j.status)).sort((a, b) => a.id - b.id).slice(0, 9);
    S.slots = others.map((j) => {
      let e = S.win.get(j.id);
      const live = j.status === 'downloading';
      const warm = [255, 236, 184], warm2 = [255, 170, 86];
      const spec = live ? { bt: j.rate > 0 ? 0.84 : 0.8, c0: warm, c1: warm2 }
        : j.status === 'paused' ? { bt: 0.5, c0: [238, 164, 72], c1: [196, 112, 40] }
          : { bt: 0.3, c0: [226, 206, 196], c1: [172, 140, 152] };
      if (!e) { e = { b: spec.bt, c0: spec.c0.slice(), c1: spec.c1.slice(), phase: hash(j.id * 3.3) * TAU }; S.win.set(j.id, e); }
      e.bt = spec.bt; e.c0t = spec.c0; e.c1t = spec.c1; e.rate = live ? j.rate : 0; e.status = j.status;
      return e;
    });
    if (reset || !running) snapAll();
    if (text !== S.text || !S.sign) { S.text = text; if (L) buildSign(); }
    if (!running) draw(0);
  }

  /* ---- time ---- */
  function advance(dt) {
    clock += dt;
    const k = 1 - Math.exp(-dt / 0.2);
    S.I += (S.It - S.I) * k;
    S.humK += (S.humKT - S.humK) * k;
    if (S.humK > 0.01) S.humPhase += dt * TAU * S.humHz;
    S.amp += (S.ampT - S.amp) * k;
    if (S.amp > 0.004) { S.palmPhase += dt * TAU * 0.42; S.ripPhase += dt * TAU * (0.5 + 0.9 * S.amp); }
    const k6 = 1 - Math.exp(-dt / 0.6), k15 = 1 - Math.exp(-dt / 1.5);
    S.beamW += (S.beamWT - S.beamW) * k6;                 // the searchlights ease to a stop rather than snapping
    S.beamPhase += dt * S.beamW;
    S.beamOn += (S.beamOnT - S.beamOn) * k6;
    S.twk += (S.twkT - S.twk) * k6;
    if (S.twk > 0.01) S.twkPhase += dt;
    S.night += (S.nightT - S.night) * k15;
    S.cars.forEach((car, key) => {
      const was = car.v;
      car.v += (car.vt - car.v) * (1 - Math.exp(-dt / (car.vt < car.v ? 0.5 : 0.9)));
      car.brake += ((car.vt < was - 1 || car.vt === 0 ? 1 : 0) - car.brake) * (1 - Math.exp(-dt / 0.15));
      car.u += (car.v * L.s * dt) / Math.max(1, W - L.rx0 + 120);
      car.u -= Math.floor(car.u);
      car.a += (car.at - car.a) * (1 - Math.exp(-dt / 0.3));
      if (car.at === 0 && car.a < 0.01) S.cars.delete(key);
    });
    if (S.rings.length && S.rings.every((rg) => clock - rg.t0 > 1.3)) S.rings = [];
    if (S.flares.length && clock - S.openT0 > 2) S.flares = [];
    if (S.sparks.length && clock - S.trip > 1.4) S.sparks = [];
    if (S.prevSign && clock - S.selT0 > FADE_OUT) S.prevSign = null;
    if (S.prevBlade && clock > S.bladeT0 + 0.02) S.prevBlade = null;
    for (const ln of S.lanes) {
      if (ln.t < ln.s - 0.02) { ln.s = ln.t; ln.steady = ln.t; ln.ign = -1; } else ln.s += (ln.t - ln.s) * k;
      if (ln.ign >= 0) { ln.ign += dt; if (ln.ign >= IGN) ln.ign = -1; }
      if (ln.ign < 0) ln.steady = ln.s;
    }
    for (const w of S.slots) {
      w.b += (w.bt - w.b) * k;
      for (let i = 0; i < 3; i += 1) { w.c0[i] += (w.c0t[i] - w.c0[i]) * k; w.c1[i] += (w.c1t[i] - w.c1[i]) * k; }
      if (w.rate > 0) w.phase += dt * TAU * clamp(0.22 + 0.07 * Math.log2(1 + w.rate / 65536), 0.28, 0.9);
    }
  }

  /* ---- drawing ---- */
  function slice(g, src, xa, xb, alpha, h) {
    xa = Math.max(0, Math.round(xa)); xb = Math.min(src.width, Math.round(xb));
    if (xb - xa < 1 || alpha <= 0.002) return;
    g.globalAlpha = Math.min(1, alpha);
    g.drawImage(src, xa, 0, xb - xa, h, xa, 0, xb - xa, h);
  }

  function drawGlass(c) {
    c.save();
    unitTransform(c);
    c.clip(L.sil);
    const live = running;
    S.slots.forEach((e, i) => {
      const { x, y } = WINDOWS[i];
      // dark glass reflecting the dusk sky
      const top = skyColor((L.by + y * L.s) / L.groundY), bot = skyColor((L.by + (y + WIN_H) * L.s) / L.groundY);
      const gl = c.createLinearGradient(0, y, 0, y + WIN_H);
      gl.addColorStop(0, rgb(top.map((v) => v * 0.34 + 14))); gl.addColorStop(1, rgb(bot.map((v) => v * 0.3 + 12)));
      c.fillStyle = gl; c.fillRect(x, y, WIN_W, WIN_H);
      const breath = live && e.rate > 0 ? Math.sin(e.phase) * clamp(0.05 + 0.018 * Math.log2(1 + e.rate / 65536), 0.05, 0.17) : 0;
      const b = clamp(e.b * (1 + breath), 0, 1);
      if (b > 0.01) {
        const lg = c.createRadialGradient(x + WIN_W / 2, y + WIN_H * 0.62, 1, x + WIN_W / 2, y + WIN_H * 0.62, WIN_W * 0.75);
        lg.addColorStop(0, rgb(e.c0)); lg.addColorStop(1, rgb(e.c1));
        c.globalAlpha = b; c.fillStyle = lg; c.fillRect(x, y, WIN_W, WIN_H);
        c.globalAlpha = b * 0.3; c.fillStyle = '#3a1a30'; c.fillRect(x, y, WIN_W, WIN_H * 0.2);
        c.globalAlpha = 1;
      } else {
        c.fillStyle = 'rgba(255,214,240,.07)';
        c.beginPath(); c.moveTo(x, y + WIN_H); c.lineTo(x + 9, y); c.lineTo(x + 14, y); c.lineTo(x + 5, y + WIN_H); c.fill();
      }
      // mullions and the recess shadow
      c.fillStyle = 'rgba(248,234,216,.92)';
      c.fillRect(x + WIN_W / 2 - 0.6, y, 1.2, WIN_H); c.fillRect(x, y + WIN_H * 0.4, WIN_W, 1.1);
      const sh = c.createLinearGradient(0, y, 0, y + 6);
      sh.addColorStop(0, 'rgba(24,8,36,.5)'); sh.addColorStop(1, 'rgba(24,8,36,0)');
      c.fillStyle = sh; c.fillRect(x, y, WIN_W, 6);
      if (b > 0.05) {                                          // light spilling onto the wall
        const sp = c.createRadialGradient(x + WIN_W / 2, y + WIN_H / 2, 4, x + WIN_W / 2, y + WIN_H / 2, 32);
        sp.addColorStop(0, `rgba(255,190,110,${(0.2 * b).toFixed(3)})`); sp.addColorStop(1, 'rgba(255,190,110,0)');
        c.globalCompositeOperation = 'lighter'; c.fillStyle = sp; c.fillRect(x - 34, y - 30, WIN_W + 68, WIN_H + 60); c.globalCompositeOperation = 'source-over';
      }
    });
    // empty windows
    for (let i = S.slots.length; i < WINDOWS.length; i += 1) {
      const { x, y } = WINDOWS[i];
      const top = skyColor((L.by + y * L.s) / L.groundY), bot = skyColor((L.by + (y + WIN_H) * L.s) / L.groundY);
      const gl = c.createLinearGradient(0, y, 0, y + WIN_H);
      gl.addColorStop(0, rgb(top.map((v) => v * 0.34 + 14))); gl.addColorStop(1, rgb(bot.map((v) => v * 0.3 + 12)));
      c.fillStyle = gl; c.fillRect(x, y, WIN_W, WIN_H);
      c.fillStyle = 'rgba(255,214,240,.08)';
      c.beginPath(); c.moveTo(x, y + WIN_H); c.lineTo(x + 9, y); c.lineTo(x + 14, y); c.lineTo(x + 5, y + WIN_H); c.fill();
      c.fillStyle = 'rgba(248,234,216,.9)';
      c.fillRect(x + WIN_W / 2 - 0.6, y, 1.2, WIN_H); c.fillRect(x, y + WIN_H * 0.4, WIN_W, 1.1);
      const sh = c.createLinearGradient(0, y, 0, y + 6);
      sh.addColorStop(0, 'rgba(24,8,36,.5)'); sh.addColorStop(1, 'rgba(24,8,36,0)');
      c.fillStyle = sh; c.fillRect(x, y, WIN_W, 6);
    }
    c.restore();
  }

  function humFactor() {
    return 1 + S.humA * Math.sin(S.humPhase) * S.humK;
  }

  function drawWashes(c, lit, hum, blade) {
    c.save();
    unitTransform(c);
    c.clip(L.sil);
    c.globalCompositeOperation = 'lighter';
    if (lit > 0.01) {
      const a = lit * hum;
      c.save(); c.translate(264, 74); c.scale(1.9, 1);
      let gr = c.createRadialGradient(0, 0, 4, 0, 0, 78);
      gr.addColorStop(0, `rgba(255,79,154,${(0.26 * a).toFixed(3)})`); gr.addColorStop(1, 'rgba(255,79,154,0)');
      c.fillStyle = gr; c.fillRect(-90, -90, 180, 180);
      c.restore();
      c.save(); c.translate(264, 140); c.scale(2.2, 1);
      gr = c.createRadialGradient(0, 0, 4, 0, 0, 70);
      gr.addColorStop(0, `rgba(255,79,154,${(0.1 * a).toFixed(3)})`); gr.addColorStop(1, 'rgba(255,79,154,0)');
      c.fillStyle = gr; c.fillRect(-160, -80, 320, 160);
      c.restore();
    }
    if (blade) {
      const col = hexRgb(BLADE_COLOR[S.bk] || '#5ef2e4');
      const a = blade.level * blade.flick;
      const gr = c.createRadialGradient(385, 84, 3, 385, 84, 62);
      gr.addColorStop(0, rgb(col, (0.22 * a).toFixed(3))); gr.addColorStop(1, rgb(col, 0));
      c.fillStyle = gr; c.fillRect(300, 10, 170, 170);
    }
    c.restore();
  }

  /** Breaker trip: a surge, a stutter, then the kept bytes settle at their low glow. */
  function tripFactor() {
    const t = running ? clock - S.trip : 99;
    if (t < 0 || t >= TRIP_DUR) return 1;
    if (t < 0.07) return 1.7;
    if (t < 0.62) { const cell = Math.floor(t * 24); return hash(cell * 3.7 + 11) > 0.42 + t * 0.5 ? 0.35 + 0.95 * hash(cell + 2.2) : 0.04; }
    return mix(0.25, 1, (t - 0.62) / (TRIP_DUR - 0.62));
  }

  /** How far the selection-change sequence is: old sign fading (0..1) and each new letter's ignition. */
  function selPhase() {
    if (!running || S.selT0 < -1) return null;
    const t = clock - S.selT0;
    if (t > FADE_OUT + IGNITE + 0.05) return null;
    return t;
  }
  function letterIgnition(t, i, n) {
    const t0 = FADE_OUT + (n > 1 ? (i / (n - 1)) * (IGNITE - 0.24) : 0) + (hash(i * 5.3 + 1) - 0.5) * 0.05;
    const u = t - t0;
    if (u < 0) return 0;
    if (u >= 0.24) return 1;
    // buzz: irregular bursts that settle to steady, brighter as they go
    const cell = Math.floor(u * 42);
    return hash(cell * 1.91 + i * 7.1) > 0.78 - (u / 0.24) * 0.7 ? 0.45 + 0.55 * hash(cell + i) : 0.06;
  }

  function maskColumns(gx, cols, alphaOf) {
    gx.save();
    gx.globalCompositeOperation = 'destination-out';
    cols.forEach(([a, b], i) => {
      const f = alphaOf(i);
      if (f >= 0.999) return;
      gx.globalAlpha = 1 - clamp(f, 0, 1);
      gx.fillRect(a, 0, b - a, gx.canvas.height);
    });
    gx.restore();
  }

  function drawSign(c, hum) {
    const sg = S.sign;
    const sp = selPhase();
    const fadeIn = sp === null ? 1 : clamp(sp / FADE_OUT, 0, 1);
    // the old sign dims out first (its last lit frame is still in its work canvases)
    if (S.prevSign && sp !== null && sp < FADE_OUT) {
      const p = S.prevSign, a = 1 - easeOut(sp / FADE_OUT);
      const sx = L.bx + p.ox * L.s, sy = L.by + p.oy * L.s;
      c.save();
      c.globalAlpha = 1 - fadeIn; c.drawImage(p.dark, sx, sy, p.w / R, p.h / R);
      c.globalCompositeOperation = 'lighter';
      c.filter = `blur(${6 * L.s * R}px)`; c.globalAlpha = a * 0.9; c.drawImage(p.wc, sx, sy, p.w / R, p.h / R);
      c.filter = 'none'; c.globalCompositeOperation = 'source-over';
      c.globalAlpha = a; c.drawImage(p.wc, sx, sy, p.w / R, p.h / R); c.drawImage(p.wk, sx, sy, p.w / R, p.h / R);
      c.restore();
    }
    if (!sg) return 0;
    const sx = L.bx + sg.ox * L.s, sy = L.by + sg.oy * L.s, dw = sg.w / R, dh = sg.h / R;
    c.save(); c.globalAlpha = fadeIn; c.drawImage(sg.dark, sx, sy, dw, dh); c.restore();
    const lanes = S.lanes;
    if (!lanes.length) return 0;
    const { wcx, wkx, wfx, wrx } = sg;
    wcx.clearRect(0, 0, sg.w, sg.h); wkx.clearRect(0, 0, sg.w, sg.h); wfx.clearRect(0, 0, sg.w, sg.h); wrx.clearRect(0, 0, sg.w, sg.h);
    const laneW = (sg.right - sg.left) / lanes.length;
    const trip = tripFactor();
    const I = S.I * trip, Ic = Math.pow(Math.min(1, S.I), 1.35) * trip;
    const sput = running ? clock - S.sput : -1;
    let litSum = 0;
    lanes.forEach((ln, i) => {
      const x0 = sg.left + i * laneW;
      const shown = ln.s * laneW, steady = (ln.ign >= 0 ? ln.steady : ln.s) * laneW;
      litSum += ln.s;
      slice(wcx, sg.lit, x0, x0 + steady, I, sg.h); slice(wkx, sg.core, x0, x0 + steady, Ic, sg.h);
      if (ln.ign >= 0 && shown > steady) {
        const f = flick(ln.ign, ln.seed);
        slice(wcx, sg.lit, x0 + steady, x0 + shown, I * f, sg.h); slice(wkx, sg.core, x0 + steady, x0 + shown, Ic * f, sg.h);
      }
      if (ln.ign >= 0 && ln.s > 0.001) {                       // the front of the tube flares as bytes land
        const edge = x0 + shown, f = Math.max(0, 1 - ln.ign / 0.3) * (0.4 + 0.6 * flick(ln.ign, ln.seed + 5));
        slice(wfx, sg.lit, edge - 11 * sg.U, edge, f, sg.h);
      }
      if (sput >= 0 && sput < 0.5) slice(wrx, sg.red, x0 + shown, x0 + laneW, sputter(sput, ln.seed) * 0.95, sg.h);
    });
    let ign = 1;
    if (sp !== null) {                                          // power on tube by tube
      const n = sg.cols.length;
      const fs = sg.cols.map((_, i) => letterIgnition(sp, i, n));
      maskColumns(wcx, sg.cols, (i) => fs[i]); maskColumns(wkx, sg.cols, (i) => fs[i]);
      ign = fs.reduce((a, b) => a + b, 0) / Math.max(1, n);
    }
    const glow = hum * (1 + 0.3 * S.night);
    c.save();
    c.globalCompositeOperation = 'lighter';
    c.filter = `blur(${17 * L.s * R}px)`; c.globalAlpha = Math.min(1, 0.95 * glow); c.drawImage(wcx.canvas, sx, sy, dw, dh);
    c.filter = `blur(${6 * L.s * R}px)`; c.globalAlpha = Math.min(1, 1.0 * glow); c.drawImage(wcx.canvas, sx, sy, dw, dh);
    c.filter = `blur(${2.2 * L.s * R}px)`; c.globalAlpha = Math.min(1, 0.7 * glow); c.drawImage(wcx.canvas, sx, sy, dw, dh);
    c.filter = 'none'; c.globalAlpha = 1;
    c.globalCompositeOperation = 'source-over';
    c.drawImage(wcx.canvas, sx, sy, dw, dh);
    c.drawImage(wkx.canvas, sx, sy, dw, dh);
    c.globalCompositeOperation = 'lighter';
    if (lanes.some((ln) => ln.ign >= 0)) {
      c.filter = `blur(${7 * L.s * R}px)`; c.globalAlpha = 0.9; c.drawImage(wfx.canvas, sx, sy, dw, dh);
      c.filter = 'none'; c.globalAlpha = 0.55; c.drawImage(wfx.canvas, sx, sy, dw, dh);
    }
    if (sput >= 0 && sput < 0.5) {
      c.filter = `blur(${6 * L.s * R}px)`; c.globalAlpha = 0.9; c.drawImage(wrx.canvas, sx, sy, dw, dh);
      c.filter = 'none'; c.globalAlpha = 0.9; c.drawImage(wrx.canvas, sx, sy, dw, dh);
    }
    c.restore();
    return (litSum / lanes.length) * S.I * trip * ign;
  }

  /** Blade lettering: rolls in letter by letter from the top whenever its word changes. */
  function bladeRoll() {
    if (!running || S.bladeT0 < -1) return null;
    const t = clock - S.bladeT0;
    const n = S.blade ? S.blade.rows.length : 0;
    if (t > n * 0.055 + 0.25) return null;
    return t;
  }

  function drawBlade(c, hum) {
    const pb = S.prevBlade;
    if (pb && running) {                                        // the old word dims out first
      const span = Math.max(0.05, S.bladeT0 - S.pbT0);
      const a = clamp((S.bladeT0 - clock) / span, 0, 1);
      const sx = L.bx + pb.ox * L.s, sy = L.by + pb.oy * L.s;
      c.save();
      c.drawImage(pb.dark, sx, sy, pb.w / R, pb.h / R);
      c.globalCompositeOperation = 'lighter';
      c.filter = `blur(${3.4 * L.s * R}px)`; c.globalAlpha = a * 0.8; c.drawImage(pb.lit, sx, sy, pb.w / R, pb.h / R);
      c.filter = 'none'; c.globalCompositeOperation = 'source-over';
      c.globalAlpha = a; c.drawImage(pb.lit, sx, sy, pb.w / R, pb.h / R);
      c.restore();
      if (!S.blade || clock < S.bladeT0) return null;
    }
    const bd = S.blade;
    if (!bd) return null;
    const sx = L.bx + bd.ox * L.s, sy = L.by + bd.oy * L.s, dw = bd.w / R, dh = bd.h / R;
    const level = BLADE_LEVEL[S.bk] ?? 1;
    const live = S.status === 'downloading' ? hum : 1;
    const trip = S.bk === 'error' ? Math.min(1, tripFactor()) : 1;
    let lit = bd.lit, core = bd.core, f = trip;
    const rt = bladeRoll();
    if (rt !== null) {                                         // compose the letters that have rolled in so far
      const n = bd.rows.length;
      bd.wcx.clearRect(0, 0, bd.w, bd.h); bd.wkx.clearRect(0, 0, bd.w, bd.h);
      let sum = 0;
      bd.rows.forEach(([a, b], i) => {
        const fi = flick(rt - i * 0.055, 41 + i * 3.3, 0.18) * (rt - i * 0.055 < 0 ? 0 : 1);
        sum += fi;
        if (fi <= 0.002 || b - a < 1) return;
        bd.wcx.globalAlpha = fi; bd.wcx.drawImage(bd.lit, 0, a, bd.w, b - a, 0, a, bd.w, b - a);
        bd.wkx.globalAlpha = fi; bd.wkx.drawImage(bd.core, 0, a, bd.w, b - a, 0, a, bd.w, b - a);
      });
      bd.wcx.globalAlpha = 1; bd.wkx.globalAlpha = 1;
      lit = bd.wc; core = bd.wk; f = trip * Math.max(0.15, sum / n);
    }
    if (!pb || !running) c.drawImage(bd.dark, sx, sy, dw, dh);
    c.save();
    c.globalCompositeOperation = 'lighter';
    const glowF = rt !== null ? trip : f;
    c.filter = `blur(${10 * L.s * R}px)`; c.globalAlpha = Math.min(1, 0.9 * level * glowF * live); c.drawImage(lit, sx, sy, dw, dh);
    c.filter = `blur(${3.4 * L.s * R}px)`; c.globalAlpha = Math.min(1, 1.0 * level * glowF * live); c.drawImage(lit, sx, sy, dw, dh);
    c.filter = 'none';
    c.globalCompositeOperation = 'source-over';
    c.globalAlpha = Math.min(1, level * glowF); c.drawImage(lit, sx, sy, dw, dh);
    c.globalAlpha = Math.min(1, Math.pow(level, 1.3) * glowF); c.drawImage(core, sx, sy, dw, dh);
    c.restore();
    return { level, flick: f * live };
  }

  /** Strip-wise copy of a pavement layer with a horizontal wobble whose amplitude follows the total rate. */
  function wobbleDraw(c, src, y0, ph, alpha, op) {
    const A = S.amp * 2.6 * Math.max(0.6, L.s);
    c.save();
    c.globalAlpha = alpha; c.globalCompositeOperation = op;
    if (A < 0.05) { c.drawImage(src, 0, y0, W, ph); c.restore(); return; }
    const step = 2;
    for (let y = 0; y < ph; y += step) {
      const h = Math.min(step, ph - y), depth = y / ph;
      const dx = A * (0.35 + 0.65 * depth) * Math.sin(y * 0.55 + S.ripPhase) + A * 0.35 * Math.sin(y * 0.21 - S.ripPhase * 0.6);
      c.drawImage(src, 0, y * R, src.width, h * R, dx, y0 + y, W, h);
    }
    c.restore();
  }

  function drawReflection(c, hum, lit) {
    const gy = L.groundY, ph = H - gy;
    if (ph < 4) return;
    const hs = Math.min(gy - 4, BH * L.s * 0.8);
    const tmp = layers.tmp, refl = layers.refl;
    const t = tmp.getContext('2d'), r = refl.getContext('2d');
    t.setTransform(1, 0, 0, 1, 0, 0); t.globalAlpha = 1; t.globalCompositeOperation = 'source-over'; t.clearRect(0, 0, tmp.width, tmp.height);
    t.save(); t.translate(0, tmp.height); t.scale(1, -1);
    t.drawImage(canvas, 0, (gy - hs) * R, W * R, hs * R, 0, 0, tmp.width, tmp.height);
    t.restore();
    r.setTransform(1, 0, 0, 1, 0, 0); r.globalCompositeOperation = 'source-over'; r.clearRect(0, 0, refl.width, refl.height);
    r.filter = `blur(${1.6 * R}px)`; r.drawImage(tmp, 0, 0); r.filter = 'none';
    r.globalCompositeOperation = 'destination-in';
    const fade = r.createLinearGradient(0, 0, 0, refl.height);
    fade.addColorStop(0, 'rgba(0,0,0,1)'); fade.addColorStop(1, 'rgba(0,0,0,.12)');
    r.fillStyle = fade; r.fillRect(0, 0, refl.width, refl.height);
    r.globalCompositeOperation = 'source-over';
    wobbleDraw(c, refl, gy, ph, 0.42, 'source-over');
    // neon puddle: the lit tubes smeared down the wet street, rippling with the traffic
    const sg = S.sign;
    if (sg && lit > 0.01) {
      t.setTransform(1, 0, 0, 1, 0, 0); t.clearRect(0, 0, tmp.width, tmp.height);
      t.save();
      t.translate(0, ph * 0.95 * R); t.scale(R, -R);
      const sx = L.bx + sg.ox * L.s, dw = sg.w / R;
      t.filter = `blur(${2.4 * R}px)`;
      t.drawImage(sg.wc, sx, 0, dw, ph * 0.95);
      t.restore();
      t.filter = 'none';
      wobbleDraw(c, tmp, gy + 1, ph - 1, Math.min(1, 0.34 * hum * (1 + 0.3 * S.night)), 'lighter');
    }
  }

  /* ---- sky life: night deepening, stars, searchlights ---- */
  function drawNight(c) {
    const n = S.night;
    if (n < 0.005) return;
    const g = c.createLinearGradient(0, 0, 0, L.groundY);
    g.addColorStop(0, `rgba(12,4,28,${(0.55 * n).toFixed(3)})`);
    g.addColorStop(0.6, `rgba(34,10,52,${(0.36 * n).toFixed(3)})`);
    g.addColorStop(1, `rgba(60,16,60,${(0.18 * n).toFixed(3)})`);
    c.fillStyle = g; c.fillRect(0, 0, W, L.groundY);
  }

  function drawStars(c) {
    const gy = L.groundY, tw = S.twk;
    c.save();
    c.fillStyle = '#fff0fa';
    for (const st of STARS) {
      const y = st.y * gy * 0.46;
      let a = st.a * (1 - y / (gy * 0.5)) * (0.85 + 0.6 * S.night);
      if (tw > 0.01) a *= 1 + tw * 0.55 * Math.sin(st.p + S.twkPhase * TAU * st.w * 0.35);
      if (a <= 0.01) continue;
      c.globalAlpha = Math.min(1, a);
      c.beginPath(); c.arc(st.x * W, y, st.size, 0, TAU); c.fill();
    }
    c.restore();
  }

  function beam(c, ox, oy, ang, len, on) {
    const ex = Math.cos(ang), ey = Math.sin(ang);
    const g = c.createLinearGradient(ox, oy, ox + ex * len, oy + ey * len);
    g.addColorStop(0, `rgba(255,236,214,${(0.3 * on).toFixed(3)})`);
    g.addColorStop(0.35, `rgba(255,214,226,${(0.12 * on).toFixed(3)})`);
    g.addColorStop(1, 'rgba(255,200,230,0)');
    c.fillStyle = g;
    for (const [spread, a] of [[0.11, 0.3], [0.06, 0.45], [0.028, 0.7]]) {
      c.globalAlpha = a;
      c.beginPath(); c.moveTo(ox, oy);
      c.lineTo(ox + Math.cos(ang - spread) * len, oy + Math.sin(ang - spread) * len);
      c.lineTo(ox + Math.cos(ang + spread) * len, oy + Math.sin(ang + spread) * len);
      c.closePath(); c.fill();
    }
    c.globalAlpha = 1;
  }

  function drawBeams(c) {
    const on = S.beamOn;
    if (on < 0.02) return;
    const len = Math.hypot(W, H) * 0.9;
    const sw = Math.sin(S.beamPhase);
    c.save();
    c.beginPath(); c.rect(0, 0, W, L.groundY); c.clip();
    c.globalCompositeOperation = 'lighter';
    beam(c, L.bx + 58 * L.s, L.by + 74 * L.s, -Math.PI / 2 - 0.32 + 0.6 * sw, len, on);
    beam(c, L.bx + 498 * L.s, L.by + 50 * L.s, -Math.PI / 2 + 0.3 - 0.6 * Math.sin(S.beamPhase + 0.9), len, on);
    c.restore();
  }

  /* ---- street life: cars whose speed is each download's rate ---- */
  function drawCars(c, lane) {
    if (!S.cars.size) return;
    const gy = L.groundY, ph = H - gy;
    const s = clamp(L.s, 0.55, 1.2);
    const x0 = L.rx0 - 60, span = W - L.rx0 + 120;
    c.save();
    c.beginPath(); c.rect(0, gy + 1, W, ph); c.clip();
    for (const sub of [0, 1]) S.cars.forEach((car) => {
      if (car.lane !== lane || car.sub !== sub || car.a < 0.01) return;
      const dir = lane === 0 ? 1 : -1;
      const x = dir > 0 ? x0 + car.u * span : x0 + (1 - car.u) * span;
      const y = gy + ph * (lane === 0 ? (car.sub ? 0.82 : 0.68) : (car.sub ? 0.47 : 0.38));
      const len = 30 * s * (lane === 0 ? 1 : 0.86), ht = 6.4 * s * (lane === 0 ? 1 : 0.86);
      const front = x + dir * len / 2, back = x - dir * len / 2;
      c.globalAlpha = car.a;
      // body: a low deco coupe in silhouette with the sky on its roof line
      c.fillStyle = '#1a0f22';
      c.beginPath();
      c.moveTo(back, y); c.lineTo(back, y - ht * 0.5);
      c.quadraticCurveTo(back + dir * len * 0.08, y - ht * 0.62, x - dir * len * 0.2, y - ht * 0.62);
      c.quadraticCurveTo(x - dir * len * 0.1, y - ht * 1.12, x + dir * len * 0.08, y - ht * 1.1);
      c.quadraticCurveTo(x + dir * len * 0.2, y - ht * 1.05, x + dir * len * 0.26, y - ht * 0.64);
      c.quadraticCurveTo(front - dir * len * 0.04, y - ht * 0.6, front, y - ht * 0.35);
      c.lineTo(front, y); c.closePath(); c.fill();
      c.fillStyle = 'rgba(255,170,200,.28)';
      c.fillRect(Math.min(x - dir * len * 0.15, x + dir * len * 0.08), y - ht * 1.08, len * 0.23, 0.8);
      c.fillStyle = 'rgba(120,70,140,.55)';
      c.fillRect(Math.min(x - dir * len * 0.12, x + dir * len * 0.18), y - ht * 0.98, len * 0.3, ht * 0.28);
      c.fillStyle = '#0c0610';
      for (const wx of [back + dir * len * 0.22, front - dir * len * 0.22]) { c.beginPath(); c.arc(wx, y, ht * 0.26, 0, TAU); c.fill(); }
      // lights
      c.globalCompositeOperation = 'lighter';
      const hy = y - ht * 0.32;
      const hb = c.createLinearGradient(front, 0, front + dir * len * 1.6, 0);
      hb.addColorStop(0, `rgba(255,236,200,${(0.38 * car.a).toFixed(3)})`); hb.addColorStop(1, 'rgba(255,236,200,0)');
      c.fillStyle = hb;
      c.beginPath(); c.moveTo(front, hy - 1); c.lineTo(front + dir * len * 1.6, hy - ht * 0.5); c.lineTo(front + dir * len * 1.6, y + ht * 0.6); c.lineTo(front, hy + 1.2); c.closePath(); c.fill();
      const tail = 0.5 + 0.5 * car.brake;
      const glowDot = (gx, gyy, r, col, a) => {
        const gr = c.createRadialGradient(gx, gyy, 0, gx, gyy, r);
        gr.addColorStop(0, rgb(col, a)); gr.addColorStop(0.3, rgb(col, a * 0.45)); gr.addColorStop(1, rgb(col, 0));
        c.fillStyle = gr; c.fillRect(gx - r, gyy - r, r * 2, r * 2);
      };
      glowDot(front, hy, 5.5 * s, [255, 240, 214], 0.95 * car.a);
      glowDot(back, hy, (3.5 + 2.5 * car.brake) * s, [255, 50, 80], tail * car.a);
      // the lights smeared down the wet street
      const st = (sx, col, a) => {
        const g2 = c.createLinearGradient(0, y, 0, y + ph * 0.5);
        g2.addColorStop(0, rgb(col, a)); g2.addColorStop(1, rgb(col, 0));
        c.fillStyle = g2; c.fillRect(sx - 1.2 * s, y + 1, 2.4 * s, ph * 0.5);
      };
      st(front, [255, 236, 210], 0.3 * car.a); st(back, [255, 60, 90], 0.25 * tail * car.a);
      c.globalCompositeOperation = 'source-over';
    });
    c.restore();
  }

  /* ---- events: rain rings, the grand opening, the breaker sparks ---- */
  function drawRings(c) {
    if (!S.rings.length) return;
    const gy = L.groundY;
    c.save();
    c.beginPath(); c.rect(0, gy + 1, W, H - gy); c.clip();
    c.globalCompositeOperation = 'lighter';
    for (const rg of S.rings) {
      for (const lag of [0, 0.16]) {
        const t = (clock - rg.t0 - lag) / 1.1;
        if (t <= 0 || t >= 1) continue;
        const r = (3 + 26 * easeOut(t)) * rg.size * Math.max(0.6, L.s);
        c.strokeStyle = `rgba(255,214,240,${(0.55 * Math.pow(1 - t, 1.6) * (lag ? 0.6 : 1)).toFixed(3)})`;
        c.lineWidth = 1;
        c.beginPath(); c.ellipse(rg.x, rg.y, r, r * 0.24, 0, 0, TAU); c.stroke();
      }
    }
    c.restore();
  }

  function drawOpening(c) {
    const t = running ? clock - S.openT0 : 99;
    if (t < 0 || t > OPEN_DUR + 0.8) return;
    c.save();
    unitTransform(c);
    c.lineCap = 'round'; c.lineJoin = 'round';
    c.globalCompositeOperation = 'lighter';
    const total = OUT_LEN[OUT_LEN.length - 1];
    const head = easeOut(Math.min(1, t / (OPEN_DUR * 0.78))) * total;
    const fadeAll = t < OPEN_DUR * 0.78 ? 1 : Math.max(0, 1 - (t - OPEN_DUR * 0.78) / 0.55);
    // the lit tube behind the chasing head
    const pathTo = (d0, d1) => {
      c.beginPath();
      let started = false;
      for (let i = 1; i < OUTLINE.length; i += 1) {
        const a = OUT_LEN[i - 1], b = OUT_LEN[i];
        if (b < d0 || a > d1) continue;
        const [x0, y0] = OUTLINE[i - 1], [x1, y1] = OUTLINE[i];
        const u0 = clamp((d0 - a) / (b - a), 0, 1), u1 = clamp((d1 - a) / (b - a), 0, 1);
        if (!started) { c.moveTo(mix(x0, x1, u0), mix(y0, y1, u0) - 0.6); started = true; }
        c.lineTo(mix(x0, x1, u1), mix(y0, y1, u1) - 0.6);
      }
    };
    if (fadeAll > 0.01) {
      pathTo(0, head);
      c.strokeStyle = `rgba(255,79,154,${(0.22 * fadeAll).toFixed(3)})`; c.lineWidth = 6; c.stroke();
      c.strokeStyle = `rgba(255,120,190,${(0.6 * fadeAll).toFixed(3)})`; c.lineWidth = 1.8; c.stroke();
      c.strokeStyle = `rgba(255,236,246,${(0.7 * fadeAll).toFixed(3)})`; c.lineWidth = 0.7; c.stroke();
      if (t < OPEN_DUR * 0.8) {                                // the bright head with an aqua comet tail
        pathTo(Math.max(0, head - 60), head);
        c.strokeStyle = 'rgba(94,242,228,.35)'; c.lineWidth = 9; c.stroke();
        c.strokeStyle = 'rgba(200,255,250,.9)'; c.lineWidth = 2.2; c.stroke();
      }
    }
    // flares rising from the roofs, each blooming once at the top
    for (const f of S.flares) {
      const u = (t - f.d) / 0.7;
      if (u <= 0) continue;
      const rise = easeOut(Math.min(1, u));
      const x = f.x + f.drift * rise, y = Math.max((6 - L.by) / L.s, f.y - f.h * rise);
      if (u < 1) {
        const tg = c.createLinearGradient(x, y, f.x, f.y);
        tg.addColorStop(0, rgb(f.col, 0.75)); tg.addColorStop(1, rgb(f.col, 0));
        c.strokeStyle = tg; c.lineWidth = 1.3;
        c.beginPath(); c.moveTo(f.x + f.drift * Math.max(0, rise - 0.45), f.y - f.h * Math.max(0, rise - 0.45)); c.lineTo(x, y); c.stroke();
        const hg = c.createRadialGradient(x, y, 0, x, y, 6);
        hg.addColorStop(0, 'rgba(255,250,240,.95)'); hg.addColorStop(0.35, rgb(f.col, 0.6)); hg.addColorStop(1, rgb(f.col, 0));
        c.fillStyle = hg; c.fillRect(x - 6, y - 6, 12, 12);
      } else {
        const b = (u - 1) / 0.75;
        if (b >= 1) continue;
        const rr = 4 + 16 * easeOut(b), a = Math.pow(1 - b, 1.5);
        const bg = c.createRadialGradient(x, y, 0, x, y, rr);
        bg.addColorStop(0, rgb(lighten(f.col, 0.6), 0.7 * a)); bg.addColorStop(0.5, rgb(f.col, 0.28 * a)); bg.addColorStop(1, rgb(f.col, 0));
        c.fillStyle = bg; c.fillRect(x - rr, y - rr, rr * 2, rr * 2);
        c.fillStyle = rgb(lighten(f.col, 0.5), 0.9 * a);
        for (let k = 0; k < 8; k += 1) {
          const an = (k / 8) * TAU + f.d * 10, d = rr * 0.8;
          c.beginPath(); c.arc(x + Math.cos(an) * d, y + Math.sin(an) * d + b * 4, 0.8, 0, TAU); c.fill();
        }
      }
    }
    c.restore();
  }

  function drawSparks(c) {
    if (!S.sparks.length || !running) return;
    c.save();
    unitTransform(c);
    c.globalCompositeOperation = 'lighter';
    c.lineCap = 'round';
    for (const p of S.sparks) {
      const t = clock - S.trip - p.d;
      if (t <= 0 || t >= p.life) continue;
      const x = p.x + p.vx * t, y = p.y + p.vy * t + 160 * t * t;
      const vx = p.vx, vy = p.vy + 320 * t, sp = Math.hypot(vx, vy) || 1;
      const a = Math.pow(1 - t / p.life, 1.2);
      c.strokeStyle = `rgba(255,${Math.round(200 - 110 * (t / p.life))},120,${(0.9 * a).toFixed(3)})`;
      c.lineWidth = 0.9;
      c.beginPath(); c.moveTo(x, y); c.lineTo(x - (vx / sp) * 4, y - (vy / sp) * 4); c.stroke();
    }
    c.restore();
  }

  function trunkPoints(p, tip, steps) {
    const pts = [];
    const P0 = [p.x, p.y], P1 = [p.x + p.lean * p.h * 0.04, p.y - p.h * 0.42], P2 = [p.x + (tip[0] - p.x) * 0.62, p.y - p.h * 0.8], P3 = tip;
    for (let i = 0; i <= steps; i += 1) {
      const t = i / steps, u = 1 - t;
      const x = u * u * u * P0[0] + 3 * u * u * t * P1[0] + 3 * u * t * t * P2[0] + t * t * t * P3[0];
      const y = u * u * u * P0[1] + 3 * u * u * t * P1[1] + 3 * u * t * t * P2[1] + t * t * t * P3[1];
      const dx = 3 * u * u * (P1[0] - P0[0]) + 6 * u * t * (P2[0] - P1[0]) + 3 * t * t * (P3[0] - P2[0]);
      const dy = 3 * u * u * (P1[1] - P0[1]) + 6 * u * t * (P2[1] - P1[1]) + 3 * t * t * (P3[1] - P2[1]);
      const len = Math.hypot(dx, dy) || 1;
      pts.push({ x, y, nx: -dy / len, ny: dx / len, t });
    }
    return pts;
  }

  const FRONDS = [[-170, 1.0, 0.95], [-148, 1.1, 0.8], [-124, 0.96, 0.58], [-98, 0.66, 0.3], [-72, 0.92, 0.52], [-44, 1.08, 0.78], [-18, 1.02, 0.98], [12, 0.8, 0.9], [168, 0.8, 0.9]];

  function drawPalm(c, p) {
    const sway = S.amp;
    const ph = S.palmPhase + p.seed * 2.3;
    const tip = [p.x + p.lean * p.h + sway * p.h * 0.05 * Math.sin(ph), p.y - p.h];
    const pts = trunkPoints(p, tip, 18);
    const wb = Math.max(3.2, p.h * 0.036), wt = Math.max(1.8, p.h * 0.015);
    c.fillStyle = '#140c1a';
    c.beginPath();
    pts.forEach((q) => { const w = mix(wb, wt, q.t) + wb * 0.7 * Math.pow(1 - q.t, 7); c.lineTo(q.x + q.nx * w / 2, q.y + q.ny * w / 2); });
    for (let i = pts.length - 1; i >= 0; i -= 1) { const q = pts[i]; const w = mix(wb, wt, q.t) + wb * 0.7 * Math.pow(1 - q.t, 7); c.lineTo(q.x - q.nx * w / 2, q.y - q.ny * w / 2); }
    c.closePath(); c.fill();
    c.strokeStyle = 'rgba(80,44,92,.55)'; c.lineWidth = 0.8; c.beginPath();
    for (let i = 1; i < pts.length - 1; i += 1) { const q = pts[i]; const w = mix(wb, wt, q.t); c.moveTo(q.x - q.nx * w * 0.5, q.y - q.ny * w * 0.5); c.lineTo(q.x + q.nx * w * 0.5, q.y + q.ny * w * 0.5 - 1.2); }
    c.stroke();
    // fronds
    const L0 = p.h * 0.4;
    const lw = clamp(p.h / 120, 0.8, 1.4);
    const rachis = new Path2D(), leaves = new Path2D();
    FRONDS.forEach(([deg, lf, g], k) => {
      const jitter = 0.92 + hash(p.seed * 17 + k) * 0.16;
      const a = ((deg + (hash(p.seed * 5 + k * 3) - 0.5) * 10) * Math.PI) / 180 + sway * 0.07 * Math.sin(ph + k * 0.9);
      const len = L0 * lf * jitter, dx = Math.cos(a), dy = Math.sin(a);
      const at = (u) => [tip[0] + dx * len * u, tip[1] + dy * len * u + g * len * u * u];
      rachis.moveTo(tip[0], tip[1]);
      for (let i = 1; i <= 12; i += 1) { const q = at(i / 12); rachis.lineTo(q[0], q[1]); }
      const count = 26;
      for (let i = 0; i < count; i += 1) {
        const u = 0.1 + (i / (count - 1)) * 0.89;
        const q = at(u);
        const tx = dx * len, ty = dy * len + 2 * g * len * u, tl = Math.hypot(tx, ty) || 1;
        const bell = Math.pow(Math.sin(Math.PI * clamp((u + 0.04) / 1.04, 0, 1)), 0.75);
        const ll = len * 0.25 * bell * (0.88 + 0.24 * hash(i * 1.9 + k + p.seed)) + 1.2;
        for (const sgn of [-1, 1]) {
          const ang = sgn * 0.82, cs = Math.cos(ang), sn = Math.sin(ang);
          const vx = (tx * cs - ty * sn) / tl, vy = (tx * sn + ty * cs) / tl + 0.62;
          const vl = Math.hypot(vx, vy);
          const ex = q[0] + (vx / vl) * ll, ey = q[1] + (vy / vl) * ll;
          leaves.moveTo(q[0], q[1]);
          leaves.quadraticCurveTo(q[0] + (vx / vl) * ll * 0.55, q[1] + (vy / vl) * ll * 0.45, ex, ey + ll * 0.12);
        }
      }
    });
    c.lineCap = 'round'; c.lineJoin = 'round';
    c.save();
    c.translate(0, -1.1);
    c.strokeStyle = 'rgba(255,150,130,.18)'; c.lineWidth = lw + 1.2; c.stroke(leaves); c.stroke(rachis);
    c.restore();
    c.strokeStyle = '#140c1a'; c.lineWidth = lw * 0.85; c.stroke(leaves);
    c.lineWidth = lw * 1.9; c.stroke(rachis);
    c.fillStyle = '#0f0814';
    for (const [ox, oy] of [[-2.4, 3], [2.2, 3.4], [0, 5.4]]) { c.beginPath(); c.arc(tip[0] + ox * p.h / 150, tip[1] + oy * p.h / 150, Math.max(1.6, p.h * 0.014), 0, TAU); c.fill(); }
  }

  function signGain() {
    const sp = selPhase();
    let ign = 1;
    if (sp !== null && S.sign) { const n = S.sign.cols.length; let sum = 0; for (let i = 0; i < n; i += 1) sum += letterIgnition(sp, i, n); ign = sum / Math.max(1, n); }
    return ign * tripFactor();
  }

  function draw(dt) {
    if (!W || !L) return;
    if (dt) advance(dt);
    const c = ctx;
    c.setTransform(R, 0, 0, R, 0, 0);
    c.globalAlpha = 1; c.globalCompositeOperation = 'source-over'; c.filter = 'none';
    c.clearRect(0, 0, W, H);
    c.drawImage(layers.back, 0, 0, W, H);
    drawNight(c);
    drawStars(c);
    drawBeams(c);
    c.drawImage(layers.facade, 0, 0, W, H);
    if (S.night > 0.005) {                                      // later in the evening the stucco sinks into the dark
      c.save(); unitTransform(c); c.clip(L.sil);
      c.fillStyle = `rgba(30,10,52,${(0.3 * S.night).toFixed(3)})`; c.fillRect(0, 0, BW, BH);
      c.restore();
      c.setTransform(R, 0, 0, R, 0, 0);
    }
    drawGlass(c);
    const hum = humFactor();
    const lit = S.lanes.length ? (S.lanes.reduce((n, ln) => n + ln.s, 0) / S.lanes.length) * S.I * signGain() * (1 + 0.35 * S.night) : 0;
    const bladeInfo = S.blade ? { level: BLADE_LEVEL[S.bk] ?? 1, flick: bladeRoll() !== null ? 0.5 : 1 } : null;
    drawWashes(c, lit, hum, bladeInfo);
    c.setTransform(R, 0, 0, R, 0, 0);
    drawOpening(c);
    c.setTransform(R, 0, 0, R, 0, 0);
    drawSign(c, hum);
    drawBlade(c, hum);
    drawSparks(c);
    c.setTransform(R, 0, 0, R, 0, 0);
    c.drawImage(layers.road, 0, 0, W, H);
    drawReflection(c, hum, lit);
    drawRings(c);
    drawCars(c, 1);
    const gy = L.groundY, ph = H - gy;
    const baseY = gy + ph * 0.36;
    drawPalm(c, { x: L.bx - 38 * L.s, y: baseY, h: Math.min(BH * L.s * 0.8, gy - 6), lean: -0.2, seed: 1 });
    // the right palm's crown must stay inside the stage: its fronds reach about half its height past the tip
    const rh = Math.min(BH * L.s * 0.66, gy - 20);
    drawPalm(c, { x: Math.min(L.bx + (BW + 28) * L.s, W - 10 - rh * 0.68), y: baseY, h: rh, lean: 0.16, seed: 2 });
    drawCars(c, 0);
    c.drawImage(layers.front, 0, 0, W, H);
  }

  function tick(time) {
    const dt = last ? Math.min(0.05, (time - last) / 1000) : 0;
    last = time;
    draw(dt);
    raf = running ? requestAnimationFrame(tick) : 0;
  }

  new ResizeObserver(resize).observe(canvas);

  return {
    update,
    setRunning(on) {
      if (on === running) return;
      running = on;
      last = 0;
      if (on) {
        raf = requestAnimationFrame(tick);
        update(model);
      } else {
        cancelAnimationFrame(raf); raf = 0;
        S.amp = 0; S.ampT = 0; S.humK = 0; S.humKT = 0;
        update(model);
      }
    },
  };
}
