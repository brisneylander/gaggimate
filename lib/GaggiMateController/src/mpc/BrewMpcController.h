#pragma once
// Model-predictive heater control for brew temperatures (steam stays on the PID).
//
// Each second: plan the heater for the next horizonS seconds so the controlled store (the water) stays on the setpoint,
// then apply only the first second of the plan and plan again. The plan is a few blocks of constant duty, short near
// now and longer further out; the forecast for each comes from BrewMpcEstimator (the model is affine in the heater
// duty for a given pump plan, so one rollout per block gives the whole response). Cost: squared temperature error over
// the horizon, plus `smoothing` times the squared change in duty between blocks. Duty stays in 0..1. A planned pump
// flow (the profile's next seconds) lets the heater start before the water is drawn rather than after.
#include "BrewMpcEstimator.h"

namespace mpc {

class BrewMpcController {
  public:
    static constexpr int HORIZON_S = 90;
    static constexpr int BLOCKS = 10;
    // Block lengths (s): fine near now, coarse further out; they sum to HORIZON_S.
    static constexpr int BLOCK_S[BLOCKS] = {1, 2, 3, 4, 6, 8, 10, 12, 16, 28};

    float smoothing = 20.0f; // °C² per (duty change)²: the one tuning knob, speed against smoothness
    int sweeps = 60;         // coordinate-descent passes on the 10-variable problem

    // The duty (0..1) for the next second. `flowPlan`: planned pump flow (ml/s) for the next seconds (count values,
    // the last held after; nullptr / 0 = none).
    float update(const BrewMpcEstimator &est, float setpointC, const float *flowPlan = nullptr, int flowCount = 0) {
        for (int k = 0; k < HORIZON_S; ++k)
            zeroDuty[k] = 0.0f;
        for (int k = 0; k < HORIZON_S; ++k)
            flow[k] = flowCount > 0 ? flowPlan[k < flowCount ? k : flowCount - 1] : 0.0f;
        est.rolloutControlled(HORIZON_S, zeroDuty, flow, HORIZON_S, free);
        // Response to each block at full duty (minus the free response): S[k][j].
        int start = 0;
        for (int j = 0; j < BLOCKS; ++j) {
            for (int k = 0; k < HORIZON_S; ++k)
                block[k] = (k >= start && k < start + BLOCK_S[j]) ? 1.0f : 0.0f;
            est.rolloutControlled(HORIZON_S, block, flow, HORIZON_S, r);
            for (int k = 0; k < HORIZON_S; ++k)
                S[k][j] = r[k] - free[k];
            start += BLOCK_S[j];
        }
        // J(u) = Σk (free_k - sp + Σj S_kj u_j)² + smoothing Σj (u_j - u_{j-1})², u_{-1} = the duty applied last.
        for (int i = 0; i < BLOCKS; ++i) {
            g[i] = 0.0f;
            for (int j = 0; j < BLOCKS; ++j)
                H[i][j] = 0.0f;
        }
        for (int k = 0; k < HORIZON_S; ++k) {
            const float e = free[k] - setpointC;
            for (int i = 0; i < BLOCKS; ++i) {
                g[i] += S[k][i] * e;
                for (int j = 0; j < BLOCKS; ++j)
                    H[i][j] += S[k][i] * S[k][j];
            }
        }
        for (int j = 0; j < BLOCKS; ++j) {
            H[j][j] += smoothing * (j + 1 < BLOCKS ? 2.0f : 1.0f);
            if (j > 0)
                H[j][j - 1] -= smoothing, H[j - 1][j] -= smoothing;
        }
        g[0] -= smoothing * lastDuty;
        // Minimise ½u'Hu + g'u over 0 <= u <= 1 (J/2): coordinate descent, warm-started from the last plan moved on.
        for (int s = 0; s < sweeps; ++s)
            for (int i = 0; i < BLOCKS; ++i) {
                if (H[i][i] <= 0.0f)
                    continue;
                float r = g[i];
                for (int j = 0; j < BLOCKS; ++j)
                    if (j != i)
                        r += H[i][j] * plan[j];
                float v = -r / H[i][i];
                plan[i] = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
            }
        lastDuty = plan[0];
        return lastDuty;
    }

    // With no plan from the profile: the flow now goes on for FLOW_HOLD_S, then stops. Heat put in for water that is never
    // drawn can't be taken out again, while heat for water that is still to come is only a few seconds late, so the short
    // guess is the safe one. Holding the flow for the whole horizon ran the heater flat out through every shot and left
    // the boiler 4-5.5 °C hot after it (La Simona 22, 27-28 Dec 2026).
    static constexpr int FLOW_HOLD_S = 3;
    float updateHeldFlow(const BrewMpcEstimator &est, float setpointC, float flowMlS) {
        float held[FLOW_HOLD_S + 1];
        for (int k = 0; k < FLOW_HOLD_S; ++k)
            held[k] = flowMlS;
        held[FLOW_HOLD_S] = 0.0f; // held for the rest of the horizon
        return update(est, setpointC, held, FLOW_HOLD_S + 1);
    }

    // Forget the last plan (a new warm-up, or after the PID had control).
    void reset(float duty = 0.0f) {
        for (float &p : plan)
            p = duty;
        lastDuty = duty;
    }

    const float *lastPlan() const { return plan; }

  private:
    // Working arrays as members: the heater task's stack is small (~3 KB on the ESP32).
    float S[HORIZON_S][BLOCKS] = {};
    float zeroDuty[HORIZON_S] = {}, flow[HORIZON_S] = {}, free[HORIZON_S] = {}, block[HORIZON_S] = {}, r[HORIZON_S] = {};
    float H[BLOCKS][BLOCKS] = {}, g[BLOCKS] = {};
    float plan[BLOCKS] = {};
    float lastDuty = 0.0f;
};

} // namespace mpc
