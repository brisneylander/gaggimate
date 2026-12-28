// BrewMpcController in closed loop on a simulated Silvia, against the stock GaggiMate PID (Silvia gains, no
// feedforward), through the cases the heater was tested on: a cold start, the PID Calibration profile and a shot.
// The simulated boiler is BrewMpcPlant; the controllers see only the sensor (0.25 °C steps) and the pump model's flow.
// "Mismatched" is a boiler the model doesn't describe exactly: more loss, the portafilter in, warmer tank water, and
// 20 % less real flow than the pump model says (what the fit's 18 °C inlet suggests).
#include <unity.h>

#define constrain(x, lo, hi) ((x) < (lo) ? (lo) : ((x) > (hi) ? (hi) : (x)))
#define PI 3.14159265358979323846
#define ESP_LOGV(...)
static unsigned long fakeMillis = 0;
static unsigned long millis() { return fakeMillis; }
#include "LagCompensationLimits.h"
#include "SimplePID/SimplePID.cpp"
#include "peripherals/GroupHeadEstimate.h"
#include "peripherals/HeatBalancePredictor.cpp"
#include "peripherals/HeatUpBoost.h"

#include "mpc/BrewMpcController.h"

#include <cmath>
#include <cstdio>
#include <functional>

using namespace mpc;

void setUp() {}
void tearDown() {}

struct Truth {
    const char *name;
    BrewMpcModel m;
    float flowScale; // real flow / the pump model's
    bool portafilter;
};
static Truth nominal() { return {"nominal", BREW_MODEL_SILVIA, 1.0f, false}; }
static Truth mismatched() {
    BrewMpcModel m = BREW_MODEL_SILVIA;
    m.lossWPerK = 0.3f;          // ~22 W more loss at brew temperature
    m.portafilterJPerK = 220.0f; // locked in throughout
    m.inletC = 25.0f;
    return {"mismatched", m, 0.8f, true};
}

enum class Ctl { Pid, LaSimona, EstPid, MpcBlind, MpcPlay, MpcPlanned };
static const char *name(Ctl c) {
    switch (c) {
    case Ctl::Pid:
        return "stock PID";
    case Ctl::LaSimona:
        return "La Simona";
    case Ctl::EstPid:
        return "estimator + PID";
    case Ctl::MpcBlind:
        return "MPC";
    case Ctl::MpcPlay:
        return "MPC + plan from play";
    default:
        return "MPC + flow plan";
    }
}

