#pragma once
// State estimator for model-predictive heater control: a Kalman filter on BrewMpcModel.
//
// The sensor sees the boiler probeDeadS late (the Silvia: ~16 s), then through a first-order lag. Carrying that delay
// inside the filter would take one state per second of it; instead the filter runs on the delayed timeline, where the
// reading lines up with the model without delay: its state is the boiler as it was probeDeadS ago (body, water, group
// head, the lagged reading, and an unmodelled extra loss). Each second the newest reading corrects that past state, and
// the model then runs it forward over the inputs it has had since (kept in a short history) to give the state now.
//
// The extra loss (W, taken from the water) stands in for the PID's integral: whatever the model gets wrong in steady
// state (insulation, mains voltage, the room) the filter learns as a loss, so the controller still lands on target.
// It is held while water flows and for flowPersistS after, when the pump model's flow error would otherwise be learned
// as a loss. That hold runs on the real clock, not the delayed timeline: fresh water reaches the probe within a few
// seconds, well before the probeDeadS the heater's effect takes, so a hold that started only when the flow reached the
// past timeline let the first seconds of every shot be learned as loss (+10-20 W a shot on La Simona, 16-26 Dec 2026).
// The caller can also pause it (pauseLearning), e.g. while steaming, where the steam drawn is a loss the model lacks.
#include "BrewMpcModel.h"

namespace mpc {

class BrewMpcEstimator {
  public:
    static constexpr int N = 5;            // body, water, head, lagged reading, extra loss
    static constexpr int MAX_HISTORY = 64; // seconds of input history (probeDeadS + heater dead time)
    static constexpr float TICK_S = 1.0f;  // one update per second
    // Below this the pump isn't running: the controller's flow estimate idles at a tiny positive value, which counted as
    // flow held the extra-loss learning off for good (La Simona 19, 2026-12-16; La Simona's heater uses the same 0.01).
    static constexpr float MIN_FLOW_ML_S = 0.01f;
    static constexpr int SUBSTEPS = static_cast<int>(TICK_S / STEP_S);

    // Noise (per tick). Reading: the thermocouple's 0.25 °C steps plus noise. Stores: small model error. Extra loss:
    // a random walk of learnWPerKS W per tick.
    float readingVar = 0.02f;
    float nodeVar = 0.0025f; // (0.05 °C)^2 per s on each store (tuned on tools/silvia-data)
    float flowShare = 0.2f;  // the pump model's flow error, as a share of the water drawn
    float maxExtraLossW = 300.0f;

    explicit BrewMpcEstimator(const BrewMpcModel &model) : m(model) {
        delayS = clampInt(static_cast<int>(std::lround(m.probeDeadS / TICK_S)), 0, MAX_HISTORY - 1);
        heaterDelayS = clampInt(static_cast<int>(std::lround(m.deadSteps * STEP_S / TICK_S)), 0, MAX_HISTORY - 1 - delayS);
        reset(m.ambientC, true);
    }

    // Start from a reading: everything at it (cold, after a long rest), or the model's steady state holding it.
    void reset(float reading, bool cold) {
        BrewMpcPlant p(m);
        float hold = 0.0f;
        if (cold) {
            p.reset(reading);
        } else {
            hold = p.settle(reading);
        }
        z[0] = p.bodyC();
        z[1] = p.waterC();
        z[2] = p.headC();
        z[3] = reading;
        z[4] = 0.0f;
        for (int i = 0; i < N; ++i)
            for (int j = 0; j < N; ++j)
                P[i][j] = 0.0f;
        P[0][0] = P[1][1] = P[2][2] = cold ? 0.5f : 2.0f;
        P[3][3] = readingVar;
        P[4][4] = 25.0f * 25.0f;
        const float duty = m.heaterW > 0.0f ? hold / m.heaterW : 0.0f;
        for (int i = 0; i < MAX_HISTORY; ++i)
            hist[i] = {duty, 0.0f, false};
        tick = 0;
        sinceFlowS = 1e9f;
        pausedS = 0.0f;
        lastInnovation = 0.0f;
        rollForward();
    }

