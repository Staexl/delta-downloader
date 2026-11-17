// Formatting helpers shared by the interface.

const UNITS = ['B', 'KiB', 'MiB', 'GiB', 'TiB'];

/** Splits a byte count into a number string and a binary unit, e.g. ["4.1", "GiB"]. */
export function byteParts(value) {
  let amount = Math.max(0, Number(value) || 0);
  let unit = 0;
  while (amount >= 1024 && unit < UNITS.length - 1) { amount /= 1024; unit += 1; }
  const digits = unit === 0 ? 0 : amount >= 100 ? 0 : amount >= 10 ? 1 : 2;
  return [amount.toFixed(digits), UNITS[unit]];
}

export function bytes(value) {
  const [amount, unit] = byteParts(value);
  return `${amount} ${unit}`;
}

export function speed(value) {
  return value > 0 ? `${bytes(value)}/s` : '';
}

/** "1 h 05 min", "3 min 20 s", "45 s". Empty when unknown. */
export function duration(seconds) {
  if (!Number.isFinite(seconds) || seconds < 0) return '';
  const total = Math.ceil(seconds);
  if (total >= 86400 * 30) return 'over a month';
  if (total >= 86400) return `${Math.floor(total / 86400)} d ${Math.floor((total % 86400) / 3600)} h`;
  if (total >= 3600) return `${Math.floor(total / 3600)} h ${String(Math.floor((total % 3600) / 60)).padStart(2, '0')} min`;
  if (total >= 60) return `${Math.floor(total / 60)} min ${String(total % 60).padStart(2, '0')} s`;
  return `${total} s`;
}

export function fraction(done, total) {
  if (!(total > 0)) return 0;
  return Math.min(1, Math.max(0, done / total));
}

export function percentText(done, total) {
  if (!(total > 0)) return '';
  const value = fraction(done, total) * 100;
  if (value >= 100) return '100';
  if (value <= 0) return '0';
  return value >= 10 ? String(Math.floor(value)) : value.toFixed(1);
}

export function hostOf(url) {
  try { return new URL(url).host; } catch (error) { return ''; }
}

export function extension(name) {
  const dot = name.lastIndexOf('.');
  if (dot <= 0 || name.length - dot > 6) return '';
  return name.slice(dot + 1).toLowerCase();
}

export function plural(count, word, many = `${word}s`) {
  return `${count} ${count === 1 ? word : many}`;
}

export function dateTime(milliseconds) {
  if (!milliseconds) return '';
  return new Date(milliseconds).toLocaleString(undefined, { dateStyle: 'medium', timeStyle: 'short' });
}
