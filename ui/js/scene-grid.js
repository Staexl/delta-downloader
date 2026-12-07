// Grid stage scene: the selected file's extension, built cell by cell from the file's own bytes.
//
// Every glyph cell is a slice of the file (cell k of K covers bytes [k/K, (k+1)/K)). The download's
// connections are lanes: lane i of N owns bytes [i/N, (i+1)/N) and fills it in order, so the letters
// assemble along N parallel fronts and the picture is exactly what is on disk. A cell that is only
// partly on disk opens into a 4 x 4 grid of its own slices. One thin orange diagonal rides the leading
// cell of each front while data really arrives; its weight follows the rate on a log scale. A finished
// file earns the orange plane.
//
// Motion and what drives it (nothing runs on a clock of its own):
// - selection change: the new letters re-assemble behind a cascading cell-by-cell wipe (user event);
// - fronts: an orange pulse runs along each lane's filled run, speed from the job's rate (log scale),
//   with a short trail of shrinking orange cells behind the front (only while bytes arrive);
// - survey pulses travel outward along the hairlines through each active front, tempo from totalRate;
// - the speed strip is a ticker: each new history sample slides the strip one cell to the left;
// - other jobs stand as small cell-columns on the right edge, filling with their own progress, and a
//   registration mark counts the active jobs;
// - completion: the plane slides in, then one ripple of cell highlights radiates out (once per event);
// - failure: unfilled cells drop out black-to-white once (once per event);
// - while the selected job is still but another job transfers, a slow 8 s light sweep crosses the
//   hairlines. When nothing is active, nothing moves.

const INK = '#0b0b0c';
const BLUE = '#1f4bff';
const ORANGE = '#ff4a1c';
const RED = '#c41a1a';
const AMBER = '#b0894a';
const GREEN = '#0b7a3e';
const WAITC = '#d06a1e';
const PARTIAL = '#9aa9ff';
const MUTED = '#3c3f46';
const MIB = 1024 * 1024;
const STEP = 12;           // the scene's construction grid
const RAIL_W = 34;         // right-edge zone: job columns and the active counter
const RAIL_CELLS = 8;      // cells per job column

/* ------------------------------------------------------------------ the alphabet: 5 x 7 cells
   One stroke, one cell wide. Stems on columns 1 and 5, bars on rows 1, 4 and 7, corners always
   solid; the bowls of B D P R shoulder with a cut corner, and only M N K V W X Y Z (and the
   slashed zero) step diagonally, one cell per row. */
export const GLYPHS = {
  A: ['#####', '#...#', '#...#', '#####', '#...#', '#...#', '#...#'],
  B: ['####.', '#...#', '#...#', '####.', '#...#', '#...#', '####.'],
  C: ['#####', '#....', '#....', '#....', '#....', '#....', '#####'],
  D: ['####.', '#...#', '#...#', '#...#', '#...#', '#...#', '####.'],
  E: ['#####', '#....', '#....', '####.', '#....', '#....', '#####'],
  F: ['#####', '#....', '#....', '####.', '#....', '#....', '#....'],
  G: ['#####', '#....', '#....', '#.###', '#...#', '#...#', '#####'],
  H: ['#...#', '#...#', '#...#', '#####', '#...#', '#...#', '#...#'],
  I: ['#####', '..#..', '..#..', '..#..', '..#..', '..#..', '#####'],
  J: ['....#', '....#', '....#', '....#', '....#', '#...#', '#####'],
  K: ['#...#', '#..#.', '#.#..', '##...', '#.#..', '#..#.', '#...#'],
  L: ['#....', '#....', '#....', '#....', '#....', '#....', '#####'],
  M: ['#...#', '##.##', '#.#.#', '#.#.#', '#...#', '#...#', '#...#'],
  N: ['#...#', '##..#', '##..#', '#.#.#', '#..##', '#..##', '#...#'],
  O: ['#####', '#...#', '#...#', '#...#', '#...#', '#...#', '#####'],
  P: ['####.', '#...#', '#...#', '####.', '#....', '#....', '#....'],
  Q: ['#####', '#...#', '#...#', '#...#', '#.#.#', '#..##', '#####'],
  R: ['####.', '#...#', '#...#', '####.', '#.#..', '#..#.', '#...#'],
  S: ['#####', '#....', '#....', '#####', '....#', '....#', '#####'],
  T: ['#####', '..#..', '..#..', '..#..', '..#..', '..#..', '..#..'],
  U: ['#...#', '#...#', '#...#', '#...#', '#...#', '#...#', '#####'],
  V: ['#...#', '#...#', '#...#', '#...#', '.#.#.', '.#.#.', '..#..'],
  W: ['#...#', '#...#', '#...#', '#.#.#', '#.#.#', '##.##', '#...#'],
  X: ['#...#', '.#.#.', '.#.#.', '..#..', '.#.#.', '.#.#.', '#...#'],
  Y: ['#...#', '#...#', '.#.#.', '..#..', '..#..', '..#..', '..#..'],
  Z: ['#####', '....#', '...#.', '..#..', '.#...', '#....', '#####'],
  0: ['#####', '#...#', '#..##', '#.#.#', '##..#', '#...#', '#####'],
  1: ['..#..', '.##..', '#.#..', '..#..', '..#..', '..#..', '#####'],
  2: ['#####', '....#', '....#', '#####', '#....', '#....', '#####'],
  3: ['#####', '....#', '....#', '.####', '....#', '....#', '#####'],
  4: ['#...#', '#...#', '#...#', '#####', '....#', '....#', '....#'],
  5: ['#####', '#....', '#....', '####.', '....#', '....#', '####.'],
  6: ['#####', '#....', '#....', '#####', '#...#', '#...#', '#####'],
  7: ['#####', '....#', '....#', '...#.', '..#..', '..#..', '..#..'],
  8: ['#####', '#...#', '#...#', '#####', '#...#', '#...#', '#####'],
  9: ['#####', '#...#', '#...#', '#####', '....#', '....#', '#####'],
};

