import { useLingui } from '@lingui/react/macro';
import Section from '../../../components/Card.jsx';

// Model-predictive control in shadow: the MPC (feat/mpc, built-in Rancilio Silvia model) computes alongside the heater
// and reports what it would do (the model's water temperature and the heater power it would apply), without control.
export function BrewControlSection({ formData, onChange }) {
  const { t } = useLingui();
  const on = Number(formData.brewControl ?? 0) > 0;
  return (
    <Section title={t`Model-Predictive Control (shadow)`}>
      <div className='grid grid-cols-1 gap-4 md:grid-cols-2'>
        <div className='form-control'>
          <label htmlFor='brewControl' className='mb-2 block text-sm font-medium'>
            {t`MPC shadow`}
          </label>
          <select
            id='brewControl'
            name='brewControl'
            className='select select-bordered w-full'
            value={on ? 1 : 0}
            onChange={onChange('brewControl')}
          >
            <option value={0}>{t`Off`}</option>
            <option value={1}>{t`On: compute and log alongside, no control`}</option>
          </select>
          <p className='mt-1 text-xs opacity-70'>
            {t`An experimental model-predictive controller with a model of the Rancilio Silvia runs next to this heater and reports what it would do (shown to the logger as mw, mp, ml). The heater itself is unchanged.`}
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
