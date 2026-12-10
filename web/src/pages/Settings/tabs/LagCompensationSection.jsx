import { Trans, useLingui } from '@lingui/react/macro';
import { useContext } from 'preact/hooks';
import { FontAwesomeIcon } from '@fortawesome/react-fontawesome';
import { faCircleInfo } from '@fortawesome/free-solid-svg-icons/faCircleInfo';
import { ApiServiceContext } from '../../../services/ApiService.js';
import Section from '../../../components/Card.jsx';
import { InputGroupField } from '../../../components/SettingsFormField.jsx';
import { Tooltip } from '../../../components/Tooltip.jsx';
import { MachineProfilePicker } from './MachineProfilePicker.jsx';
import { BUILT_IN_PROFILES, profileInUse } from './machineProfiles.js';

// Brew-boiler lag compensation; every field 0 keeps the plain PID loop. Each value is 0 (off) or within
// [min, max]: the same ranges as lag_limits in lib/NanoPbComm/src/LagCompensationLimits.h, which the display and
// controller enforce too.
const FIELDS = [
  { key: 'derivativeFilterS', unit: 's', min: 0.5, max: 10 },
  { key: 'integralZone', unit: '°C', min: 0.5, max: 5 },
  { key: 'integralHoldS', unit: 's', min: 1, max: 60 },
  { key: 'sensorDeadTimeS', unit: 's', min: 2, max: 60 },
  { key: 'waterDeadTimeS', unit: 's', min: 1, max: 60 },
  { key: 'modelHeaterW', unit: 'W', min: 200, max: 2500 },
  { key: 'modelHeatRate', unit: '°C/s', min: 0.05, max: 3 },
  { key: 'inletTempC', unit: '°C', min: 5, max: 70 },
  { key: 'tankFillC', unit: '°C', min: 5, max: 40 },
  { key: 'valveDumpMl', unit: 'ml', min: 0.5, max: 30 },
  { key: 'groupHeatCapacity', unit: 'J/°C', min: 100, max: 5000 },
  { key: 'groupCoupling', unit: 'W/°C', min: 0.5, max: 30 },
  { key: 'boostMarginC', unit: '°C', min: 2, max: 20 },
  { key: 'warmupIntegralZoneC', unit: '°C', min: 2, max: 10 },
  { key: 'flushTargetFactor', unit: '×', min: 0.5, max: 1.2 },
  { key: 'flushTargetHoldS', unit: 's', min: 1, max: 120 },
  { key: 'tankRiseC', unit: '°C', min: 1, max: 40 },
  { key: 'tankWarmMin', unit: 'min', min: 10, max: 600 },
  { key: 'noRiseBrewS', unit: 's', min: 30, max: 300 },
  { key: 'noRiseSteamS', unit: 's', min: 60, max: 900 },
];

// Always shown: what a person sets or checks. The rest is under Advanced (closed by default); every value stays
// editable, since profiles and the tune routine write to them. Values a calibration measures say so.
const MAIN_KEYS = [
  'modelHeaterW',
  'modelHeatRate',
  'sensorDeadTimeS',
  'waterDeadTimeS',
  'tankFillC',
];
const CALIBRATED = {
  modelHeaterW: 'autotune',
  modelHeatRate: 'autotune',
  sensorDeadTimeS: 'autotune',
  waterDeadTimeS: 'tune',
  valveDumpMl: 'tune',
  flushTargetFactor: 'tune',
};

const sameNumber = (a, b) => Math.abs(Number(a ?? 0) - Number(b ?? 0)) < 1e-6;

const inRangeOrOff = (value, min, max) => {
  const v = Number(value);
  return value === '' || v === 0 || (v >= min && v <= max);
};