/** Cells of a word in reading order: glyph by glyph, column by column, top to bottom. */
function cellsOf(word) {
  const cells = [];
  const ranges = [];
  let glyph = 0;
  for (const ch of word) {
    const shape = GLYPHS[ch];
    if (!shape) continue;
    const first = cells.length;
    for (let col = 0; col < 5; col += 1) for (let row = 0; row < 7; row += 1) if (shape[row][col] === '#') cells.push({ glyph, col, row });
    ranges.push([first, cells.length]);
    glyph += 1;
  }
  return { cells, ranges, count: glyph };
}

const clamp01 = (v) => (v < 0 ? 0 : v > 1 ? 1 : v);
const easeOut = (t) => 1 - (1 - t) ** 3;
const easeOutQuart = (t) => 1 - (1 - t) ** 4;
const easeInOut = (t) => (t < 0.5 ? 4 * t * t * t : 1 - (-2 * t + 2) ** 3 / 2);
const rateLevel = (rate) => clamp01(Math.log2(1 + (rate || 0) / 65536) / 8);
const isDone = (status) => status === 'completed' || status === 'seeding';
const ACTIVE = new Set(['downloading', 'connecting', 'waiting', 'seeding']);   // the app's own "active" (status bar, Active tab)
const isActive = (job) => ACTIVE.has(job.status);

function speedText(rate) {
  if (rate >= 1024 * MIB) return `${(rate / (1024 * MIB)).toFixed(1)} GB/S`;
  if (rate >= MIB) return `${(rate / MIB).toFixed(1)} MB/S`;
  if (rate >= 1024) return `${Math.round(rate / 1024)} KB/S`;
  return `${Math.round(rate)} B/S`;
}

// colours of a job column on the rail, by status: [fill, outline]
const RAIL_TONE = {
  downloading: [INK, 'rgba(11, 11, 12, .30)'],
  completed: [GREEN, 'rgba(11, 122, 62, .55)'],
  seeding: [GREEN, 'rgba(11, 122, 62, .55)'],
  paused: [AMBER, 'rgba(176, 137, 74, .60)'],
  waiting: [WAITC, 'rgba(208, 106, 30, .60)'],
  queued: [BLUE, 'rgba(31, 75, 255, .45)'],
  error: [RED, 'rgba(196, 26, 26, .65)'],
};

// trail behind each front: orange inner squares that shrink with distance
const TRAIL = [0.4, 0.2];

const EMPTY = { selected: null, jobs: [], totalRate: 0, history: [], historyCount: 0, queueProgress: 0 };