// La Simona's heater (Heater::loopPid / updateLagCompensation), with the settings on the test Silvia (2026-12-15,
// tools/silvia-data runs.json): PID 60 / 0.658 / 1500, Kf 1.0, D filter 2 s, I zone 1.5 °C, sensor dead time 20 s,
// predictor 1100 W / 0.6 °C/s / water 12 s, loss seed 32 W, inlet 32 °C, valve dump 5 ml, group head 1343 J/°C /
// 4.3 W/°C, integral pause = dead time, boost margin 12, warm-up I zone 5, group head from the boost's end, take-back 0.5.
class LaSimonaHeater {
  public:
    LaSimonaHeater() : pid(&output, &control, &sp) {
        pid.setDerivativeInput(&temperature);
        pid.setSamplingFrequency(1.0f);
        pid.setCtrlOutputLimits(0.0f, 1000.0f);
        pid.activateSetPointFilter(false);
        pid.activateFeedForward(false);
        pid.setControllerPIDGains(60.0f, 0.658f, 1500.0f, 0.0f);
        pid.setDerivativeFilterTime(2.0f);
        pid.setIntegralZone(1.5f);
        pid.reset();
        pid.setMode(SimplePID::Control::automatic);
        predictor.configure(1100.0f, 0.6f, 20.0f, INLET_C, 12.0f);
        predictor.seedLoss(32.0f);
        predictor.setValveDump(5.0f);
        groupHead.configure(1343.0f, 4.3f, predictor.getLossWatts() / HeatBalancePredictor::LOSS_REFERENCE_DELTA_C);
        holdTailMs = lag_limits::integralHoldTailMs(0.0f, 20.0f);
    }
    // One second: the reading now, the pump flow now; returns the duty for the next second.
    float step(float reading, float flow, float setpoint, uint32_t nowMs) {
        sp = setpoint;
        temperature = reading;
        const bool flowing = flow > 0.01f;
        if (flowing) {
            lastFlowMs = nowMs;
            flowSeen = true;
        }
        if (flow > HeatUpBoost::FLUSH_FLOW) {
            lastFlushMs = nowMs;
            flushSeen = true;
        }
        pid.setIntegralHold(flowing || (flowSeen && nowMs - lastFlowMs < holdTailMs));
        warmingUp = !setpointReached && sp < HeatUpBoost::STEAM_SETPOINT_C;
        pid.setIntegralZone(warmingUp ? 5.0f : 1.5f);
        if (!setpointReached && temperature >= sp - 0.5f) {
            setpointReached = true;
            pid.offsetIntegralState(-0.5f * wideIntegral);
            wideIntegral = 0.0f;
        }
        if (groupStarted) {
            groupHead.setLossPerK(predictor.getLossWatts() / HeatBalancePredictor::LOSS_REFERENCE_DELTA_C);
            groupHead.update(1.0f, temperature);
        } else {
            groupHead.update(0.001f, temperature);
            groupStarted = true;
        }
        const bool countGroup = setpointReached || (boostEnded && sp < HeatUpBoost::STEAM_SETPOINT_C);
        predictor.setExtraLossWatts(countGroup ? groupHead.getUptakeWatts() : 0.0f);
        predictor.update(1.0f, output / 1000.0f, flowing ? flow : 0.0f, temperature, sp, true);
        control = temperature + predictor.getCorrection();
        // Thermal feedforward (Heater::calculateDisturbanceFeedforwardGain / calculateSafetyScaling), Kf 1.0.
        if (flowing) {
            const float delta = sp - INLET_C;
            float gain = delta > 0.0f ? (4.18f * delta + 5.0f / flow) / 0.95f * 1.0f : 0.0f;
            const float e = temperature - sp;
            const float raw = e > 1.0f ? 0.0f : (e >= 0.0f ? 0.7f + 0.3f * (1.0f - e) : (e > -1.0f ? 0.7f - 0.3f * e : 1.0f));
            safety = 0.85f * raw + 0.15f * safety;
            pid.setDisturbanceFeedforward(flow, gain * safety);
        } else {
            pid.setDisturbanceFeedforward(0.0f, 0.0f);
        }
        const float before = pid.getIntegralState();
        fakeMillis += 1000;
        pid.update();
        if (warmingUp && std::fabs(sp - control) >= 1.5f)
            wideIntegral += pid.getIntegralState() - before;
        if (HeatUpBoost::active(true, sp, control, flushSeen, nowMs - lastFlushMs, 12.0f)) {
            output = 1000.0f;
            boostedOnce = true;
        } else if (boostedOnce) {
            boostEnded = true;
        }
        return output / 1000.0f;
    }

  private:
    static constexpr float INLET_C = 32.0f;
    float output = 0.0f, control = 0.0f, temperature = 0.0f, sp = 0.0f, safety = 1.0f, wideIntegral = 0.0f;
    SimplePID pid;
    HeatBalancePredictor predictor;
    GroupHeadEstimate groupHead;
    uint32_t lastFlowMs = 0, lastFlushMs = 0, holdTailMs = 0;
    bool flowSeen = false, flushSeen = false, setpointReached = false, warmingUp = false, boostedOnce = false, boostEnded = false,
         groupStarted = false;
};

// The estimator as the front end of a PID: P and I act on the estimated water now (no sensor delay to wait for), and a
// model-based feedforward supplies the heat the water drawn takes and the model's losses plus the learned extra loss.
// Scheduled: the integral only within 2 °C of the setpoint and not while water flows.
class EstimatorPid {
  public:
    float kp = 0.25f, ki = 0.004f; // duty per °C, duty per °C·s
    float step(const BrewMpcEstimator &est, float flow, float setpoint) {
        const BrewMpcModel &m = est.model();
        BrewMpcPlant hold(m);
        const float holdW = hold.settle(setpoint);
        const float drawW = flow > 0.0f ? flow * WATER_J_PER_ML_K * (setpoint - m.inletC) : 0.0f;
        const float ff = (holdW + est.extraLossW() + drawW) / m.heaterW;
        const float e = setpoint - est.waterC();
        if (std::fabs(e) < 2.0f && flow <= 0.0f)
            integral += ki * e;
        integral = std::fmax(-0.3f, std::fmin(0.3f, integral));
        float u = ff + kp * e + integral;
        return std::fmax(0.0f, std::fmin(1.0f, u));
    }

  private:
    float integral = 0.0f;
};

struct Result {
    float reachS = -1, overshoot = 0, meanAbs = 0, worst = 0, waterDraw = 0, waterDrawWorst = 0;
};