export function LagCompensationSection({ formData, onChange, setField }) {
  const { t } = useLingui();
  const labels = {
    derivativeFilterS: t`Derivative filter`,
    integralZone: t`Integral zone`,
    integralHoldS: t`Integral pause after flow`,
    sensorDeadTimeS: t`Sensor dead time`,
    waterDeadTimeS: t`Water dead time`,
    modelHeaterW: t`Heater power`,
    modelHeatRate: t`Full-power heat-up rate`,
    inletTempC: t`Tank water temperature`,
    tankFillC: t`Tank fill temperature`,
    valveDumpMl: t`Valve dump per flush`,
    groupHeatCapacity: t`Group head heat capacity`,
    groupCoupling: t`Group head coupling`,
    boostMarginC: t`Heat-up boost margin`,
    warmupIntegralZoneC: t`Warm-up integral zone`,
    flushTargetFactor: t`Flush to target factor`,
    flushTargetHoldS: t`Flush to target heater hold`,
    tankRiseC: t`Tank warming`,
    tankWarmMin: t`Tank warming time`,
    noRiseBrewS: t`Safety: no-rise time (brew)`,
    noRiseSteamS: t`Safety: no-rise time (steam)`,
  };
  const help = {
    derivativeFilterS: t`Smooths the D term so thermocouple steps don't switch the heater. Try 2 s; long filters delay its braking.`,
    integralZone: t`Integral only runs within this distance of the target, and pauses while water flows and for the integral pause after. Try 1.5 °C.`,
    integralHoldS: t`How long the integral stays paused after water stops flowing. Shorter recovers from a shot faster; too short can overshoot. 0 uses the sensor dead time.`,
    sensorDeadTimeS: t`Delay from heater on to the temperature starting to rise.`,
    waterDeadTimeS: t`Time from water starting to flow until the temperature has dropped about half way; often shorter than the heater's (about 12 s on a Silvia). 0 uses the sensor dead time.`,
    modelHeaterW: t`Element power, e.g. 1100 W for a 230 V Rancilio Silvia.`,
    modelHeatRate: t`Steady rise at full power, measured mid-warm-up (k'). Autotune measures and saves it, with the dead time and heater power.`,
    inletTempC: t`Temperature of the water drawn in by a shot or flush. A tank beside the boiler warms up; 0 assumes 23 °C. Used while the tank fill temperature is 0.`,
    tankFillC: t`Temperature of fresh tank water (lower in winter). Set it to estimate the tank instead: it warms while the machine is on and resets on a refill. 0 uses the fixed tank water temperature.`,
    valveDumpMl: t`Water the 3-way valve dumps into the drip tray when a flush or shot ends: weigh the tray after a flush. It leaves the boiler too. 0 counts none (about 5 ml on a Silvia).`,
    groupHeatCapacity: t`How much heat the group head holds. With the coupling it tracks how cold the group head is, so a warm-up keeps heating it instead of sagging below the target. 0 turns it off (1343 J/°C on a Silvia).`,
    groupCoupling: t`How fast heat moves from the boiler water into the group head (4.3 W/°C on a Silvia).`,
    boostMarginC: t`The heater runs flat out after a cold start until the boiler, counting heat already on its way, is this far below the target. Raise it if a cold start overshoots. 0 uses 5 °C.`,
    warmupIntegralZoneC: t`Integral zone used until the boiler first reaches the target after a warm-up, so a warm-up that stops a few degrees short still closes the gap. 0 uses the integral zone throughout (5 °C on a Silvia, with a 12 °C boost margin).`,
    flushTargetFactor: t`Share of the shown surplus a flush to target takes off. Lower it if flushes to target land under the target. 0 uses 1.0 (0.91 on a Silvia).`,
    flushTargetHoldS: t`How long the heater stays off after a flush to target, until the flush's effect reaches the sensor. 0 uses 30 s.`,
    tankRiseC: t`How far above the fill temperature the tank settles after hours beside the hot boiler. 0 uses 18 °C.`,
    tankWarmMin: t`Time constant of that warming while the machine is on. 0 uses 120 minutes.`,
    noRiseBrewS: t`The heater stops (until a restart) after this long near full power with no water flowing and the temperature not rising: a sensor off the boiler. Raise it for a slow sensor. 0 uses 60 s.`,
    noRiseSteamS: t`The same at steam temperatures, where steaming milk holds the heater flat out. 0 uses 300 s.`,
  };
  // What each advanced setting does, on hover (or tap: the icon takes focus) beside its label.
  const tips = {
    derivativeFilterS: t`Smooths the D term (the part reacting to how fast the temperature changes) so the thermocouple's 0.25 °C steps don't flick the heater between 0 and 100 %. Longer calms it more but brakes a real rise later.`,
    integralZone: t`The integral (the slow, building correction) only runs within this distance of the target, and pauses while water flows and for the integral pause after, so a flush dip can't wind it up into an overshoot.`,
    integralHoldS: t`After a flush or shot the sensor only shows the real effect about one dead time later, so the integral waits that long before correcting. A shorter pause lets it help pull the boiler back sooner, at the risk of learning a dip that's already being corrected. 0 waits the sensor dead time.`,
    valveDumpMl: t`Water the 3-way valve releases into the drip tray each time a flush or shot ends. It leaves the boiler too, so it's counted as cold water drawn in. Tune this machine measures it from the drip tray weight.`,
    groupHeatCapacity: t`After a cold start the brass group head keeps soaking up heat for about 10 minutes after the boiler first reaches its target, so the boiler sagged 2-3.5 °C below it. The controller tracks the group head's temperature and counts that heat, so it keeps heating through the sag. Fitted to logged warm-ups.`,
    groupCoupling: t`How quickly the group head takes heat from the boiler water. Together with the heat capacity: a big, slowly coupled group head soaks up heat for longer.`,
    boostMarginC: t`After minutes at full power the element and boiler wall hold more heat than the predictor counts, so the boiler keeps rising after the boost stops. A larger margin stops it sooner and lets the PID finish the last few degrees: slower to the target, less overshoot.`,
    flushTargetFactor: t`Correction to the calculated flush volume for heat the simple model misses, mainly the group head. Lower it if flushes to target land under the brew temperature, raise it if they land over.`,
    flushTargetHoldS: t`How long the heater stays off after a flush to target, so the flush's cooling reaches the slow sensor before the PID reacts and it doesn't heat into a dip that's already corrected.`,
    tankRiseC: t`How far above the fill temperature the tank water settles after hours beside the hot boiler: 25 °C fresh water ends up around 43 °C at 18 °C.`,
    tankWarmMin: t`How quickly the tank approaches that warmer temperature while the machine is on. It cools 1.5× slower in standby and resets to the fill temperature on a refill.`,
    inletTempC: t`A fixed tank temperature, used instead of the estimate while the tank fill temperature is 0. Simpler, but wrong as the tank warms through a session.`,
    noRiseBrewS: t`If the heater runs near full power this long with no water flowing and no 2 °C rise, it latches off until a restart: usually a sensor off the boiler. Raise it only for a very slow sensor.`,
    noRiseSteamS: t`The same check at steam temperatures, longer because steaming milk can hold the heater flat out without much rise.`,
  };
  const labelWithTip = key =>
    tips[key] ? (
      <span className='inline-flex items-center gap-1.5'>
        {labels[key]}
        <Tooltip content={<div className='max-w-xs text-xs leading-snug'>{tips[key]}</div>}>
          <button
            type='button'
            className='cursor-help opacity-50 hover:opacity-100 focus:opacity-100'
            aria-label={tips[key]}
            onClick={e => e.preventDefault()}
          >
            <FontAwesomeIcon icon={faCircleInfo} />
          </button>
        </Tooltip>
      </span>
    ) : (
      labels[key]
    );
  const calibratedBy = {
    autotune: t`Set by autotune (Calibration).`,
    tune: t`Set by Tune this machine (Calibration).`,
  };
  const renderField = ({ key, unit, min, max }) => {
    const range = t`0 (off) or ${min}–${max} ${unit}`;
    const by = CALIBRATED[key] ? `${calibratedBy[CALIBRATED[key]]} ` : '';
    return (
      <InputGroupField
        key={key}
        label={labelWithTip(key)}
        htmlFor={key}
        unit={unit}
        helpText={`${by}${help[key]} ${t`Allowed: ${range}.`}`}
        noMargin
      >
        <input
          id={key}
          name={key}
          type='number'
          step='any'
          min='0'
          max={max}
          className='grow'
          placeholder='0'
          value={formData[key] ?? 0}
          onInput={e =>
            // Values between 0 and the minimum are as silly as values above the maximum; block saving.
            e.target.setCustomValidity(
              inRangeOrOff(e.target.value, min, max) ? '' : t`Use ${range}.`,
            )
          }
          onChange={onChange(key)}
        />
      </InputGroupField>
    );
  };
  // The fixed tank temperature only matters while the tank estimate is off (fill temperature 0).
  const estimateOn = Number(formData.tankFillC) > 0;
  const mainFields = FIELDS.filter(f => MAIN_KEYS.includes(f.key));
  const advancedFields = FIELDS.filter(
    f => !MAIN_KEYS.includes(f.key) && !(f.key === 'inletTempC' && estimateOn),
  );
  // A closed Advanced section mustn't hide a change: count the advanced values that differ from the built-in
  // profile in use (only built-ins carry their values here).
  const inUse = profileInUse(formData);
  const inUseBuiltIn = BUILT_IN_PROFILES.find(p => p.name === (inUse.name || inUse.changedFrom));
  const differingAdvanced = inUseBuiltIn
    ? advancedFields.filter(
        f =>
          f.key in inUseBuiltIn.values && !sameNumber(formData[f.key], inUseBuiltIn.values[f.key]),
      ).length
    : 0;
  // Advanced, in groups (only the fields shown above, in this order).
  const ADVANCED_GROUPS = [
    { title: t`PID`, keys: ['derivativeFilterS', 'integralZone', 'integralHoldS'] },
    { title: t`Flush to target`, keys: ['valveDumpMl', 'flushTargetFactor', 'flushTargetHoldS'] },
    {
      title: t`Warm-up`,
      keys: ['groupHeatCapacity', 'groupCoupling', 'boostMarginC', 'warmupIntegralZoneC'],
      toggle: true,
    },
    { title: t`Tank model`, keys: ['tankRiseC', 'tankWarmMin', 'inletTempC'] },
    { title: t`Safety`, keys: ['noRiseBrewS', 'noRiseSteamS'] },
  ];
  const groupHeading = title => (
    <h4 className='text-base-content/80 mb-2 text-xs font-semibold tracking-wide uppercase'>
      {title}
    </h4>
  );
  const learnedLoss = Math.round(Number(formData.modelLossW) || 0);
  const tankEstimate = Math.round(Number(formData.tankEstimateC) || 0);
  const apiService = useContext(ApiServiceContext);
  const onTankRefilled = () => apiService.send({ tp: 'req:tank:refilled' });
  return (
    <Section title={t`Machine Boiler Profile`} className='h-full'>
      {setField && <MachineProfilePicker formData={formData} setField={setField} />}
      {groupHeading(t`Boiler (measured)`)}
      <div className='grid grid-cols-1 gap-4 md:grid-cols-2'>
        {mainFields.filter(f => f.key !== 'tankFillC').map(renderField)}
      </div>
      <div className='mt-4'>{groupHeading(t`Tank`)}</div>
      <div className='grid grid-cols-1 gap-4 md:grid-cols-2'>
        {mainFields.filter(f => f.key === 'tankFillC').map(renderField)}
      </div>
      {tankEstimate > 0 && (
        <div className='mt-4 flex items-center gap-3 text-sm'>
          <span className='opacity-70'>
            <Trans>Estimated tank water now: {tankEstimate} °C</Trans>
          </span>
          <button type='button' className='btn btn-sm btn-outline' onClick={onTankRefilled}>
            <Trans>Tank refilled</Trans>
          </button>
        </div>
      )}
      <details className='border-base-content/10 mt-4 rounded-lg border p-3'>
        <summary className='cursor-pointer text-sm font-medium'>
          <Trans>Advanced</Trans>
          {differingAdvanced > 0 && (
            <span className='text-warning ml-2'>
              <Trans>
                ({differingAdvanced} differ from {inUseBuiltIn.name})
              </Trans>
            </span>
          )}
        </summary>
        {ADVANCED_GROUPS.map(group => {
          const fields = advancedFields.filter(f => group.keys.includes(f.key));
          if (fields.length === 0) return null;
          return (
            <div key={group.title} className='mt-4'>
              {groupHeading(group.title)}
              <div className='grid grid-cols-1 gap-4 md:grid-cols-2'>{fields.map(renderField)}</div>
              {group.toggle && (
                <div className='mt-3'>
                  <label
                    htmlFor='groupAfterBoost'
                    className='label cursor-pointer justify-start gap-3'
                  >
                    <input
                      id='groupAfterBoost'
                      name='groupAfterBoost'
                      type='checkbox'
                      className='toggle toggle-primary toggle-sm'
                      checked={!!formData.groupAfterBoost}
                      onChange={onChange('groupAfterBoost')}
                    />
                    <span className='text-sm'>
                      <Trans>Count the group head from the end of the boost</Trans>
                    </span>
                  </label>
                  <p className='text-xs opacity-70'>
                    <Trans>
                      Adds heat for the cold group head as soon as the heat-up boost stops, not only
                      once the boiler reaches the target. Use it with a larger boost margin (12 °C
                      on a Silvia); with the default 5 °C it overshoots.
                    </Trans>
                  </p>
                </div>
              )}
            </div>
          );
        })}
      </details>
      {learnedLoss > 0 && (
        <p className='mt-4 text-sm opacity-70'>
          <Trans>
            Learned standing heat loss: {learnedLoss} W. The predictor starts from this after a
            restart.
          </Trans>
        </p>
      )}
    </Section>
  );
}
