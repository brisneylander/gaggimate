// BrewMpcEstimator: on a simulated boiler it doesn't know exactly, and on the logged Silvia runs.
#include <unity.h>

#include "SilviaRuns.h"
#include "mpc/BrewMpcEstimator.h"

#include <cmath>
#include <cstdio>

using namespace mpc;

void setUp() {}
void tearDown() {}

static float quantise(float c) { return std::floor(c * 4.0f) / 4.0f; }

// A boiler that loses more than the model says (an uninsulated wall: 0.3 W/K, ~22 W at brew temperature) and a model
// that doesn't know: the filter learns the difference as its extra loss and keeps the water estimate right.
static void test_learns_an_unmodelled_loss() {
    BrewMpcModel truth = BREW_MODEL_SILVIA;
    truth.lossWPerK = 0.3f;
    BrewMpcPlant plant(truth);
    plant.reset(24.0f);
    BrewMpcEstimator est(BREW_MODEL_SILVIA);
    est.reset(24.0f, true);
    float duty = 0.0f;
    float worstLate = 0.0f;
    for (int t = 0; t < 40 * 60; ++t) {
        // Crude control on the true water: full power to 85 °C, then proportional around 96 °C; a 30 s, 2 ml/s draw
        // every 8 minutes.
        const float w = plant.waterC();
        duty = w < 85.0f ? 1.0f : std::fmin(1.0f, std::fmax(0.0f, 0.03f + 0.15f * (96.0f - w)));
        const float flow = (t % 480) >= 400 && (t % 480) < 430 ? 2.0f : 0.0f;
        for (int k = 0; k < 4; ++k)
            plant.step(duty, flow);
        est.update(quantise(plant.reading()), duty, flow);
        if (t > 25 * 60)
            worstLate = std::fmax(worstLate, std::fabs(est.waterC() - plant.waterC()));
    }
    const float trueExtra = 0.3f * (plant.bodyC() - truth.ambientC);
    printf("extra loss learned %.1f W (true %.1f W), worst water error after 25 min %.2f °C\n", est.extraLossW(), trueExtra,
           worstLate);
    TEST_ASSERT_FLOAT_WITHIN(0.3f * trueExtra, trueExtra, est.extraLossW());
    TEST_ASSERT_TRUE(worstLate < 0.5f);
}

// The controller's pump flow idles at a tiny positive value: that's no flow, and mustn't hold the learning off.
static void test_idle_flow_noise_does_not_stop_learning() {
    BrewMpcModel truth = BREW_MODEL_SILVIA;
    truth.lossWPerK = 0.3f;
    BrewMpcPlant plant(truth);
    plant.settle(96.0f);
    BrewMpcEstimator est(BREW_MODEL_SILVIA);
    est.reset(96.0f, false);
    for (int t = 0; t < 1800; ++t) {
        const float duty = std::fmin(1.0f, std::fmax(0.0f, 0.05f + 0.15f * (96.0f - plant.waterC())));
        for (int k = 0; k < 4; ++k)
            plant.step(duty, 0.0f);
        est.update(quantise(plant.reading()), duty, 0.0001f);
    }
    const float trueExtra = 0.3f * (plant.bodyC() - truth.ambientC);
    printf("with 0.0001 ml/s idle flow: extra loss learned %.1f W (true %.1f W)\n", est.extraLossW(), trueExtra);
    TEST_ASSERT_FLOAT_WITHIN(0.3f * trueExtra, trueExtra, est.extraLossW());
}

// Fresh water reaches the probe within seconds, long before probeDeadS: a plant whose probe answers a shot after 4 s,
// watched by a filter that thinks it takes 16. Before the hold ran on the real clock, the shot's first seconds were
// learned as loss (8.6 W here by 20 s in; +10-20 W a shot on La Simona, Dec 2026); now nothing is learned until the
// past timeline is clear of the shot. (The recovery afterwards still teaches it some, as the mismatched probe makes
// the recovery look early; that decays away over minutes.)
static void test_a_shot_is_not_learned_as_loss() {
    BrewMpcModel truth = BREW_MODEL_SILVIA;
    truth.probeDeadS = 4.0f;
    BrewMpcPlant plant(truth);
    plant.settle(96.0f);
    BrewMpcEstimator est(BREW_MODEL_SILVIA);
    est.reset(96.0f, false);
    float before = 0.0f, worst = 0.0f;
    for (int t = 0; t < 1200; ++t) {
        const float duty = std::fmin(1.0f, std::fmax(0.0f, 0.05f + 0.15f * (96.0f - plant.waterC())));
        const float flow = t >= 600 && t < 630 ? 2.0f : 0.0f;
        for (int k = 0; k < 4; ++k)
            plant.step(duty, flow);
        est.update(quantise(plant.reading()), duty, flow);
        if (t == 599)
            before = est.extraLossW();
        if (t >= 600 && t < 655)
            worst = std::fmax(worst, std::fabs(est.extraLossW() - before));
    }
    printf("shot with a 4 s probe: extra loss moved at most %.1f W during the shot and its delay\n", worst);
    TEST_ASSERT_LESS_THAN_FLOAT(0.5f, worst);
}