export function createGridScene(canvas) {
  const ctx = canvas.getContext('2d');
  let w = 0, h = 0, ratio = 1;
  let running = false, frame = 0, last = 0;
  let model = EMPTY;
  let clock = 0;      // seconds of running time
  let phase = 0;      // the diagonal's glint
  const view = {
    id: null, status: null, lanes: [], planeT: 0, word: '', geo: null, born: null, wasFull: null, layout: null, layoutKey: '',
    lastLine: BLUE, prev: null, wipeAt: -1, rippleAt: -1, dropAt: -1, lanePhase: [],
    histCount: -1, histAt: -10, survey: 0, sweep: 0, levelTotal: 0,
    jobVals: new Map(), jobFilled: new Map(), jobBorn: new Map(), railSeen: false, active: -1, countAt: -10,
  };
  const layers = { key: '', grid: null, dark: null };

  function resize() {
    const box = canvas.getBoundingClientRect();
    ratio = Math.min(window.devicePixelRatio || 1, 2);
    w = Math.round(box.width);
    h = Math.round(box.height);
    if (w < 1 || h < 1) { w = 0; h = 0; return; }
    canvas.width = Math.round(w * ratio);
    canvas.height = Math.round(h * ratio);
    view.layoutKey = '';
    draw(0);
  }

  /* -------------------------------------------------------------- static layers */

  function paintGrid(target, step, weak, strong) {
    const g = target.getContext('2d');
    g.setTransform(ratio, 0, 0, ratio, 0, 0);
    for (let i = 0, x = 0; x <= w; i += 1, x += step) { g.fillStyle = i % 4 === 0 ? strong : weak; g.fillRect(x, 0, 1, h); }
    for (let i = 0, y = 0; y <= h; i += 1, y += step) { g.fillStyle = i % 4 === 0 ? strong : weak; g.fillRect(0, y, w, 1); }
  }

  function ensureLayers(step) {
    const key = `${w}x${h}@${ratio}/${step}`;
    if (layers.key === key) return;
    layers.key = key;
    for (const name of ['grid', 'dark']) {
      const layer = document.createElement('canvas');
      layer.width = Math.round(w * ratio);
      layer.height = Math.round(h * ratio);
      layers[name] = layer;
    }
    const g = layers.grid.getContext('2d');
    g.setTransform(ratio, 0, 0, ratio, 0, 0);
    g.fillStyle = '#ffffff';
    g.fillRect(0, 0, w, h);
    paintGrid(layers.grid, step, 'rgba(31, 75, 255, .10)', 'rgba(31, 75, 255, .18)');
    paintGrid(layers.dark, step, 'rgba(11, 11, 12, .10)', 'rgba(11, 11, 12, .17)');
  }

  /* -------------------------------------------------------------- layout, all on the 12 px grid */

  function layoutFor(count) {
    const key = `${w}x${h}/${count}`;
    if (view.layout && view.layoutKey === key) return view.layout;
    const cardWidth = Math.min(0.48 * w, 660);
    const pitches = 6 * count - 1;
    const reserve = RAIL_W + 18;   // the right-edge rail and its gap
    let p = 12;
    for (const candidate of [30, 26, 22, 18, 14, 12]) {
      p = candidate;
      const gy = candidate / 2;
      const x0 = Math.ceil((12 + cardWidth + 12) / gy) * gy;
      const rows = candidate >= 26 ? 6 : candidate >= 18 ? 5 : 4;
      const tall = 7 * candidate + 2 * Math.round(candidate * 0.4) + gy + 5 * rows <= h - 4;
      if (tall && pitches * candidate + 2 * gy <= w - reserve - x0) break;
    }
    const gy = p / 2;
    const x0 = Math.ceil((12 + cardWidth + 12) / gy) * gy;
    const avail = w - reserve - x0;
    const wordW = pitches * p;
    const left = x0 + Math.max(0, Math.floor((avail - wordW) / (2 * gy))) * gy;
    const mh = Math.max(gy, Math.min(p, left - x0));
    const mv = Math.round(p * 0.4);
    const planeH = 2 * mv + 7 * p;
    const sp = p >= 26 ? 6 : p >= 18 ? 5 : 4;
    const stripH = 5 * sp;
    const total = planeH + gy + stripH;
    const planeTop = Math.max(0, Math.floor((h - total) / (2 * gy)) * gy);
    view.layoutKey = key;
    view.layout = {
      p, gy, c: p - 2, left, wordW, mh, mv, planeTop, planeH, lettersTop: planeTop + mv,
      stripTop: planeTop + planeH + gy, sp, cp: p >= 26 ? 8 : p >= 18 ? 6 : 4, stripH,
      planeLeft: left - mh, planeRight: left + wordW + mh, sceneLeft: x0 - 12,
    };
    return view.layout;
  }

  const cellX = (L, cell) => L.left + cell.glyph * 6 * L.p + cell.col * L.p + 1;
  const cellY = (L, cell) => L.lettersTop + cell.row * L.p + 1;

  /* -------------------------------------------------------------- drawing helpers */

  function coverage(lanes, a, b) {
    const n = lanes.length;
    let covered = 0;
    for (let i = 0; i < n; i += 1) {
      const start = i / n;
      const end = start + clamp01(lanes[i]) / n;
      const overlap = Math.min(b, end) - Math.max(a, start);
      if (overlap > 0) covered += overlap;
    }
    return clamp01(covered / (b - a));
  }

  /** The plane, in grid-column chunks; keep(x) decides which chunks show (the wipe uses it). */
  function drawPlane(x, top, width, height, keep, chunk) {
    ctx.save();
    ctx.beginPath();
    if (keep) {
      for (let cx = x; cx < x + width; cx += chunk) if (keep(cx + chunk / 2)) ctx.rect(cx, top, Math.min(chunk, x + width - cx), height);
    } else ctx.rect(x, top, width, height);
    ctx.clip();
    ctx.fillStyle = ORANGE;
    ctx.fillRect(x, top, width, height);
    ctx.drawImage(layers.dark, 0, 0, w, h);
    ctx.restore();
  }

  /** Draws fn() scaled about a cell's centre (s in 0..1). */
  function scaled(x, y, c, s, fn) {
    if (s >= 0.999) { fn(); return; }
    if (s <= 0.001) return;
    ctx.save();
    ctx.translate(x + c / 2, y + c / 2);
    ctx.scale(s, s);
    ctx.translate(-(x + c / 2), -(y + c / 2));
    fn();
    ctx.restore();
  }

  function resetView(selected) {
    view.id = selected.id;
    view.status = selected.status;
    view.lanes = selected.lanes.slice();
    view.lanePhase = [];
    view.wasFull = null;
    view.born = null;
    view.rippleAt = -1;
    view.dropAt = -1;
    view.planeT = isDone(selected.status) ? 1 : 0;
  }

  /* -------------------------------------------------------------- ambient layers, all from totals */

  // a slow light sweep over the hairlines: only while the selected job is still and another job transfers
  function drawSweep(L, u) {
    const xa = L.sceneLeft;
    const band = 96;
    const bx = xa - band / 2 + easeInOut(u) * (w - xa + band);
    const from = Math.max(xa, Math.ceil((bx - band / 2) / STEP) * STEP);
    for (let x = from; x <= Math.min(w, bx + band / 2); x += STEP) {
      const a = 0.2 * (1 - Math.abs(x - bx) / (band / 2));
      if (a <= 0) continue;
      ctx.fillStyle = `rgba(31, 75, 255, ${a.toFixed(3)})`;
      ctx.fillRect(x, 0, 1, h);
      for (let y = 0; y <= h; y += STEP) ctx.fillRect(x - STEP / 2, y, STEP, 1);
    }
  }

  // survey pulses: short bright runs along the hairlines through each front, travelling outward
  function drawSurvey(origins, level) {
    const period = 1.7 - 0.9 * level;            // seconds between pulses
    const speed = 110 + 170 * level;             // px per second
    const reach = 228;
    const frac = view.survey % 1;
    const inFlight = Math.ceil(reach / (speed * period)) + 1;
    for (const [ox, oy] of origins) {
      for (let m = 0; m < inFlight; m += 1) {
        const d = (frac + m) * period * speed;
        if (d >= reach || d < 4) continue;
        const a = 0.62 * (1 - d / reach) ** 1.4;
        for (let j = 0; j < 3; j += 1) {
          const alpha = a * [1, 0.55, 0.25][j];
          ctx.fillStyle = `rgba(31, 75, 255, ${alpha.toFixed(3)})`;
          const r0 = d - 10 * (j + 1);
          if (r0 < 0) continue;
          ctx.fillRect(ox + r0, oy, 10, 1);
          ctx.fillRect(ox - r0 - 10, oy, 10, 1);
          ctx.fillRect(ox, oy + r0, 1, 10);
          ctx.fillRect(ox, oy - r0 - 10, 1, 10);
        }
      }
    }
  }

  // completion ripple: grid cells light up in a square ring growing out from the letters
  function drawRipple(L, t) {
    const top = L.planeTop, bottom = L.planeTop + L.planeH;
    // the ring travels to the farthest visible grid cell, so the whole ripple stays on screen for its 0.9 s
    const far = Math.ceil(Math.max(w - L.planeRight, L.planeLeft - L.sceneLeft, top, h - bottom) / STEP) + 3;
    const r = 1 + (1 - (1 - t) ** 2) * far;
    const fade = 1 - t * t;
    for (let gx = Math.floor(L.sceneLeft / STEP); gx * STEP < w; gx += 1) {
      const cx = gx * STEP + STEP / 2;
      const dx = Math.max(L.planeLeft - cx, 0, cx - L.planeRight) / STEP;
      for (let gy = 0; gy * STEP < h; gy += 1) {
        const cy = gy * STEP + STEP / 2;
        const dy = Math.max(top - cy, 0, cy - bottom) / STEP;
        const d = Math.max(dx, dy);
        if (d <= 0) continue;
        const ring = Math.ceil(d);   // grid rings around the letters: 1, 2, 3 ...
        const lag = r - ring;
        if (lag < 0 || lag >= 3) continue;
        const a = (lag < 1 ? 0.5 : lag < 2 ? 0.26 : 0.1) * fade;
        ctx.fillStyle = `rgba(31, 75, 255, ${a.toFixed(3)})`;
        ctx.fillRect(gx * STEP + 1, gy * STEP + 1, STEP - 1, STEP - 1);
      }
    }
  }

  // the rail: the other downloads as small cell-columns, and the active-job counter above them
  function drawRail(live, k) {
    const x0 = w - 12 - RAIL_W;
    const others = model.selected ? model.jobs.filter((job) => job.id !== model.selected.id) : model.jobs;
    const active = model.jobs.filter(isActive).length;
    if (view.active !== active) { if (view.active >= 0 && running) view.countAt = clock; view.active = active; }

    // registration mark + count
    const mx = x0 + 5, my = 17;
    const grow = easeOutQuart(clamp01((clock - view.countAt) / 0.35));
    const arm = 2 + 6 * grow;
    ctx.fillStyle = INK;
    ctx.fillRect(mx - 4, my - 4, 9, 1); ctx.fillRect(mx - 4, my + 4, 9, 1);
    ctx.fillRect(mx - 4, my - 4, 1, 9); ctx.fillRect(mx + 4, my - 4, 1, 9);
    ctx.fillRect(mx - arm, my, 2 * arm + 1, 1);
    ctx.fillRect(mx, my - arm, 1, 2 * arm + 1);
    ctx.font = '700 14px Bahnschrift, "Segoe UI", sans-serif';
    ctx.letterSpacing = '0.5px';
    ctx.textBaseline = 'alphabetic';
    ctx.fillText(String(active).padStart(2, '0'), x0 + 16, my + 6);
    ctx.font = '600 8px Bahnschrift, "Segoe UI", sans-serif';
    ctx.letterSpacing = '1.2px';
    ctx.fillStyle = MUTED;
    ctx.textAlign = 'right';
    ctx.fillText('ACTIVE', w - 12, my + 19);
    ctx.textAlign = 'left';

    // job columns, from the bottom up
    const cell = 4, pitch = 6;
    const colH = RAIL_CELLS * pitch - 2;
    const rowPitch = colH + 8;
    const perRow = Math.floor((RAIL_W + 2) / pitch);
    const top = my + 28;
    const bottom = h - 12;
    const rows = Math.max(0, Math.floor((bottom - top + 8) / rowPitch));
    const capacity = rows * perRow;
    const seen = new Set();
    others.forEach((job, index) => {
      seen.add(job.id);
      const target = job.known ? clamp01(job.progress) : 0;
      let v = view.jobVals.has(job.id) ? view.jobVals.get(job.id) : target;
      v += (target - v) * k;
      if (Math.abs(target - v) < 1e-4) v = target;
      view.jobVals.set(job.id, v);
      const filled = isDone(job.status) ? RAIL_CELLS : Math.floor(v * RAIL_CELLS + 1e-6);
      const before = view.jobFilled.get(job.id);
      if (before != null && filled > before && live && view.railSeen) view.jobBorn.set(job.id, clock);
      view.jobFilled.set(job.id, filled);
      if (index >= capacity) return;
      const row = Math.floor(index / perRow), col = index % perRow;
      const x = x0 + col * pitch;
      const yBase = bottom - row * rowPitch;   // bottom edge of this column
      const [fill, line] = RAIL_TONE[job.status] || RAIL_TONE.queued;
      const pop = view.jobBorn.has(job.id) ? easeOut(clamp01((clock - view.jobBorn.get(job.id)) / 0.14)) : 1;
      for (let c = 0; c < RAIL_CELLS; c += 1) {
        const y = yBase - (c + 1) * pitch + 2;
        if (c < filled) {
          const s = c === filled - 1 ? 0.55 + 0.45 * pop : 1;
          ctx.fillStyle = fill;
          ctx.fillRect(x + (cell - cell * s) / 2, y + (cell - cell * s) / 2, cell * s, cell * s);
        } else {
          ctx.fillStyle = line;
          ctx.fillRect(x, y, cell, 1); ctx.fillRect(x, y + cell - 1, cell, 1);
          ctx.fillRect(x, y, 1, cell); ctx.fillRect(x + cell - 1, y, 1, cell);
          if (c === filled && job.status === 'downloading' && job.known) {
            const part = v * RAIL_CELLS - filled;
            if (part > 0.02) { ctx.fillStyle = PARTIAL; ctx.fillRect(x, y + cell * (1 - part), cell, cell * part); }
          }
        }
      }
    });
    if (others.length > capacity && capacity > 0) {
      ctx.font = '600 8px Bahnschrift, "Segoe UI", sans-serif';
      ctx.fillStyle = MUTED;
      ctx.fillText(`+${others.length - capacity}`, x0, top - 2);
    }
    for (const id of view.jobVals.keys()) if (!seen.has(id)) { view.jobVals.delete(id); view.jobFilled.delete(id); view.jobBorn.delete(id); }
    view.railSeen = true;
    ctx.letterSpacing = '0px';
  }

  /* -------------------------------------------------------------- the frame */

  function draw(delta) {
    if (!w) return;
    ensureLayers(STEP);
    ctx.setTransform(ratio, 0, 0, ratio, 0, 0);
    ctx.clearRect(0, 0, w, h);
    ctx.drawImage(layers.grid, 0, 0, w, h);
    if (delta) clock += delta;
    const live = delta > 0;
    const k = live ? 1 - Math.exp(-delta / 0.2) : 1;   // the bars' pace: settled in about 0.6 s
    const selected = model.selected;
    const anyActive = model.jobs.some(isActive);
    const levelTarget = rateLevel(model.totalRate);
    view.levelTotal += (levelTarget - view.levelTotal) * k;

    if (!selected) {
      if (view.geo && w) drawRail(live, k);
      return;
    }

    // selection change: keep a picture of the old letters for the wipe, then snap to the new job's values
    if (selected.id !== view.id) {
      if (view.id != null && running && view.geo && view.layout && view.wasFull) {
        view.prev = { geo: view.geo, full: view.wasFull.slice(), L: view.layout, line: view.lastLine, plane: view.planeT >= 1 };
        view.wipeAt = clock;
      } else { view.prev = null; view.wipeAt = -1; }
      resetView(selected);
    }
    const status = selected.status;
    const done = isDone(status);
    // status events on the same job: completion ripple, failure drop-out
    if (view.status !== status) {
      if (running && done && !isDone(view.status)) view.rippleAt = clock + 0.3;
      if (running && status === 'error') view.dropAt = clock;
      view.status = status;
    }

    const known = selected.known;
    const targets = selected.lanes;
    if (view.lanes.length !== targets.length) view.lanes = targets.slice();
    else for (let i = 0; i < targets.length; i += 1) view.lanes[i] += (clamp01(targets[i]) - view.lanes[i]) * k;

    const word = [...selected.word.toUpperCase()].filter((ch) => GLYPHS[ch]).slice(0, 4).join('') || 'FILE';
    if (view.word !== word || !view.geo) { view.word = word; view.geo = cellsOf(word); view.wasFull = null; view.born = null; }
    const { cells, ranges, count } = view.geo;
    const K = cells.length;
    const L = layoutFor(count);
    const { p, c } = L;
    if (!view.wasFull || view.wasFull.length !== K) { view.wasFull = new Uint8Array(K); view.born = new Float64Array(K).fill(-1); view.miniFull = new Uint8Array(K * 16); view.miniBorn = new Float64Array(K * 16).fill(-1); view.silent = true; }

    // the wipe: a front that sweeps the letter area left to right and slightly down
    let wipeT = -1, delayAt = null;
    if (view.prev && view.wipeAt >= 0) {
      wipeT = clock - view.wipeAt;
      if (wipeT > 0.75 || !running) { view.prev = null; view.wipeAt = -1; wipeT = -1; }
      else {
        const PL = view.prev.L;
        const xa = Math.min(PL.planeLeft, L.planeLeft);
        const ya = Math.min(PL.planeTop, L.planeTop);
        const span = Math.max(PL.planeRight, L.planeRight) - xa + 0.5 * Math.max(PL.planeH, L.planeH);
        delayAt = (x, y) => 0.5 * clamp01(((x - xa) + 0.5 * (y - ya)) / span);
      }
    }
    const reveal = (x, y) => (delayAt ? easeOutQuart(clamp01((wipeT - delayAt(x, y)) / 0.2)) : 1);

    // state palette
    const palette = status === 'paused' ? { line: AMBER, tint: 'rgba(176, 137, 74, .30)', frame: [] }
      : status === 'error' ? { line: RED, tint: 'rgba(196, 26, 26, .22)', frame: [] }
        : status === 'waiting' ? { line: BLUE, tint: 'rgba(31, 75, 255, .22)', frame: [3, 3] }
          : { line: BLUE, tint: 'rgba(31, 75, 255, .22)', frame: null };
    view.lastLine = palette.line;
    const queued = status === 'queued';
    const moving = status === 'downloading' && selected.rate > 0 && !done;
    const level = rateLevel(selected.rate);

    // fronts: the cell holding the next byte of each lane
    const lanes = view.lanes;
    const n = lanes.length;
    const fronts = new Set();
    const laneFront = [];
    if (!done && known && n) {
      for (let i = 0; i < n; i += 1) {
        const f = clamp01(lanes[i]);
        if (f >= 0.9999) { laneFront.push(-1); continue; }
        const cellIndex = Math.min(K - 1, Math.floor(((i + f) / n) * K + 1e-9));
        fronts.add(cellIndex);
        laneFront.push(cellIndex);
      }
    } else if (!done && !known) { fronts.add(0); laneFront.push(0); }

    // ambient layers under the letters
    if (running && !moving && anyActive && !delayAt) {
      view.sweep += delta / 8;
      drawSweep(L, view.sweep % 1);
    }
    if (running && moving && model.totalRate > 0 && fronts.size) {
      const period = 1.7 - 0.9 * view.levelTotal;
      view.survey += delta / period;
      const origins = new Map();
      for (const f of fronts) {
        const ox = Math.round((cellX(L, cells[f]) + c / 2) / STEP) * STEP;
        const oy = Math.round((cellY(L, cells[f]) + c / 2) / STEP) * STEP;
        origins.set(`${ox},${oy}`, [ox, oy]);
      }
      drawSurvey(origins.values(), view.levelTotal);
    }

    // the plane: slides in along the grid once, when a shown job completes
    if (!done) view.planeT = 0;
    else if (view.planeT < 1) view.planeT = live ? Math.min(1, view.planeT + delta / 0.3) : 1;
    const planeMid = L.planeTop + L.planeH / 2;
    if (delayAt && view.prev.plane) {
      const PL = view.prev.L;
      drawPlane(PL.planeLeft, PL.planeTop, PL.planeRight - PL.planeLeft, PL.planeH, (x) => wipeT < delayAt(x, planeMid), PL.gy);
    }
    if (view.planeT > 0) {
      const travel = (w - L.planeLeft) * (1 - easeOut(view.planeT));
      const offset = Math.round(travel / L.gy) * L.gy;
      drawPlane(L.planeLeft + offset, L.planeTop, L.planeRight - L.planeLeft, L.planeH, delayAt ? (x) => wipeT >= delayAt(x, planeMid) : null, L.gy);
    }

    // completion ripple
    if (view.rippleAt >= 0) {
      const t = (clock - view.rippleAt) / 0.9;
      if (t >= 1 || !running) view.rippleAt = -1;
      else if (t >= 0) drawRipple(L, t);
    }

    // the old letters, leaving as the wipe front passes them
    if (delayAt) {
      const { geo, full, L: PL, line } = view.prev;
      ctx.lineWidth = 1;
      for (let i = 0; i < geo.cells.length; i += 1) {
        const x = cellX(PL, geo.cells[i]), y = cellY(PL, geo.cells[i]);
        const s = 1 - easeInOut(clamp01((wipeT - delayAt(x, y) + 0.12) / 0.12));
        if (s <= 0.001) continue;
        const pc = PL.c;
        scaled(x, y, pc, s, () => {
          if (full[i]) { ctx.fillStyle = INK; ctx.fillRect(x, y, pc, pc); }
          else { ctx.strokeStyle = line; ctx.strokeRect(x + 0.5, y + 0.5, pc - 1, pc - 1); }
        });
      }
    }

    const quad = c >= 20 ? 4 : 3;
    const mg = c >= 20 ? 2 : 1;
    const mini = Math.floor((c - (quad - 1) * mg) / quad);
    const miniSpan = quad * mini + (quad - 1) * mg;
    const miniOffset = Math.floor((c - miniSpan) / 2);
    const settled = view.silent;
    view.silent = false;
    const dropT = view.dropAt >= 0 ? clock - view.dropAt : -1;
    if (dropT > 0.6 || (dropT >= 0 && !running)) view.dropAt = -1;

    ctx.lineWidth = 1;
    const leaders = [];
    for (let k2 = 0; k2 < K; k2 += 1) {
      const cell = cells[k2];
      const x = cellX(L, cell);
      const y = cellY(L, cell);
      const a = k2 / K;
      const span = 1 / K;
      const cov = done ? 1 : known && n ? coverage(lanes, a, a + span) : 0;
      const full = cov >= 0.9999;
      const front = fronts.has(k2);
      const rv = reveal(x, y);
      const s0 = rv >= 1 ? 1 : 0.55 + 0.45 * rv;
      if (full) {
        if (!view.wasFull[k2] && live && !settled) view.born[k2] = clock;
        const age = view.born[k2] < 0 ? 1 : clamp01((clock - view.born[k2]) / 0.12);
        const s = (0.55 + 0.45 * easeOut(age)) * s0;
        view.wasFull[k2] = 1;
        if (rv <= 0) continue;
        ctx.fillStyle = INK;
        ctx.fillRect(x + (c - c * s) / 2, y + (c - c * s) / 2, c * s, c * s);
        continue;
      }
      view.wasFull[k2] = 0;
      view.born[k2] = -1;
      if (rv <= 0) { if (moving && front) leaders.push([x, y, 0]); continue; }
      scaled(x, y, c, s0, () => {
        if (cov > 0.0001) {
          const slices = quad * quad;
          for (let q = 0; q < slices; q += 1) {
            const sub = coverage(lanes, a + (span * q) / slices, a + (span * (q + 1)) / slices);
            const qx = x + miniOffset + Math.floor(q / quad) * (mini + mg);
            const qy = y + miniOffset + (q % quad) * (mini + mg);
            const mi = k2 * 16 + q;
            if (sub >= 0.9999) {
              if (!view.miniFull[mi] && live && !settled) view.miniBorn[mi] = clock;
              const age = view.miniBorn[mi] < 0 ? 1 : clamp01((clock - view.miniBorn[mi]) / 0.12);
              const s = 0.55 + 0.45 * easeOut(age);
              if (s < 1) { ctx.fillStyle = palette.tint; ctx.fillRect(qx, qy, mini, mini); }
              ctx.fillStyle = INK;
              ctx.fillRect(qx + (mini - mini * s) / 2, qy + (mini - mini * s) / 2, mini * s, mini * s);
              view.miniFull[mi] = 1;
            } else {
              view.miniFull[mi] = 0;
              view.miniBorn[mi] = -1;
              ctx.fillStyle = palette.tint;
              ctx.fillRect(qx, qy, mini, mini);
              if (sub > 0.0001) {
                ctx.fillStyle = PARTIAL;
                ctx.fillRect(qx, qy + mini * (1 - sub), mini, mini * sub);
              }
            }
          }
        } else if (status === 'error' && front) {
          ctx.fillStyle = RED;
          ctx.fillRect(x, y, c, c);
        } else {
          // failure drop-out: each unfilled cell flickers black, then white, once, in byte order
          const local = dropT >= 0 ? dropT - 0.36 * a : -1;
          if (local >= 0 && local < 0.08) { ctx.fillStyle = INK; ctx.fillRect(x, y, c, c); }
          else if (local >= 0.08 && local < 0.16) { ctx.fillStyle = '#ffffff'; ctx.fillRect(x, y, c, c); }
          else {
            ctx.strokeStyle = palette.line;
            ctx.globalAlpha = queued ? 0.55 : 1;
            ctx.setLineDash(queued ? [2, 2] : []);
            ctx.strokeRect(x + 0.5, y + 0.5, c - 1, c - 1);
            ctx.setLineDash([]);
            ctx.globalAlpha = 1;
          }
        }
        if (front && !queued && !moving && status !== 'error') {
          ctx.strokeStyle = palette.line;
          ctx.lineWidth = 2;
          ctx.setLineDash(palette.frame || []);
          ctx.strokeRect(x - 0.5, y - 0.5, c + 1, c + 1);
          ctx.setLineDash([]);
          ctx.lineWidth = 1;
        } else if (front && status === 'error' && cov > 0.0001) {
          ctx.strokeStyle = RED;
          ctx.lineWidth = 2;
          ctx.strokeRect(x - 0.5, y - 0.5, c + 1, c + 1);
          ctx.lineWidth = 1;
        }
      });
      if (moving && front) leaders.push([x, y, rv]);
    }

    // fronts: a trail of shrinking orange cells behind each front, and a pulse running up the filled run
    if (moving && known && n) {
      const inner = (k3, size, rv) => {
        const cell = cells[k3];
        const x = cellX(L, cell), y = cellY(L, cell);
        const s = c * size * rv;
        if (s < 1) return;
        ctx.fillStyle = ORANGE;
        ctx.fillRect(Math.round(x + (c - s) / 2), Math.round(y + (c - s) / 2), Math.round(s), Math.round(s));
      };
      const speed = 3 + 13 * level;   // cells per second
      for (let i = 0; i < n; i += 1) {
        const f = laneFront[i];
        if (f == null || f < 0) continue;
        const start = Math.ceil((i * K) / n - 1e-9);
        for (let j = 0; j < TRAIL.length; j += 1) {
          const kk = f - 1 - j;
          if (kk < start || !view.wasFull[kk]) break;
          const cell = cells[kk];
          inner(kk, TRAIL[j], reveal(cellX(L, cell), cellY(L, cell)));
        }
        const run = f - start;
        if (!running || run < 2 || delayAt) continue;
        view.lanePhase[i] = (view.lanePhase[i] || 0) + delta * speed;
        const pos = Math.floor(view.lanePhase[i] % (run + 4));
        for (let j = 0; j < 2; j += 1) {
          const kk = start + pos - j;
          if (kk < start || kk >= f - TRAIL.length || !view.wasFull[kk]) continue;
          inner(kk, j ? 0.26 : 0.5, 1);
        }
      }
    }

    // the diagonal: one thin stroke on each front, weight on a log scale of the rate
    if (leaders.length) {
      phase += delta * (0.7 + 2.3 * level);
      const weight = 1.2 + 2.6 * level;
      const reach = Math.max(2, p / 8);
      ctx.lineCap = 'butt';
      for (const [x, y, rv] of leaders) {
        if (rv <= 0) continue;
        const grow = rv;
        const mx = x + c / 2, my = y + c / 2;
        const half = (c / 2 + reach) * grow;
        const x0 = mx - half, y0 = my + half, x1 = mx + half, y1 = my - half;
        ctx.strokeStyle = ORANGE;
        ctx.lineWidth = weight;
        ctx.beginPath(); ctx.moveTo(x0, y0); ctx.lineTo(x1, y1); ctx.stroke();
        const u = phase % 1;
        const from = clamp01(u - 0.14), to = clamp01(u + 0.14);
        ctx.strokeStyle = 'rgba(255, 255, 255, .75)';
        ctx.lineWidth = Math.max(1, weight * 0.45);
        ctx.beginPath();
        ctx.moveTo(x0 + (x1 - x0) * from, y0 + (y1 - y0) * from);
        ctx.lineTo(x0 + (x1 - x0) * to, y0 + (y1 - y0) * to);
        ctx.stroke();
      }
    }

    // byte ruler: which share of the file each letter stands for
    ctx.font = '600 9px Bahnschrift, "Segoe UI", sans-serif';
    ctx.letterSpacing = '0.6px';
    ctx.textBaseline = 'alphabetic';
    if (delayAt) {
      const PG = view.prev.geo, PL = view.prev.L;
      ctx.fillStyle = MUTED;
      for (let gi = 0; gi < PG.ranges.length; gi += 1) {
        const x = PL.left + gi * 6 * PL.p + 1;
        if (wipeT >= delayAt(x, PL.lettersTop)) continue;
        const pk = PG.cells.length;
        ctx.fillText(`${Math.round((PG.ranges[gi][0] / pk) * 100)}-${Math.round((PG.ranges[gi][1] / pk) * 100)}%`, x, PL.lettersTop - 4);
      }
    }
    if (known || done) {
      ctx.fillStyle = view.planeT >= 1 ? INK : MUTED;
      for (let gi = 0; gi < ranges.length; gi += 1) {
        const x = L.left + gi * 6 * p + 1;
        if (delayAt && wipeT < delayAt(x, L.lettersTop)) continue;
        const from = Math.round((ranges[gi][0] / K) * 100);
        const to = Math.round((ranges[gi][1] / K) * 100);
        ctx.fillText(`${from}-${to}%`, x, L.lettersTop - 4);
      }
    }

    // speed strip: the last 30 seconds of total speed as a ticker, sliding one cell left per sample
    const history = model.history || [];
    const hc = model.historyCount || 0;
    if (hc !== view.histCount) { if (view.histCount >= 0 && running && anyActive) view.histAt = clock; view.histCount = hc; }
    const tick = running ? easeInOut(clamp01((clock - view.histAt) / 0.7)) : 1;
    const samples = history.slice(-31);
    const peak = Math.max(1, ...samples.slice(-30));
    const cw = L.cp - (L.cp > 4 ? 2 : 1);
    const ch = L.sp - (L.sp > 4 ? 2 : 1);
    const stripLeft = L.left;
    const stripRight = L.left + 30 * L.cp;
    const shift = L.cp * (1 - tick);
    ctx.save();
    ctx.beginPath();
    ctx.rect(stripLeft, L.stripTop - 1, stripRight - stripLeft - (L.cp - cw), L.stripH + 2);
    ctx.clip();
    for (let j = 0; j < 31; j += 1) {
      const sample = samples[samples.length - 1 - j];
      const filled = sample > 0 ? Math.max(1, Math.round((sample / peak) * 5)) : 0;
      const sx = stripLeft + (29 - j) * L.cp + shift;
      if (sx + cw < stripLeft || sx > stripRight) continue;
      for (let row = 0; row < 5; row += 1) {
        const sy = L.stripTop + row * L.sp;
        if (row >= 5 - Math.min(5, filled)) { ctx.fillStyle = BLUE; ctx.fillRect(sx, sy, cw, ch); }
        else { ctx.strokeStyle = 'rgba(31, 75, 255, .38)'; ctx.lineWidth = 1; ctx.strokeRect(sx + 0.5, sy + 0.5, cw - 1, ch - 1); }
      }
    }
    ctx.restore();
    const room = L.wordW - 30 * L.cp - 16;
    if (room > 120) {
      ctx.font = '600 10px Bahnschrift, "Segoe UI", sans-serif';
      ctx.letterSpacing = '1px';
      ctx.fillStyle = MUTED;
      const tx = L.left + 30 * L.cp + 16;
      const fronts1 = known && n ? `${n} ${n === 1 ? 'FRONT' : 'FRONTS'}` : 'SIZE UNKNOWN';
      ctx.fillText(done ? `${fronts1} - ALL BYTES ON DISK` : fronts1, tx, L.stripTop + 9);
      ctx.fillText(`TOTAL ${speedText(model.totalRate)}  QUEUE ${Math.round(model.queueProgress * 100)}%`, tx, L.stripTop + 9 + 14);
    }
    ctx.letterSpacing = '0px';

    drawRail(live, k);
  }

  function tick(time) {
    const delta = last ? Math.min(0.05, (time - last) / 1000) : 0;
    last = time;
    draw(delta);
    frame = running ? requestAnimationFrame(tick) : 0;
  }

  new ResizeObserver(resize).observe(canvas);

  return {
    /** model: { selected, jobs, totalRate, history, historyCount, queueProgress } (see app.js gridModel) */
    update(next) {
      model = next || EMPTY;
      if (!running) draw(0);
    },
    setRunning(on) {
      if (on === running) return;
      running = on;
      last = 0;
      if (on) frame = requestAnimationFrame(tick);
      else { cancelAnimationFrame(frame); frame = 0; draw(0); }
    },
  };
}
