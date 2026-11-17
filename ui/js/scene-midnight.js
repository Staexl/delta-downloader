// Midnight stage scene: an isometric transfer assembly drawn on a canvas.
// A core block fills as the selected file completes; channel nodes ride an orbit, one per
// connection or peer; champagne packets travel the channels only while data really moves.

const TAU = Math.PI * 2;
const COS30 = Math.cos(Math.PI / 6);
const SIN30 = 0.5;

export function createMidnightScene(canvas) {
  const context = canvas.getContext('2d');
  let width = 0, height = 0, ratio = 1;
  let running = false, frame = 0, last = 0;
  let spin = 0.6;
  let model = { active: false, done: false, progress: 0, lanes: [], rate: 0, failed: false };
  let shown = { progress: 0, energy: 0 };
  const packets = [];

  function resize() {
    const box = canvas.getBoundingClientRect();
    ratio = Math.min(window.devicePixelRatio || 1, 2);
    width = Math.max(1, Math.round(box.width));
    height = Math.max(1, Math.round(box.height));
    canvas.width = Math.round(width * ratio);
    canvas.height = Math.round(height * ratio);
    draw(0);
  }

  // Isometric projection of a point on the floor plane (x, y) lifted by z.
  function project(x, y, z) {
    const scale = Math.min(width / 8.6, height / 5.3);
    return [width * 0.5 + (x - y) * COS30 * scale, height * 0.54 + (x + y) * SIN30 * scale - z * scale];
  }

  function path(points, close) {
    context.beginPath();
    points.forEach(([x, y], index) => (index ? context.lineTo(x, y) : context.moveTo(x, y)));
    if (close) context.closePath();
  }

  function box(cx, cy, size, base, top, tones, stroke) {
    const h = size / 2;
    const a = project(cx - h, cy - h, top), b = project(cx + h, cy - h, top), c = project(cx + h, cy + h, top), d = project(cx - h, cy + h, top);
    const b0 = project(cx + h, cy - h, base), c0 = project(cx + h, cy + h, base), d0 = project(cx - h, cy + h, base);
    context.lineJoin = 'round';
    context.strokeStyle = stroke;
    context.lineWidth = 1;
    context.fillStyle = tones[0]; path([d, c, c0, d0], true); context.fill(); context.stroke();   // left face
    context.fillStyle = tones[1]; path([b, c, c0, b0], true); context.fill(); context.stroke();   // right face
    context.fillStyle = tones[2]; path([a, b, c, d], true); context.fill(); context.stroke();     // top face
    return { a, b, c, d, b0, c0, d0 };
  }

  function orbitPoint(angle, radius) {
    return project(Math.cos(angle) * radius, Math.sin(angle) * radius, 0);
  }

  function drawOrbit(radius, from, to, alpha) {
    context.beginPath();
    for (let step = 0; step <= 48; step += 1) {
      const [x, y] = orbitPoint(from + (to - from) * (step / 48), radius);
      if (step) context.lineTo(x, y); else context.moveTo(x, y);
    }
    context.strokeStyle = `rgba(188, 216, 255, ${alpha})`;
    context.lineWidth = 1.4;
    context.stroke();
  }

  // Point on the curved channel between a node and the top of the core.
  function channelPoint(node, t) {
    const start = project(node.x, node.y, 0.34);
    const end = project(0, 0, 1.25);
    const control = [(start[0] + end[0]) / 2, Math.min(start[1], end[1]) - height * 0.2];
    const u = 1 - t;
    return [u * u * start[0] + 2 * u * t * control[0] + t * t * end[0], u * u * start[1] + 2 * u * t * control[1] + t * t * end[1]];
  }

  function draw(delta) {
    if (!width) return;
    context.setTransform(ratio, 0, 0, ratio, 0, 0);
    context.clearRect(0, 0, width, height);
    shown.progress += (model.progress - shown.progress) * Math.min(1, delta * 4 + (delta ? 0 : 1));
    shown.energy += ((model.active ? 1 : 0) - shown.energy) * Math.min(1, delta * 3 + (delta ? 0 : 1));
    spin += delta * (0.05 + shown.energy * 0.22);

    // floor grid, fading toward the edges
    context.lineWidth = 1;
    for (let line = -4; line <= 4; line += 1) {
      const fade = 0.085 * (1 - Math.abs(line) / 5.2);
      context.strokeStyle = `rgba(188, 216, 255, ${fade})`;
      path([project(line, -4, 0), project(line, 4, 0)]); context.stroke();
      path([project(-4, line, 0), project(4, line, 0)]); context.stroke();
    }

    // soft pool of light under the assembly
    const [glowX, glowY] = project(0, 0, 0);
    const glow = context.createRadialGradient(glowX, glowY, 0, glowX, glowY, Math.min(width, height) * 0.62);
    glow.addColorStop(0, `rgba(188, 216, 255, ${0.10 + shown.energy * 0.07})`);
    glow.addColorStop(1, 'rgba(188, 216, 255, 0)');
    context.fillStyle = glow;
    context.save();
    context.translate(glowX, glowY); context.scale(1, 0.5); context.translate(-glowX, -glowY);
    context.beginPath(); context.arc(glowX, glowY, Math.min(width, height) * 0.62, 0, TAU); context.fill();
    context.restore();

    const lanes = model.lanes.length ? model.lanes : [0];
    const radius = 2.75;
    const nodes = lanes.map((value, index) => {
      const angle = spin + (index / lanes.length) * TAU;
      return { angle, value, x: Math.cos(angle) * radius, y: Math.sin(angle) * radius, depth: Math.cos(angle) + Math.sin(angle) };
    });

    drawOrbit(radius, 0, TAU, 0.16);
    drawOrbit(radius * 0.62, 0, TAU, 0.07);

    const tone = model.failed ? [255, 163, 163] : model.done ? [143, 220, 184] : [188, 216, 255];
    const ink = (alpha) => `rgba(${tone[0]}, ${tone[1]}, ${tone[2]}, ${alpha})`;

    const drawNode = (node) => {
      const lit = model.active && node.value < 1;
      const faces = lit ? ['#1b3a61', '#254a78', '#3a66a0'] : ['#122a48', '#173353', '#1f4068'];
      box(node.x, node.y, 0.5, 0, 0.34, faces, ink(lit ? 0.5 : 0.22));
      // channel
      context.beginPath();
      for (let step = 0; step <= 20; step += 1) {
        const [x, y] = channelPoint(node, step / 20);
        if (step) context.lineTo(x, y); else context.moveTo(x, y);
      }
      context.strokeStyle = ink(lit ? 0.38 : 0.12);
      context.lineWidth = 1;
      context.stroke();
    };

    // nodes behind the core first, then the core, then nodes in front
    nodes.filter((node) => node.depth < 0).forEach(drawNode);

    // platform and core
    box(0, 0, 2.3, -0.16, 0, ['#0e2340', '#12294a', '#183457'], ink(0.26));
    const core = box(0, 0, 1.5, 0, 1.2, ['#14305288', '#1a3b6388', '#22497a'], ink(0.42));
    // fill level inside the core
    const level = 1.2 * shown.progress;
    if (level > 0.01) {
      const h = 0.75;
      const fill = model.done ? 'rgba(143, 220, 184, .34)' : model.failed ? 'rgba(255, 163, 163, .28)' : 'rgba(188, 216, 255, .30)';
      context.fillStyle = fill;
      path([project(-h, h, level), project(h, h, level), project(h, h, 0), project(-h, h, 0)], true); context.fill();
      path([project(h, -h, level), project(h, h, level), project(h, h, 0), project(h, -h, 0)], true); context.fill();
      context.strokeStyle = ink(0.85);
      context.lineWidth = 1.6;
      path([project(-h, h, level), project(h, h, level), project(h, -h, level)]); context.stroke();
    }
    // delta mark on the top face
    const centre = [(core.a[0] + core.c[0]) / 2, (core.a[1] + core.c[1]) / 2];
    const markSize = Math.min(width, height) * 0.058;
    context.beginPath();
    context.moveTo(centre[0], centre[1] - markSize * 0.95);
    context.lineTo(centre[0] + markSize, centre[1] + markSize * 0.5);
    context.lineTo(centre[0] - markSize, centre[1] + markSize * 0.5);
    context.closePath();
    context.strokeStyle = model.active ? '#ecd3a4' : ink(0.8);
    context.lineWidth = 1.7;
    context.lineJoin = 'round';
    context.stroke();

    nodes.filter((node) => node.depth >= 0).forEach(drawNode);

    // packets: emitted only while the transfer is really receiving data
    if (model.active && delta) {
      const perSecond = Math.min(26, 3 + Math.log2(1 + model.rate / 65536) * 3.2);
      nodes.forEach((node, index) => {
        if (node.value >= 1) return;
        if (Math.random() < (perSecond / nodes.length) * delta) packets.push({ lane: index, t: 0, pace: 0.55 + Math.random() * 0.5 });
      });
    }
    for (let index = packets.length - 1; index >= 0; index -= 1) {
      const packet = packets[index];
      packet.t += delta * packet.pace;
      const node = nodes[packet.lane];
      if (packet.t >= 1 || !node) { packets.splice(index, 1); continue; }
      const [x, y] = channelPoint(node, packet.t);
      const [tx, ty] = channelPoint(node, Math.max(0, packet.t - 0.07));
      const fade = Math.sin(packet.t * Math.PI);
      context.strokeStyle = `rgba(236, 211, 164, ${0.55 * fade})`;
      context.lineWidth = 2;
      context.lineCap = 'round';
      context.beginPath(); context.moveTo(tx, ty); context.lineTo(x, y); context.stroke();
      context.fillStyle = `rgba(255, 236, 200, ${0.95 * fade})`;
      context.beginPath(); context.arc(x, y, 2.1, 0, TAU); context.fill();
    }
  }

  function tick(time) {
    const delta = last ? Math.min(0.05, (time - last) / 1000) : 0;
    last = time;
    draw(delta);
    frame = running ? requestAnimationFrame(tick) : 0;
  }

  new ResizeObserver(resize).observe(canvas);

  return {
    /** model: { active, done, failed, progress 0..1, lanes: number[] (each 0..1), rate bytes/s } */
    update(next) {
      model = next;
      if (!running) { packets.length = 0; draw(0); }
    },
    setRunning(on) {
      if (on === running) return;
      running = on;
      last = 0;
      if (on) frame = requestAnimationFrame(tick);
      else { cancelAnimationFrame(frame); packets.length = 0; draw(0); }
    },
  };
}
