// Caramella stage: the concert comes alive only while data is really moving.
// Dancers step through their four poses on the beat, beams sweep, and the floor meters
// show the recent transfer speed.

const BEATS_PER_MINUTE = 164;
const METER_COUNT = 26;

export function createConcert(root) {
  const meters = root.querySelector('#meters');
  const bars = [];
  for (let index = 0; index < METER_COUNT; index += 1) {
    const bar = document.createElement('i');
    meters.append(bar);
    bars.push(bar);
  }
  const beat = 60 / BEATS_PER_MINUTE;
  root.style.setProperty('--beat', `${beat}s`);
  let timer = 0, pose = 0, live = false, allowed = true;

  function step() {
    pose = (pose + 1) % 4;
    root.style.setProperty('--frame', String(pose));
  }

  function apply() {
    const on = live && allowed;
    root.toggleAttribute('data-live', on);
    if (on) root.setAttribute('data-held', '');   // from now on the dancers pause in place instead of resetting
    if (on && !timer) timer = setInterval(step, beat * 1000);
    if (!on && timer) {
      // Keep `pose` and the current --frame: the pause holds the dancers where they stopped.
      clearInterval(timer);
      timer = 0;
    }
  }

  return {
    /** active: data is moving; history: recent speed samples in bytes per second. */
    update({ active, history }) {
      live = active;
      apply();
      const recent = history.slice(-METER_COUNT);
      const peak = Math.max(1, ...recent);
      bars.forEach((bar, index) => {
        const sample = recent[index - (METER_COUNT - recent.length)] || 0;
        bar.style.setProperty('--v', active && allowed ? (sample / peak).toFixed(3) : '0');
      });
    },
    setRunning(on) {
      allowed = on;
      apply();
    },
  };
}
