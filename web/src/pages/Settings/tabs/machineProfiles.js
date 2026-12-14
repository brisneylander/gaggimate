// Machine profiles: the machine-specific settings (boiler model, delays, gains, pump calibration, flush to target, tank
// warming, safety windows) as one set, built in or as a JSON file. Seasonal values (tank fill / tank water
// temperature) are left out. Ranges match lag_limits (lib/NanoPbComm/src/LagCompensationLimits.h) where they apply.

export const PROFILE_FORMAT = 'gaggimate-machine-profile';
export const PROFILE_VERSION = 1;

// key -> { min, max } for numbers (0 is always allowed: off / default), { csv: n } for comma-separated numbers, or
// { bool: true } for on/off settings.
export const PROFILE_FIELDS = {
  modelHeaterW: { min: 200, max: 2500 },
  modelHeatRate: { min: 0.05, max: 3 },
  sensorDeadTimeS: { min: 2, max: 60 },
  waterDeadTimeS: { min: 1, max: 60 },
  derivativeFilterS: { min: 0.5, max: 10 },
  integralZone: { min: 0.5, max: 5 },
  integralHoldS: { min: 1, max: 60 },
  boostMarginC: { min: 2, max: 20 },
  warmupIntegralZoneC: { min: 2, max: 10 },
  groupAfterBoost: { bool: true },
  valveDumpMl: { min: 0.5, max: 30 },
  groupHeatCapacity: { min: 100, max: 5000 },
  groupCoupling: { min: 0.5, max: 30 },
  flushTargetFactor: { min: 0.5, max: 1.2 },
  flushTargetHoldS: { min: 1, max: 120 },
  tankRiseC: { min: 1, max: 40 },
  tankWarmMin: { min: 10, max: 600 },
  noRiseBrewS: { min: 30, max: 300 },
  noRiseSteamS: { min: 60, max: 900 },
  temperatureOffset: { min: -20, max: 20, allowNegative: true },
  pid: { csv: 3 }, // Kp,Ki,Kd as the form holds them; Kf separately
  kf: { min: 0, max: 10 },
  pumpModelCoeffs: { csv: 2 },
};

// Calibration of the individual machine rather than the model: the temperature offset depends on the thermocouple and
// how it's mounted, and is measured with a Scace or a basket probe. A profile only fills it in while it's unset (empty or
// 0), so loading one never overwrites a calibrated offset (a 110 V Silvia owner lost theirs that way, 2026-11-18), and
// it doesn't count when telling which built-in profile is in use.
export const CALIBRATION_KEYS = ['temperatureOffset'];

// true / false from a boolean, 1 / 0 or their strings; undefined for anything else.
function toBool(v) {
  if (v === true || v === 1 || v === '1' || v === 'true') return true;
  if (v === false || v === 0 || v === '0' || v === 'false') return false;
  return undefined;
}

const isUnset = v => v === undefined || v === null || String(v).trim() === '' || Number(v) === 0;

// The part of a profile's values to write into the form: everything except calibration already set.
export function valuesToApply(values, formData) {
  return Object.fromEntries(
    Object.entries(values).filter(
      ([key]) => !CALIBRATION_KEYS.includes(key) || isUnset(formData[key]),
    ),
  );
}

// Measured on a Rancilio Silvia 230 V with a GaggiMate Pro, 2026-10-28/29 (ROADMAP.md, bench results); group head fitted
// to logged warm-ups, 2026-11-02 (scripts/fit_warmup.py).
export const BUILT_IN_PROFILES = [
  {
    name: 'Rancilio Silvia 230 V',
    values: {
      modelHeaterW: 1100,
      modelHeatRate: 0.6,
      sensorDeadTimeS: 20,
      waterDeadTimeS: 12,
      derivativeFilterS: 2,
      integralZone: 1.5,
      valveDumpMl: 5,
      groupHeatCapacity: 1343,
      groupCoupling: 4.3,
      // Warm-up from cold (PID Calibration cold starts, 2026-12-09..15, tools/silvia-data): the default 5 °C boost margin
      // overshot +1.8 °C; margin 12 alone stalled 3-5 °C short. With the wider warm-up integral zone, the group head
      // counted from the boost's end and La Simona 16's take-back: at the target in 4:21 from 23 °C, +0.5 °C, held
      // within 0.5 °C from arrival.
      boostMarginC: 12,
      warmupIntegralZoneC: 5,
      groupAfterBoost: true,
      flushTargetFactor: 0.91,
      flushTargetHoldS: 30,
      tankRiseC: 18,
      tankWarmMin: 120,
      noRiseBrewS: 60,
      noRiseSteamS: 300,
      temperatureOffset: 5,
      pid: '60,0.658,1500',
      // Thermal feedforward. Synthetic shots from a settled 93 °C (80 ml, three each, 2026-11-03 evening): average dip
      // -5.2 °C at Kf 0, -3.6 at 0.45, -2.9 at 0.7, back within 0.3 °C in 83-101 s at 0.7 for +0.5 °C overshoot. Kf 1.0
      // took only ~0.3 °C more off the dip, inside the run-to-run spread, with more overshoot (2026-11-13).
      kf: 0.7,
      // Stock Ulka pump. A 35 W Olab "silent" pump measured 5.654, 3.302 (2026-11-03): recalibrate after a swap.
      pumpModelCoeffs: '8.644,4.676',
    },
  },
  // Starting points only: the PID gains and temperature offset upstream documents for these machines
  // (https://docs.gaggimate.eu/docs/usage-configuration/, as in upstream's setup-wizard presets). Nothing here was
  // measured, so they leave the boiler model, delays and the rest alone: run Tune this machine for those.
  {
    name: 'Gaggia Classic / Classic Pro / Evo / E24',
    startingPoint: true,
    values: { pid: '58.397,1.027,249.055', kf: 0, temperatureOffset: 8 },
  },
  {
    name: 'DeLonghi Dedica',
    startingPoint: true,
    values: { pid: '10,0.006,140', kf: 0.55, temperatureOffset: 10 },
  },
  {
    name: 'DeLonghi ECP',
    startingPoint: true,
    values: { pid: '32,0.05,42', kf: 0.46, temperatureOffset: 15 },
  },
];

