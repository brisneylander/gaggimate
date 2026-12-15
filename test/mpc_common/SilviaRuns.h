#pragma once
// Logged Silvia runs (tools/silvia-data) for the native MPC tests, loaded as scripts/fit_mpc_model.py loads them.
#include "mpc/BrewMpcModel.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using mpc::STEP_S;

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

// Per second: the mean heater duty and pump flow over it, and the last reading in it (-1000 when none was logged).
struct SecondRun {
    std::vector<float> duty, flow, reading;
};
static SecondRun perSecond(const Run &r) {
    SecondRun s;
    const int sub = static_cast<int>(1.0f / STEP_S);
    const int n = static_cast<int>(r.duty.size()) / sub;
    s.duty.resize(n);
    s.flow.resize(n);
    s.reading.assign(n, -1000.0f);
    for (int i = 0; i < n; ++i) {
        float d = 0, f = 0;
        for (int k = 0; k < sub; ++k) {
            d += r.duty[i * sub + k];
            f += r.flow[i * sub + k];
        }
        s.duty[i] = d / sub;
        s.flow[i] = f / sub;
    }
    for (size_t k = 0; k < r.t.size(); ++k) {
        const int sec = static_cast<int>(std::ceil(r.t[k])) - 1; // a reading at time t: the second ending at ceil(t)
        if (sec >= 0 && sec < n)
            s.reading[sec] = r.ct[k];
    }
    if (n > 0 && s.reading[0] < -999.0f)
        s.reading[0] = r.ct[0];
    for (int i = 1; i < n; ++i) // fill gaps (Standby logs ~every 30 s) with the last reading
        if (s.reading[i] < -999.0f)
            s.reading[i] = s.reading[i - 1];
    return s;
}
