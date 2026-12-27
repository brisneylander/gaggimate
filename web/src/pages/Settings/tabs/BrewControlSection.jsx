import { useLingui } from '@lingui/react/macro';
import Section from '../../../components/Card.jsx';

// Model-predictive control (feat/mpc, built-in Rancilio Silvia model): in shadow it computes alongside the heater and
// reports what it would do; in control it heats the brew boiler itself (steam and fallback stay on the PID).
export function BrewControlSection({ formData, onChange }) {
  const { t } = useLingui();
  const mode = Math.min(2, Math.max(0, Number(formData.brewControl ?? 0)));
  const on = mode > 0;
  return (
    <Section title={t`Model-Predictive Control`}>
      <div className='grid grid-cols-1 gap-4 md:grid-cols-2'>
        <div className='form-control'>
          <label htmlFor='brewControl' className='mb-2 block text-sm font-medium'>
            {t`MPC`}
          </label>
          <select
            id='brewControl'
            name='brewControl'
            className='select select-bordered w-full'
            value={mode}
            onChange={onChange('brewControl')}
          >
            <option value={0}>{t`Off`}</option>
            <option value={1}>{t`Shadow: compute and log alongside, no control`}</option>
            <option value={2}>{t`In control (experimental): the MPC heats the brew boiler`}</option>
          </select>
          <p className='mt-1 text-xs opacity-70'>
            {t`An experimental model-predictive controller with a model of the Rancilio Silvia. In shadow it runs next to this heater and reports what it would do (shown to the logger as mw, mp, ml). In control it heats the brew boiler through the same safety checks; steam stays on the PID, and if the model and the reading disagree by over 3 °C for 30 s the PID takes over until the next Standby.`}
          </p>
        </div>
        {on && (
          <div className='form-control'>
            <label htmlFor='mpcSmoothing' className='mb-2 block text-sm font-medium'>
              {t`MPC smoothing`}
            </label>
            <input
              id='mpcSmoothing'
              name='mpcSmoothing'
              type='number'
              min='0'
              max='1000'
              step='1'
              className='input input-bordered w-full'
              value={formData.mpcSmoothing ?? 0}
              onChange={onChange('mpcSmoothing')}
            />
            <p className='mt-1 text-xs opacity-70'>
              {t`How much it avoids changing the heater power: higher is smoother and slower. 0 uses the default (20).`}
            </p>
          </div>
        )}
      </div>
    </Section>
  );
}
