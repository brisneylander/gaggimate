// BrewMpcModel: physics checks, and a replay of the logged Silvia runs (tools/silvia-data) against the fitted model.
#include <unity.h>

#include "mpc/BrewMpcModel.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace mpc;

void setUp() {}
void tearDown() {}

static BrewMpcModel lossless() {
    BrewMpcModel m = BREW_MODEL_SILVIA;
    m.lossWPerK = m.headLossWPerK = 0.0f;
    return m;
}

static float stored(const BrewMpcPlant &p) {
    const BrewMpcModel &m = p.model();
    return m.bodyJPerK * p.bodyC() + m.waterJPerK * p.waterC() + m.headJPerK * p.headC();
}

// Without losses or flow every joule from the heater stays in the stores, whichever store it goes into.
static void test_heater_energy_is_conserved() {
    for (MpcNode at : {MpcNode::Body, MpcNode::Water}) {
        BrewMpcModel m = lossless();
        m.heaterAt = at;
        m.deadSteps = 8;
        BrewMpcPlant p(m);
        p.reset(25.0f);
        const float before = stored(p);
        const int steps = 2400; // 600 s
        for (int i = 0; i < steps; ++i)
            p.step(0.5f);
        const float heated = 0.5f * m.heaterW * (steps - m.deadSteps) * STEP_S;
        TEST_ASSERT_FLOAT_WITHIN(heated * 1e-3f, heated, stored(p) - before);
    }
}

// Drawing water at the inlet temperature takes flow · 4.18 · (water - inlet) watts out of the water.
static void test_flow_draws_heat_from_the_water() {
    BrewMpcModel m = lossless();
    BrewMpcPlant p(m);
    p.reset(90.0f);
    const float before = stored(p);
    p.step(0.0f, 2.0f);
    const float expected = 2.0f * WATER_J_PER_ML_K * (90.0f - m.inletC) * STEP_S;
    TEST_ASSERT_FLOAT_WITHIN(0.5f, -expected, stored(p) - before);
}

// settle(): the holding power keeps every store where it is, for both layouts.
static void test_settle_holds_steady() {
    for (const BrewMpcModel &m : {BREW_MODEL_SILVIA, BREW_MODEL_SILVIA_FUSION}) {
        BrewMpcPlant p(m);
        const float hold = p.settle(96.0f);
        TEST_ASSERT_TRUE(hold > 10.0f && hold < 300.0f);
        for (int i = 0; i < 4 * 1800; ++i)
            p.step(hold / m.heaterW);
        TEST_ASSERT_FLOAT_WITHIN(0.01f, 96.0f, p.reading());
    }
    // The Silvia's holding power at 96 °C on the sensor: ~0.46 W/K over ~74 K at the group head, i.e. 30-40 W.
    BrewMpcPlant p(BREW_MODEL_SILVIA);
    const float hold = p.settle(96.0f);
    TEST_ASSERT_TRUE(hold > 25.0f && hold < 45.0f);
}

// The reading doesn't move until the sensor's dead time has passed, then follows through the lag.
static void test_probe_dead_time() {
    BrewMpcModel m = BREW_MODEL_SILVIA;
    m.heaterAt = MpcNode::Water; // heat straight into the sensed store
    m.headWPerK = 0.0f;
    BrewMpcPlant p(m);
    p.reset(25.0f);
    const int dead = static_cast<int>(std::lround(m.probeDeadS / STEP_S));
    for (int i = 0; i < dead; ++i) {
        p.step(1.0f);
        TEST_ASSERT_FLOAT_WITHIN(1e-4f, 25.0f, p.reading());
    }
    for (int i = 0; i < 8; ++i)
        p.step(1.0f);
    TEST_ASSERT_TRUE(p.reading() > 25.0f);
}

// --- Replay of logged runs ------------------------------------------------------------------------------------------

struct Run {
    std::string name;
    std::vector<float> t, ct;      // logged reading (sensor, i.e. shown + offset)
    std::vector<float> duty, flow; // per model step
    bool cold;
};

static std::string dataDir() {
    for (const char *d : {"tools/silvia-data/", "../tools/silvia-data/", "../../tools/silvia-data/"}) {
        std::ifstream f(std::string(d) + "runs.json");
        if (f.good())
            return d;
    }
    return "";
}

static std::vector<std::string> split(const std::string &line) {
    std::vector<std::string> out;
    std::string cell;
    std::stringstream ss(line);
    while (std::getline(ss, cell, ','))
        out.push_back(cell);
    if (!line.empty() && line.back() == ',')
        out.push_back("");
    return out;
}