// Run `seconds` at `sp` (sensor °C). start < 0: settled at sp; else cold at `start`. flow(t): the pump model's flow
// (ml/s) in second t. Error statistics over [statFrom, end); water during draws: the true water while flowing.
static Result run(Ctl ctl, const Truth &tr, float sp, float start, int seconds, int statFrom,
                  const std::function<float(int)> &flow, const std::function<float(int, int)> &playPlan = nullptr) {
    BrewMpcPlant plant(tr.m);
    float duty = 0.0f;
    if (start < 0)
        duty = plant.settle(sp) / tr.m.heaterW;
    else
        plant.reset(start);
    BrewMpcEstimator est(BREW_MODEL_SILVIA);
    est.reset(start < 0 ? sp : start, start >= 0);
    BrewMpcController mpc;
    mpc.reset(duty);
    LaSimonaHeater laSimona;
    EstimatorPid estPid;
    float out = duty * 1000.0f, temp = plant.reading(), setp = sp;
    SimplePID pid(&out, &temp, &setp);
    pid.setSamplingFrequency(1.0f);
    pid.setCtrlOutputLimits(0.0f, 1000.0f);
    pid.activateSetPointFilter(false);
    pid.activateFeedForward(false);
    pid.setControllerPIDGains(112.315f, 0.658f, 1436.887f, 0.0f);
    pid.reset();
    pid.setMode(SimplePID::Control::automatic);
    Result r;
    double sumAbs = 0, sumDraw = 0;
    int n = 0, nDraw = 0;
    bool reached = start < 0;
    // Warm runs start after 15 minutes held at the setpoint by the same controller, so its integral and learned loss are
    // settled; cold runs start at once.
    const int preroll = start < 0 ? 900 : 0;
    for (int t = -preroll; t < seconds; ++t) {
        const float reading = std::floor(plant.reading() * 4.0f) / 4.0f;
        if (t > -preroll)
            est.update(reading, duty, t > 0 ? flow(t - 1) : 0.0f, tr.portafilter);
        if (t < 0) {
            // pre-roll: the same controller, no flow
            if (ctl == Ctl::Pid) {
                temp = reading;
                fakeMillis += 1000;
                pid.update();
                duty = out / 1000.0f;
            } else if (ctl == Ctl::LaSimona) {
                duty = laSimona.step(reading, 0.0f, sp, fakeMillis);
            } else if (ctl == Ctl::EstPid) {
                duty = estPid.step(est, 0.0f, sp);
            } else {
                duty = mpc.update(est, sp);
            }
            for (int k = 0; k < 4; ++k)
                plant.step(duty, 0.0f, tr.portafilter);
            continue;
        }
        if (ctl == Ctl::LaSimona) {
            duty = laSimona.step(reading, t > 0 ? flow(t - 1) : 0.0f, sp, fakeMillis);
        } else if (ctl == Ctl::EstPid) {
            duty = estPid.step(est, t > 0 ? flow(t - 1) : 0.0f, sp);
        } else if (ctl == Ctl::Pid) {
            temp = reading;
            fakeMillis += 1000;
            pid.update();
            duty = out / 1000.0f;
        } else if (ctl == Ctl::MpcPlay) {
            // What the display could send once play is pressed: the profile's flow from then on (exact in flow phases,
            // estimated in pressure phases), nothing before.
            float plan[BrewMpcController::HORIZON_S];
            for (int k = 0; k < BrewMpcController::HORIZON_S; ++k)
                plan[k] = playPlan ? playPlan(t, t + k) : 0.0f;
            duty = mpc.update(est, sp, plan, BrewMpcController::HORIZON_S);
        } else if (ctl == Ctl::MpcPlanned) {
            float plan[BrewMpcController::HORIZON_S];
            for (int k = 0; k < BrewMpcController::HORIZON_S; ++k)
                plan[k] = flow(t + k);
            duty = mpc.update(est, sp, plan, BrewMpcController::HORIZON_S);
        } else {
            duty = mpc.updateHeldFlow(est, sp, flow(t > 0 ? t - 1 : 0)); // only the flow seen so far
        }
        const float f = flow(t);
        for (int k = 0; k < 4; ++k)
            plant.step(duty, f * tr.flowScale, tr.portafilter);
        if (!reached && reading >= sp - 0.5f) {
            reached = true;
            r.reachS = t;
        }
        if (reached)
            r.overshoot = std::fmax(r.overshoot, reading - sp);
        if (t >= statFrom) {
            const float e = std::fabs(reading - sp);
            sumAbs += e;
            r.worst = std::fmax(r.worst, e);
            ++n;
            if (f > 0.0f) {
                const float we = std::fabs(plant.waterC() - sp);
                sumDraw += we;
                r.waterDrawWorst = std::fmax(r.waterDrawWorst, we);
                ++nDraw;
            }
        }
    }
    r.meanAbs = n ? sumAbs / n : 0;
    r.waterDraw = nDraw ? sumDraw / nDraw : 0;
    return r;
}

