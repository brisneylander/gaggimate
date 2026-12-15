import { Trans, useLingui } from '@lingui/react/macro';
import Section from '../../../components/Card.jsx';
import { SettingsFormField } from '../../../components/SettingsFormField.jsx';

// Brew boiler control: the PID, or model-predictive control (MPC) with the built-in Rancilio Silvia model. Shadow runs
// the MPC alongside the PID without giving it control, so its plan can be compared on the machine first.
export function BrewControlSection({ formData, onChange }) {
  const { t } = useLingui();
  const mode = Number(formData.brewControl ?? 0);
  return (
    <Section title={t`Brew Temperature Control`}>
      <div className='grid grid-cols-1 gap-4 md:grid-cols-2'>
        <SettingsFormField
          label={t`Controller`}
          htmlFor='brewControl'
          helpText={t`Model-predictive control plans the heater a minute and a half ahead with a model of the boiler (built in for a Rancilio Silvia only). Steam always uses the PID, and so does brewing if the model and the sensor disagree.`}
          noMargin
        >
          <select
            id='brewControl'
            name='brewControl'
            className='select select-bordered w-full'
            value={mode}
            onChange={onChange('brewControl')}
          >
            <option value={0}>{t`PID`}</option>
            <option value={1}>{t`PID, model-predictive in shadow (logged, not in control)`}</option>
            <option value={2}>{t`Model-predictive (experimental, Rancilio Silvia)`}</option>
          </select>
        </SettingsFormField>
        {mode > 0 && (
          <SettingsFormField
            label={t`Smoothing`}
            htmlFor='mpcSmoothing'
            helpText={t`How much the controller avoids changing the heater power: higher is smoother and slower. 0 uses the default (20).`}
            noMargin
          >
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
          </SettingsFormField>
        )}
      </div>
      {mode === 2 && (
        <div className='alert alert-warning mt-4 text-sm' role='note'>
          <Trans>
            Experimental. The model is fitted to one Rancilio Silvia V4: on another machine, use
            shadow mode first.
          </Trans>
        </div>
      )}
    </Section>
  );
}