// As scripts/fit_mpc_model.py load(): from 30 s before the run starts (a warm-up log: before the heater first goes
// above 50 %) to 60 s after it ends; inputs held from one logged row to the next.
static bool loadRun(const std::string &name, float offset, Run &run) {
    std::ifstream f(dataDir() + name + ".csv");
    if (!f.good())
        return false;
    std::string line;
    std::getline(f, line);
    struct Row {
        double ms;
        float ct, hp, fl;
        bool active;
    };
    std::vector<Row> rows;
    while (std::getline(f, line)) {
        const auto c = split(line);
        if (c.size() < 16 || c[2].empty() || !c[15].empty())
            continue;
        rows.push_back({std::stod(c[1]), std::stof(c[2]), c[4].empty() ? 0.0f : std::stof(c[4]),
                        c[7].empty() ? 0.0f : std::max(0.0f, std::stof(c[7])), c[12] == "1"});
    }
    const bool warmupLog = name.rfind("warmup", 0) == 0;
    double start = -1, end = -1;
    for (const Row &r : rows) {
        if (start < 0 && (warmupLog ? r.hp > 50.0f : r.active))
            start = r.ms - 30000.0;
        if (r.active)
            end = r.ms + 60000.0;
    }
    if (start < 0)
        return false;
    if (end < 0)
        end = start + 1500000.0;
    std::vector<Row> in;
    for (const Row &r : rows)
        if (r.ms >= start && r.ms <= end)
            in.push_back(r);
    run.name = name;
    for (const Row &r : in) {
        run.t.push_back(static_cast<float>((r.ms - start) / 1000.0));
        run.ct.push_back(r.ct + offset);
    }
    const int n = static_cast<int>(run.t.back() / STEP_S) + 1;
    size_t j = 0;
    for (int i = 0; i < n; ++i) {
        while (j + 1 < in.size() && run.t[j + 1] <= i * STEP_S)
            ++j;
        run.duty.push_back(in[j].hp / 100.0f);
        run.flow.push_back(in[j].fl);
    }
    run.cold = run.ct[0] < 60.0f;
    return true;
}

static float replayRms(const BrewMpcModel &m, const Run &run) {
    BrewMpcPlant p(m);
    if (run.cold)
        p.reset(run.ct[0]);
    else
        p.settle(run.ct[0]);
    std::vector<float> out(run.duty.size());
    for (size_t i = 0; i < run.duty.size(); ++i) {
        p.step(run.duty[i], run.flow[i]);
        out[i] = p.reading();
    }
    double e2 = 0;
    for (size_t k = 0; k < run.t.size(); ++k) {
        size_t i = static_cast<size_t>(run.t[k] / STEP_S);
        if (i >= out.size())
            i = out.size() - 1;
        const double e = out[i] - run.ct[k];
        e2 += e * e;
    }
    return static_cast<float>(std::sqrt(e2 / run.t.size()));
}

struct Named {
    const char *name;
    float offset;
};
// The fit set and the held-back check set of scripts/fit_mpc_model.py.
static const Named FIT_RUNS[] = {{"coldstart-2026-12-10-boost12", 6},
                                 {"coldstart-2026-12-11-boost8", 6},
                                 {"coldstart-2026-12-13-warmup-fixes", 6},
                                 {"coldstart-2026-12-09-boost5", 6},
                                 {"warmup-2026-11-02-0645", 5}};
static const Named CHECK_RUNS[] = {{"pidcal-2026-12-08-1-lasimona-kf07", 6}, {"pidcal-2026-12-08-2-stock", 6},
                                   {"pidcal-2026-12-08-3-set-a", 6},         {"pidcal-2026-12-08-4-set-b", 6},
                                   {"pidcal-2026-12-08-5-lasimona-kf10", 6}, {"pidcal-2026-12-08-hold20", 6}};

static float setRms(const BrewMpcModel &m, const Named *runs, int n, const char *label) {
    double s = 0;
    printf("%s:", label);
    for (int i = 0; i < n; ++i) {
        Run r;
        TEST_ASSERT_TRUE_MESSAGE(loadRun(runs[i].name, runs[i].offset, r), runs[i].name);
        const float e = replayRms(m, r);
        printf(" %.2f", e);
        s += e * e;
    }
    const float rms = static_cast<float>(std::sqrt(s / n));
    printf("  -> %.2f °C\n", rms);
    return rms;
}

// The fitted Silvia model follows the logged reading: as the fit found (0.94 / 0.80 °C), with a little slack.
static void test_replay_silvia_model() {
    if (dataDir().empty())
        TEST_IGNORE_MESSAGE("tools/silvia-data not found from the working directory");
    TEST_ASSERT_TRUE(setRms(BREW_MODEL_SILVIA, FIT_RUNS, 5, "Silvia fitted, cold starts") < 1.0f);
    TEST_ASSERT_TRUE(setRms(BREW_MODEL_SILVIA, CHECK_RUNS, 6, "Silvia fitted, warm PID Calibration") < 0.9f);
    // mdwasp's Fusion seed, for comparison only (its conductances are rough seeds).
    setRms(BREW_MODEL_SILVIA_FUSION, FIT_RUNS, 5, "Fusion seed, cold starts");
}

int main(int, char **) {
    UNITY_BEGIN();
    RUN_TEST(test_heater_energy_is_conserved);
    RUN_TEST(test_flow_draws_heat_from_the_water);
    RUN_TEST(test_settle_holds_steady);
    RUN_TEST(test_probe_dead_time);
    RUN_TEST(test_replay_silvia_model);
    return UNITY_END();
}