// pauseLearning holds the extra loss (steaming), and learning resumes once the hold runs out.
static void test_pause_learning() {
    BrewMpcModel truth = BREW_MODEL_SILVIA;
    truth.lossWPerK = 0.3f;
    BrewMpcPlant plant(truth);
    plant.settle(96.0f);
    BrewMpcEstimator est(BREW_MODEL_SILVIA);
    est.reset(96.0f, false);
    float paused = 0.0f;
    for (int t = 0; t < 2400; ++t) {
        if (t < 600)
            est.pauseLearning(120.0f);
        const float duty = std::fmin(1.0f, std::fmax(0.0f, 0.05f + 0.15f * (96.0f - plant.waterC())));
        for (int k = 0; k < 4; ++k)
            plant.step(duty, 0.0f);
        est.update(quantise(plant.reading()), duty, 0.0f);
        if (t == 700)
            paused = est.extraLossW();
    }
    const float trueExtra = 0.3f * (plant.bodyC() - truth.ambientC);
    printf("paused to 720 s: extra loss %.1f W at 700 s, %.1f W at the end (true %.1f W)\n", paused, est.extraLossW(), trueExtra);
    TEST_ASSERT_FLOAT_WITHIN(0.5f, 0.0f, paused);
    TEST_ASSERT_FLOAT_WITHIN(0.3f * trueExtra, trueExtra, est.extraLossW());
}

// Started 8 °C wrong on a warm boiler, the estimate converges within a few minutes.
static void test_recovers_from_a_wrong_start() {
    BrewMpcPlant plant(BREW_MODEL_SILVIA);
    const float hold = plant.settle(96.0f) / BREW_MODEL_SILVIA.heaterW;
    BrewMpcEstimator est(BREW_MODEL_SILVIA);
    est.reset(88.0f, false);
    float err = 0.0f;
    for (int t = 0; t < 300; ++t) {
        for (int k = 0; k < 4; ++k)
            plant.step(hold);
        est.update(quantise(plant.reading()), hold, 0.0f);
        err = std::fabs(est.waterC() - plant.waterC());
    }
    printf("water error after 5 min from an 8 °C wrong start: %.2f °C\n", err);
    TEST_ASSERT_TRUE(err < 0.5f);
}

// On the logged runs: how well the filter follows the reading (innovation), and how well it forecasts the reading
// 30 and 60 s ahead given the heater and pump inputs that followed. That forecast is what the controller plans on.
struct Skill {
    double innov2 = 0, f30 = 0, f60 = 0, hold60 = 0, quiet60 = 0;
    long n = 0, nf = 0, nq = 0;
};
static void replay(const Named &r, Skill &sk) {
    Run run;
    TEST_ASSERT_TRUE_MESSAGE(loadRun(r.name, r.offset, run), r.name);
    const SecondRun s = perSecond(run);
    BrewMpcEstimator est(BREW_MODEL_SILVIA);
    est.reset(s.reading[0], run.cold);
    const int n = static_cast<int>(s.duty.size());
    for (int i = 0; i < n; ++i) {
        est.update(s.reading[i], s.duty[i], s.flow[i]);
        if (i < 60)
            continue; // let it settle in
        sk.innov2 += est.innovation() * est.innovation();
        ++sk.n;
        if (i + 60 < n) {
            const float *d = &s.duty[i + 1], *f = &s.flow[i + 1];
            const int left = n - i - 1;
            const float e30 = est.forecastReading(30, d, f, left) - s.reading[i + 30];
            const float e60 = est.forecastReading(60, d, f, left) - s.reading[i + 60];
            const float h60 = s.reading[i] - s.reading[i + 60];
            sk.f30 += e30 * e30;
            sk.f60 += e60 * e60;
            sk.hold60 += h60 * h60;
            ++sk.nf;
            bool quiet = true; // no pump flow in the 60 s forecast, nor in the delay before it
            for (int k = i - 20; k <= i + 60; ++k)
                quiet = quiet && s.flow[k] <= 0.0f;
            if (quiet) {
                sk.quiet60 += e60 * e60;
                ++sk.nq;
            }
        }
    }
}
static void report(const char *label, const Named *runs, int count, float maxF60, float maxQuiet60) {
    Skill sk;
    for (int i = 0; i < count; ++i)
        replay(runs[i], sk);
    const double innov = std::sqrt(sk.innov2 / sk.n), f30 = std::sqrt(sk.f30 / sk.nf), f60 = std::sqrt(sk.f60 / sk.nf),
                 h60 = std::sqrt(sk.hold60 / sk.nf), q60 = std::sqrt(sk.quiet60 / sk.nq);
    printf("%s: innovation %.3f °C, forecast 30 s %.2f °C, 60 s %.2f °C (no flow: %.2f °C; reading stays put: %.2f °C)\n", label,
           innov, f30, f60, q60, h60);
    TEST_ASSERT_TRUE(innov < 0.15);
    TEST_ASSERT_TRUE(f60 < maxF60);
    TEST_ASSERT_TRUE(q60 < maxQuiet60);
    TEST_ASSERT_TRUE(f60 < 0.5 * h60);
}
static void test_replay_logged_runs() {
    if (dataDir().empty())
        TEST_IGNORE_MESSAGE("tools/silvia-data not found from the working directory");
    // The 60 s forecast is limited by the model, not the filter's noise settings (a sweep moved it < 0.1 °C): on cold
    // starts by the warm-up itself (~0.8 °C with or without flow), on warm runs by the pump model's flow during draws
    // (0.35 °C with the pump off, 0.9 °C overall).
    report("cold starts", FIT_RUNS, 5, 1.0f, 1.0f);
    report("warm PID Calibration", CHECK_RUNS, 6, 1.0f, 0.5f);
}

int main(int, char **) {
    UNITY_BEGIN();
    RUN_TEST(test_learns_an_unmodelled_loss);
    RUN_TEST(test_idle_flow_noise_does_not_stop_learning);
    RUN_TEST(test_a_shot_is_not_learned_as_loss);
    RUN_TEST(test_pause_learning);
    RUN_TEST(test_recovers_from_a_wrong_start);
    RUN_TEST(test_replay_logged_runs);
    return UNITY_END();
}