    // Once per second: the newest reading, and the heater duty (0..1), pump flow (ml/s) and portafilter state applied
    // over the second just ended.
    void update(float reading, float duty, float flowMlS, bool portafilter = false) {
        hist[tick % MAX_HISTORY] = {duty, flowMlS > MIN_FLOW_ML_S ? flowMlS : 0.0f, portafilter};
        ++tick;
        // The past timeline advances by the second that ended delayS ago.
        const Input u = inputAt(delayS + 1);
        const float heaterDuty = inputAt(delayS + 1 + heaterDelayS).duty;
        // Seconds since flow on the real clock: the past timeline is delayS behind, so it is clear of the flow (and of
        // flowPersistS after it) once this reaches delayS + flowPersistS.
        sinceFlowS = flowMlS > MIN_FLOW_ML_S ? 0.0f : sinceFlowS + TICK_S;
        if (pausedS > 0.0f)
            pausedS -= TICK_S;
        const bool learn = sinceFlowS >= delayS * TICK_S + m.flowPersistS && pausedS <= 0.0f;

        // Predict: z' = f(z, u); F = df/dz (the model is affine in the state for given inputs).
        float base[N], F[N][N];
        stepPast(z, heaterDuty, u, base);
        for (int j = 0; j < N; ++j) {
            float zp[N], out[N];
            for (int i = 0; i < N; ++i)
                zp[i] = z[i];
            zp[j] += 1.0f;
            stepPast(zp, heaterDuty, u, out);
            for (int i = 0; i < N; ++i)
                F[i][j] = out[i] - base[i];
        }
        float FP[N][N], Pn[N][N];
        for (int i = 0; i < N; ++i)
            for (int j = 0; j < N; ++j) {
                float s = 0.0f;
                for (int k = 0; k < N; ++k)
                    s += F[i][k] * P[k][j];
                FP[i][j] = s;
            }
        for (int i = 0; i < N; ++i)
            for (int j = 0; j < N; ++j) {
                float s = 0.0f;
                for (int k = 0; k < N; ++k)
                    s += FP[i][k] * F[j][k];
                Pn[i][j] = s;
            }
        const float drawW = drawScale * u.flow * WATER_J_PER_ML_K * (base[1] - m.inletC);
        const float flowErrC = flowShare * drawW * TICK_S / m.waterJPerK;
        Pn[0][0] += nodeVar;
        Pn[1][1] += nodeVar + flowErrC * flowErrC;
        Pn[2][2] += nodeVar;
        if (learn)
            Pn[4][4] += m.learnWPerKS * m.learnWPerKS;
        for (int i = 0; i < N; ++i)
            z[i] = base[i];

        // Correct with the reading (it measures the lagged-reading state, z[3]).
        const float S = Pn[3][3] + readingVar;
        lastInnovation = reading - z[3];
        float K[N];
        for (int i = 0; i < N; ++i)
            K[i] = Pn[i][3] / S;
        lastLearn = learn;
        if (!learn)
            K[4] = 0.0f;
        for (int i = 0; i < N; ++i)
            z[i] += K[i] * lastInnovation;
        // Joseph form, P = (I - K H) Pn (I - K H)' + K R K': stays consistent for any gain, including the one with the
        // extra loss held (K[4] = 0) while water flows.
        float A[N][N];
        for (int i = 0; i < N; ++i)
            for (int j = 0; j < N; ++j)
                A[i][j] = (i == j ? 1.0f : 0.0f) - (j == 3 ? K[i] : 0.0f);
        float AP[N][N];
        for (int i = 0; i < N; ++i)
            for (int j = 0; j < N; ++j) {
                float s = 0.0f;
                for (int k = 0; k < N; ++k)
                    s += A[i][k] * Pn[k][j];
                AP[i][j] = s;
            }
        for (int i = 0; i < N; ++i)
            for (int j = 0; j < N; ++j) {
                float s = 0.0f;
                for (int k = 0; k < N; ++k)
                    s += AP[i][k] * A[j][k];
                P[i][j] = s + K[i] * K[j] * readingVar;
            }
        z[4] = z[4] > maxExtraLossW ? maxExtraLossW : (z[4] < -maxExtraLossW ? -maxExtraLossW : z[4]);
        rollForward();
    }

    // Hold the extra-loss learning for the next `seconds` (the reading still corrects the temperatures). Call it every
    // tick for as long as the cause lasts; the hold then runs on for `seconds` after the last call.
    void pauseLearning(float seconds) { pausedS = seconds > pausedS ? seconds : pausedS; }
    bool learning() const { return lastLearn; }

    // The state now (the past state run forward over the inputs since).
    float bodyC() const { return now[0]; }
    float waterC() const { return now[1]; }
    float headC() const { return now[2]; }
    float controlledC() const { return m.controlAt == MpcNode::Water ? now[1] : now[0]; }
    float extraLossW() const { return z[4]; }
    float innovation() const { return lastInnovation; } // last reading minus what the filter expected
    int delaySeconds() const { return delayS; }

    // The reading the sensor will show `seconds` from now if the heater, pump and portafilter follow `duty`/`flow`/
    // `portafilter` (one value per second from now; past the end, the last value). `seconds` up to the delay need no
    // future inputs at all: those readings are already on their way.
    float forecastReading(int seconds, const float *duty, const float *flow, int futureCount) const {
        float s[N];
        for (int i = 0; i < N; ++i)
            s[i] = z[i];
        // Past timeline: z is the state at (now - delayS); the reading at (now + seconds) is z[3] at
        // (now - delayS + seconds).
        for (int k = 0; k < seconds; ++k) {
            const int back = delayS - k; // seconds before now of the input applied in this step
            Input u;
            float hd;
            if (back >= 1) {
                u = inputAt(back);
                hd = inputAt(back + heaterDelayS).duty;
            } else {
                const int f = -back; // index into the future inputs
                const int fi = futureCount > 0 ? (f < futureCount ? f : futureCount - 1) : -1;
                u = {fi >= 0 ? duty[fi] : 0.0f, fi >= 0 ? flow[fi] : 0.0f, false};
                const int hb = back + heaterDelayS;
                if (hb >= 1)
                    hd = inputAt(hb).duty;
                else {
                    const int g = -hb;
                    hd = futureCount > 0 ? duty[g < futureCount ? g : futureCount - 1] : 0.0f;
                }
            }
            float out[N];
            stepPast(s, hd, u, out);
            for (int i = 0; i < N; ++i)
                s[i] = out[i];
        }
        return s[3];
    }