function sameValue(a, b) {
  if (typeof b === 'boolean') return toBool(a ?? false) === b;
  if (a === undefined || a === null || a === '') return false;
  const as = String(a).split(','),
    bs = String(b).split(',');
  return as.length === bs.length && as.every((x, i) => Math.abs(Number(x) - Number(bs[i])) < 1e-6);
}

// A short fingerprint of the profile fields' values (FNV-1a over a normalised list), saved with the profile's name so
// the page can tell later whether the settings are still that profile.
export function profileHash(formData) {
  const norm = v =>
    String(v ?? '')
      .split(',')
      .map(x => (x.trim() === '' ? '' : String(Number(x))))
      .join(',');
  const text = Object.keys(PROFILE_FIELDS)
    .map(
      key =>
        `${key}=${PROFILE_FIELDS[key].bool ? (toBool(formData[key]) ? '1' : '0') : norm(formData[key])}`,
    )
    .join(';');
  let h = 0x811c9dc5;
  for (let i = 0; i < text.length; i++) {
    h ^= text.charCodeAt(i);
    h = Math.imul(h, 0x01000193) >>> 0;
  }
  return h.toString(16).padStart(8, '0');
}

// Which profile the settings are: a built-in they match, else the last applied profile if they still match its
// fingerprint. { name, changedFrom }: name null = custom values (changedFrom: the profile they started from).
export function profileInUse(formData) {
  const builtIn = matchingProfile(formData);
  if (builtIn) return { name: builtIn.name, changedFrom: null };
  const saved = formData.machineProfileName;
  if (saved && formData.machineProfileHash && profileHash(formData) === formData.machineProfileHash)
    return { name: saved, changedFrom: null };
  return { name: null, changedFrom: saved || null };
}

// The built-in profile the form's values match (every value in it), or null: custom values.
export function matchingProfile(formData) {
  return (
    BUILT_IN_PROFILES.find(p =>
      Object.entries(p.values).every(
        ([key, value]) => CALIBRATION_KEYS.includes(key) || sameValue(formData[key], value),
      ),
    ) || null
  );
}

// The profile fields as they are in the settings form now.
export function profileFromForm(name, formData) {
  const values = {};
  for (const key of Object.keys(PROFILE_FIELDS)) {
    if (formData[key] !== undefined && formData[key] !== '') values[key] = formData[key];
  }
  return { format: PROFILE_FORMAT, version: PROFILE_VERSION, name, values };
}

function checkCsv(value, count) {
  const parts = String(value)
    .split(',')
    .map(p => p.trim());
  return parts.length === count && parts.every(p => p !== '' && Number.isFinite(Number(p)));
}

// Validates a parsed profile file. Returns { values, errors }: only known, in-range fields are kept.
export function validateProfile(profile) {
  const errors = [];
  if (!profile || typeof profile !== 'object' || profile.format !== PROFILE_FORMAT) {
    return { values: {}, errors: ['not a GaggiMate machine profile'] };
  }
  if (Number(profile.version) > PROFILE_VERSION)
    errors.push(`newer profile version ${profile.version}`);
  const values = {};
  for (const [key, value] of Object.entries(profile.values || {})) {
    const spec = PROFILE_FIELDS[key];
    if (!spec) {
      errors.push(`unknown setting ${key} (ignored)`);
      continue;
    }
    if (spec.bool) {
      const b = toBool(value);
      if (b !== undefined) values[key] = b;
      else errors.push(`${key}: expected true or false`);
      continue;
    }
    if (spec.csv) {
      if (checkCsv(value, spec.csv)) values[key] = String(value);
      else errors.push(`${key}: expected ${spec.csv} numbers`);
      continue;
    }
    const v = Number(value);
    const ok =
      Number.isFinite(v) &&
      (v === 0 ||
        (v >= spec.min && v <= spec.max) ||
        (spec.allowNegative && v >= spec.min && v <= spec.max));
    if (ok) values[key] = v;
    else errors.push(`${key}: ${value} outside ${spec.min}–${spec.max}`);
  }
  return { values, errors };
}