// mdwasp's PID Calibration profile after a 300 s hold: 1.5 ml/s for 5 s and 30 s, 3 ml/s for 5 s and 30 s, 60 s rests.
static float pidcalFlow(int t) {
    const int s = t - 300;
    if (s < 0)
        return 0.0f;
    if (s < 5)
        return 1.5f;
    if (s >= 65 && s < 95)
        return 1.5f;
    if (s >= 155 && s < 160)
        return 3.0f;
    if (s >= 220 && s < 250)
        return 3.0f;
    return 0.0f;
}
// A shot from a settled boiler at 120 s: 8 s preinfusion at 2 ml/s, then 25 s at 2.5 ml/s.
static float shotFlow(int t) {
    const int s = t - 120;
    return s < 0 ? 0.0f : (s < 8 ? 2.0f : (s < 33 ? 2.5f : 0.0f));
}
static float noFlow(int) { return 0.0f; }

// Plans from play. PID Calibration: play pressed at t = 0 and every draw is flow-controlled, so the plan is exact from
// then on. Shot: play pressed at 120 s as the pump starts; the 8 s preinfusion (2 ml/s, flow-controlled) is exact, the
// main phase is pressure-controlled, so its flow is a guess (2.0 ml/s against 2.5 real) for the expected 25 s.
static float pidcalPlay(int now, int t) { return now >= 0 ? pidcalFlow(t) : 0.0f; }
static float shotPlay(int now, int t) {
    if (now < 120)
        return 0.0f;
    const int s = t - 120;
    return s < 0 ? 0.0f : (s < 8 ? 2.0f : (s < 33 ? 2.0f : 0.0f));
}

static const float SP = 96.0f; // a 90 °C profile with the Silvia's 6 °C offset

static void test_cold_start() {
    for (const Truth &tr : {nominal(), mismatched()})
        for (Ctl c : {Ctl::Pid, Ctl::LaSimona, Ctl::EstPid, Ctl::MpcBlind}) {
            const Result r = run(c, tr, SP, 22.0f, 900, 600, noFlow);
            printf("cold start  %-10s %-16s at target %4.0f s, overshoot %+5.2f, 10-15 min mean error %.2f °C\n", tr.name,
                   name(c), r.reachS, r.overshoot, r.meanAbs);
            if (c == Ctl::MpcBlind) {
                TEST_ASSERT_TRUE(r.reachS > 0 && r.reachS < 330);
                TEST_ASSERT_TRUE(r.overshoot < 1.0f);
                TEST_ASSERT_TRUE(r.meanAbs < 0.3f);
            }
        }
}

static void test_pid_calibration() {
    for (const Truth &tr : {nominal(), mismatched()}) {
        Result pid;
        for (Ctl c : {Ctl::Pid, Ctl::LaSimona, Ctl::EstPid, Ctl::MpcBlind, Ctl::MpcPlay, Ctl::MpcPlanned}) {
            const Result r = run(c, tr, SP, -1.0f, 610, 300, pidcalFlow, pidcalPlay);
            printf("PID Cal     %-10s %-16s reading: mean %.2f worst %.2f °C | water while drawing: mean %.2f worst %.2f °C\n",
                   tr.name, name(c), r.meanAbs, r.worst, r.waterDraw, r.waterDrawWorst);
            if (c == Ctl::Pid)
                pid = r;
            else if (c == Ctl::MpcBlind)
                TEST_ASSERT_TRUE(r.meanAbs < pid.meanAbs);
        }
    }
}

static void test_shot() {
    for (const Truth &tr : {nominal(), mismatched()}) {
        Result pid;
        for (Ctl c : {Ctl::Pid, Ctl::LaSimona, Ctl::EstPid, Ctl::MpcBlind, Ctl::MpcPlay, Ctl::MpcPlanned}) {
            const Result r = run(c, tr, SP, -1.0f, 300, 120, shotFlow, shotPlay);
            printf("shot        %-10s %-16s reading: mean %.2f worst %.2f °C | water while drawing: mean %.2f worst %.2f °C\n",
                   tr.name, name(c), r.meanAbs, r.worst, r.waterDraw, r.waterDrawWorst);
            if (c == Ctl::Pid)
                pid = r;
            else if (c == Ctl::MpcBlind)
                TEST_ASSERT_TRUE(r.waterDraw < pid.waterDraw);
        }
    }
}