    // The controlled store (controlAt) for each of the next `seconds` seconds, from the state now, if the heater and pump
    // follow `duty` / `flow` (one value per second from now; past the end, the last value). out[k] is the value at the
    // end of second k. The heater's dead time takes the first seconds' duty from the history.
    void rolloutControlled(int seconds, const float *duty, const float *flow, int count, float *out) const {
        float s[N];
        for (int i = 0; i < N; ++i)
            s[i] = now[i];
        for (int k = 0; k < seconds; ++k) {
            const int fi = count > 0 ? (k < count ? k : count - 1) : -1;
            const Input u = {fi >= 0 ? duty[fi] : 0.0f, fi >= 0 ? flow[fi] : 0.0f, false};
            float hd;
            if (k < heaterDelayS)
                hd = inputAt(heaterDelayS - k).duty;
            else {
                const int g = k - heaterDelayS;
                hd = count > 0 ? duty[g < count ? g : count - 1] : 0.0f;
            }
            float o[N];
            stepPast(s, hd, u, o);
            for (int i = 0; i < N; ++i)
                s[i] = o[i];
            out[k] = m.controlAt == MpcNode::Water ? s[1] : s[0];
        }
    }

    const BrewMpcModel &model() const { return m; }

    // The water drawn in: the tank's temperature as the machine knows it, and the share of the pump model's flow that
    // really cools the boiler. The fitted inletC stands for both at once, for runs without a puck (see SHOT_DRAW_SCALE).
    void setDraw(float inletC, float scale) {
        m.inletC = inletC;
        drawScale = scale;
    }

  private:
    struct Input {
        float duty, flow;
        bool portafilter;
    };

    static int clampInt(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

    // The input applied over the second that ended `back` seconds ago (1 = the second just ended).
    Input inputAt(int back) const {
        const int i = static_cast<int>(tick) - back;
        if (i < 0)
            return hist[(MAX_HISTORY + (i % MAX_HISTORY)) % MAX_HISTORY]; // before the start: the reset's inputs
        return hist[i % MAX_HISTORY];
    }

    // One second of the model on the past timeline (no sensor delay: z[3] lags the sensed store directly).
    void stepPast(const float *in, float heaterDuty, const Input &u, float *out) const {
        float b = in[0], w = in[1], h = in[2], q = in[3];
        const float extra = in[4];
        const float qHeat = heaterDuty * m.heaterW;
        const float hc = m.headJPerK + (u.portafilter ? m.portafilterJPerK : 0.0f);
        for (int s = 0; s < SUBSTEPS; ++s) {
            const float draw = drawScale * u.flow * WATER_J_PER_ML_K * (w - m.inletC);
            const float wall = m.wallWPerK * (b - w);
            const float toHead = m.headWPerK * (w - h);
            const float qb = m.heaterAt == MpcNode::Body ? qHeat : 0.0f;
            const float qw = m.heaterAt == MpcNode::Water ? qHeat : 0.0f;
            const float nb = b + (qb - wall - m.lossWPerK * (b - m.ambientC)) * STEP_S / m.bodyJPerK;
            const float nw = w + (qw + wall - toHead - draw - extra) * STEP_S / m.waterJPerK;
            const float nh = h + (toHead - m.headLossWPerK * (h - m.ambientC)) * STEP_S / hc;
            b = nb;
            w = nw;
            h = nh;
            const float sensed = m.sensorAt == MpcNode::Water ? w : b;
            q += m.probeLagS > 0.0f ? (sensed - q) * STEP_S / m.probeLagS : (sensed - q);
        }
        out[0] = b;
        out[1] = w;
        out[2] = h;
        out[3] = q;
        out[4] = extra;
    }

    // now = z run forward over the last delayS seconds of inputs.
    void rollForward() {
        float s[N];
        for (int i = 0; i < N; ++i)
            s[i] = z[i];
        for (int back = delayS; back >= 1; --back) {
            float out[N];
            stepPast(s, inputAt(back + heaterDelayS).duty, inputAt(back), out);
            for (int i = 0; i < N; ++i)
                s[i] = out[i];
        }
        for (int i = 0; i < N; ++i)
            now[i] = s[i];
    }

    BrewMpcModel m;
    float drawScale = 1.0f;
    int delayS = 0, heaterDelayS = 0;
    float z[N] = {}, now[N] = {}, P[N][N] = {};
    Input hist[MAX_HISTORY] = {};
    uint32_t tick = 0;
    float sinceFlowS = 1e9f, lastInnovation = 0.0f, pausedS = 0.0f;
    bool lastLearn = false;
};

} // namespace mpc