// Real shot shapes (La Simona, Dec 2026) on a boiler with a 28 °C tank that draws more or less than the pump model says.
// As in the firmware: the tank estimate and SHOT_DRAW_SCALE go to the estimator, the flow is only what was seen so far.
// `old`: as La Simona 22 had it (fitted inlet, flow held for the whole horizon).
struct Shot {
    const char *name;
    int s1;
    float f1;
    int s2;
    float f2;
    float at(int t) const { return t < 0 ? 0.0f : (t < s1 ? f1 : (t < s1 + s2 ? f2 : 0.0f)); }
    int length() const { return s1 + s2; }
};
struct AfterShot {
    float dip = 0, peak = -99, firstDuty = 0;
};
static AfterShot runShot(const Shot &shot, float drawShare, bool old, float start = 99.0f, float sp = 99.0f) {
    BrewMpcModel real = BREW_MODEL_SILVIA;
    real.inletC = 28.0f;
    BrewMpcPlant plant(real);
    BrewMpcEstimator est(BREW_MODEL_SILVIA);
    if (!old)
        est.setDraw(28.0f, SHOT_DRAW_SCALE);
    BrewMpcController mpc;
    float duty = plant.settle(start) / real.heaterW;
    est.reset(start, false);
    mpc.reset(duty);
    AfterShot r;
    for (int t = start == sp ? -300 : 0; t < 240; ++t) {
        const float flow = shot.at(t - 1);
        est.update(std::floor(plant.reading() * 4.0f) / 4.0f, duty, flow);
        duty = old ? mpc.update(est, sp, &flow, 1) : mpc.updateHeldFlow(est, sp, flow);
        for (int k = 0; k < 4; ++k)
            plant.step(duty, shot.at(t) * drawShare);
        if (t >= 0 && t < shot.length()) {
            r.dip = std::fmin(r.dip, plant.waterC() - sp);
            r.firstDuty = std::fmax(r.firstDuty, duty);
        } else if (t >= shot.length())
            r.peak = std::fmax(r.peak, plant.reading() - sp);
    }
    return r;
}

static void test_no_overshoot_after_a_shot() {
    const Shot shots[] = {{"16 s, 70 ml", 16, 4.4f, 0, 0}, {"26 s, 77 ml", 6, 4.2f, 20, 2.6f}, {"5 s flush", 5, 6.0f, 0, 0}};
    float worstOld = 0;
    for (const Shot &s : shots)
        for (float share : {0.85f, 0.92f, 1.0f}) {
            const AfterShot o = runShot(s, share, true), n = runShot(s, share, false);
            printf("after shot  %-12s draw x%.2f  La Simona 22: dip %+.1f peak %+.1f °C | now: dip %+.1f peak %+.1f °C\n", s.name,
                   share, o.dip, o.peak, n.dip, n.peak);
            worstOld = std::fmax(worstOld, o.peak);
            TEST_ASSERT_TRUE(n.peak < 1.0f);
            TEST_ASSERT_TRUE(n.dip > o.dip - 0.5f); // the shorter guess costs little during the shot
        }
    TEST_ASSERT_TRUE(worstOld > 4.0f); // the simulator shows the overshoot the machine had
}

// Flushing the boiler down after steaming: far above the target, the heater stays off while the water runs.
static void test_flush_after_steam_keeps_heater_off() {
    const Shot flush = {"flush", 6, 5.6f, 0, 0};
    const AfterShot o = runShot(flush, 0.92f, true, 116.0f, 99.0f), n = runShot(flush, 0.92f, false, 116.0f, 99.0f);
    printf("after steam flush at +17 °C: highest duty La Simona 22 %.0f %%, now %.0f %%\n", o.firstDuty * 100, n.firstDuty * 100);
    TEST_ASSERT_TRUE(o.firstDuty > 0.5f);
    TEST_ASSERT_TRUE(n.firstDuty < 0.01f);
}

int main(int, char **) {
    UNITY_BEGIN();
    RUN_TEST(test_cold_start);
    RUN_TEST(test_pid_calibration);
    RUN_TEST(test_shot);
    RUN_TEST(test_no_overshoot_after_a_shot);
    RUN_TEST(test_flush_after_steam_keeps_heater_off);
    return UNITY_END();
}
