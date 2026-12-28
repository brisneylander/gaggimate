#pragma once
// Boiler model for model-predictive heater control (brew temperatures; steam stays on the PID).
//
// Three heat stores (body, water, group head) joined by conductances, a heater feeding one of them, the sensor reading
// one of them through a transport delay and a first-order lag. Field names follow mdwasp's BrewMpcModel (GaggiMate
// Discord, 2026-12) so models fitted from logs and models built from CAD can be compared line by line. Added here, all
// 0 by default so a model written for his struct behaves the same:
//   probeDeadS       transport delay on the sensor, separate from the heater's deadSteps (the Silvia: ~16 s)
//   headLossWPerK    the group head's own loss to the room (it sits outside the boiler insulation)
//   portafilterJPerK heat capacity added to the group head while a portafilter is locked in
//
// Plain C++ (no Arduino): the same code runs in the firmware, the native tests and the fitting tools.
#include <cmath>
#include <cstdint>

namespace mpc {

enum class MpcNode : uint8_t { Water, Body };

struct BrewMpcModel {
    float bodyJPerK;  // boiler wall (or, heater on Body, the element and the fast part of the wall)
    float waterJPerK; // water and whatever moves with it
    float headJPerK;  // group head and the brass that heats with it
    float heaterW;
    float ambientC, inletC; // room; water drawn is replaced at inletC
    float topShare;         // share of the water in a top layer: only 1.0 (one mixed volume) is modelled
    float wallWPerK;        // body <-> water
    float wallTopShare;     // share of wallWPerK to the top layer: unused while topShare is 1.0
    float headWPerK;        // water <-> group head
    float lossWPerK;        // body -> room
    float probeLagS;        // first-order lag of the reading
    uint16_t deadSteps;     // heater dead time, in model steps (STEP_S)
    float flowPersistS;     // estimator: how long after flow the loss learning stays paused
    float learnWPerKS;      // estimator: learning rate of the unmodelled loss
    MpcNode heaterAt, sensorAt, controlAt;
    float probeDeadS = 0.0f;
    float headLossWPerK = 0.0f;
    float portafilterJPerK = 0.0f;
};

constexpr float STEP_S = 0.25f;            // model step
constexpr float WATER_J_PER_ML_K = 4.18f;  // heat to warm 1 ml of water by 1 K
constexpr int MAX_PROBE_DEAD_STEPS = 160;  // 40 s
constexpr int MAX_HEATER_DEAD_STEPS = 160; // 40 s

// Share of the pump model's flow that cools the boiler in a shot, with the tank at the display's estimate. Forecasting
// 12 logged shots and flushes (La Simona, 20-27 Dec 2026) from their first second with the logged heater and flow, the
// fitted 17.7 °C inlet ended 2.6 °C too cold on average; a 28 °C tank needs ~0.92 to end level.
constexpr float SHOT_DRAW_SCALE = 0.92f;

// Rancilio Silvia V4 (230 V, 1100 W, factory boiler insulation), fitted to tools/silvia-data by
// scripts/fit_mpc_model.py: heater into a small element node, sensor on the water. Fit 0.94 °C rms on five cold
// starts, 0.80 °C on six held-back warm PID Calibration runs. headJPerK varies ±250 J/K between runs (the portafilter
// in or out adds ~200).
constexpr BrewMpcModel BREW_MODEL_SILVIA = {
    40.98f,  // bodyJPerK  — the element (heater on Body)
    1516.1f, // waterJPerK — water and boiler wall
    1451.4f, // headJPerK
    1100.0f, // heaterW
    22.0f,   // ambientC
    17.71f,  // inletC     — fitted; the tank is warmer, so the pump model likely overstates the flow ~20 %
    1.0f,    // topShare
    9.101f,  // wallWPerK
    1.0f,    // wallTopShare
    3.384f,  // headWPerK
    0.0f,    // lossWPerK  — the loss is on the group head (headLossWPerK)
    17.2f,   // probeLagS
    0,       // deadSteps  — the delay is on the sensor (probeDeadS)
    15.0f,   // flowPersistS
    0.3f,    // learnWPerKS — random walk of the learned extra loss, W per s
    MpcNode::Body,
    MpcNode::Water,
    MpcNode::Water,
    15.83f,  // probeDeadS
    0.4678f, // headLossWPerK
    0.0f,    // portafilterJPerK
};

// mdwasp's model for the Silvia from Fusion (capacities from CAD, conductances rough seeds), kept for comparison.
constexpr BrewMpcModel BREW_MODEL_SILVIA_FUSION = {
    448.0f, 1375.0f, 600.0f, 1100.0f, 20.0f, 18.0f, 1.0f,           40.0f,         1.0f,
    20.0f,  2.0f,    5.0f,   8,       15.0f, 2.0f,  MpcNode::Water, MpcNode::Body, MpcNode::Water,
};

// The model's state, stepped open loop: replays a log, and is what the estimator corrects and the controller predicts
// from.
class BrewMpcPlant {
  public:
    explicit BrewMpcPlant(const BrewMpcModel &m) : m(m) {
        probeDead = clampSteps(m.probeDeadS / STEP_S, MAX_PROBE_DEAD_STEPS);
        heaterDead = m.deadSteps > MAX_HEATER_DEAD_STEPS ? MAX_HEATER_DEAD_STEPS : m.deadSteps;
        reset(m.ambientC);
    }

    // Everything at one temperature (after a long rest).
    void reset(float c) {
        body = water = head = probe = c;
        for (int i = 0; i < MAX_PROBE_DEAD_STEPS; ++i)
            probePipe[i] = c;
        for (int i = 0; i < MAX_HEATER_DEAD_STEPS; ++i)
            heaterPipe[i] = 0.0f;
        pipeAt = 0;
    }

    // Holding `reading` at the sensor with no flow, the heater supplying exactly the losses: sets every store to that
    // steady state and returns the holding power (W).
    float settle(float reading) {
        // Unknowns body, water, head, heater power Q. Rows: the three stores' balances (= 0) and the sensed store
        // = reading. Gaussian elimination with partial pivoting on the 4 x 5 augmented matrix.
        const float hb = m.heaterAt == MpcNode::Body ? 1.0f : 0.0f, hw = 1.0f - hb;
        const float kw = m.wallWPerK, kh = m.headWPerK, lb = m.lossWPerK, lh = m.headLossWPerK, a = m.ambientC;
        float A[4][5] = {
            {-(kw + lb), kw, 0.0f, hb, -lb * a},   // body:  Q·hb - kw(b - w) - lb(b - a) = 0
            {kw, -(kw + kh), kh, hw, 0.0f},        // water: Q·hw + kw(b - w) - kh(w - h) = 0
            {0.0f, kh, -(kh + lh), 0.0f, -lh * a}, // head:  kh(w - h) - lh(h - a) = 0
            {m.sensorAt == MpcNode::Body ? 1.0f : 0.0f, m.sensorAt == MpcNode::Water ? 1.0f : 0.0f, 0.0f, 0.0f, reading},
        };
        float x[4] = {reading, reading, reading, 0.0f};
        if (solve4(A, x)) {
            body = x[0];
            water = x[1];
            head = x[2];
        } else {
            body = water = head = reading; // no losses anywhere: anything at the reading is steady
            x[3] = 0.0f;
        }
        probe = reading;
        for (int i = 0; i < MAX_PROBE_DEAD_STEPS; ++i)
            probePipe[i] = sensedNode();
        for (int i = 0; i < MAX_HEATER_DEAD_STEPS; ++i)
            heaterPipe[i] = x[3];
        return x[3];
    }

    // One STEP_S: heater duty 0..1, pump flow (ml/s, drawn from the water and replaced at inletC), portafilter locked in.
    void step(float duty, float flowMlS = 0.0f, bool portafilter = false) {
        const float dt = STEP_S;
        float q = duty * m.heaterW;
        if (heaterDead > 0) {
            const int i = pipeAt % heaterDead;
            const float delayed = heaterPipe[i];
            heaterPipe[i] = q;
            q = delayed;
        }
        const float draw = flowMlS > 0.0f ? flowMlS * WATER_J_PER_ML_K * (water - m.inletC) : 0.0f;
        const float wall = m.wallWPerK * (body - water);
        const float toHead = m.headWPerK * (water - head);
        const float bodyLoss = m.lossWPerK * (body - m.ambientC);
        const float headLoss = m.headLossWPerK * (head - m.ambientC);
        const float qBody = m.heaterAt == MpcNode::Body ? q : 0.0f;
        const float qWater = m.heaterAt == MpcNode::Water ? q : 0.0f;
        body += (qBody - wall - bodyLoss) * dt / m.bodyJPerK;
        water += (qWater + wall - toHead - draw) * dt / m.waterJPerK;
        head += (toHead - headLoss) * dt / (m.headJPerK + (portafilter ? m.portafilterJPerK : 0.0f));
        float sensed = sensedNode();
        if (probeDead > 0) {
            const int i = pipeAt % probeDead;
            const float delayed = probePipe[i];
            probePipe[i] = sensed;
            sensed = delayed;
        }
        probe += m.probeLagS > 0.0f ? (sensed - probe) * dt / m.probeLagS : (sensed - probe);
        ++pipeAt;
    }

    float reading() const { return probe; }
    float controlled() const { return m.controlAt == MpcNode::Water ? water : body; }
    float bodyC() const { return body; }
    float waterC() const { return water; }
    float headC() const { return head; }
    const BrewMpcModel &model() const { return m; }

  private:
    static bool solve4(float A[4][5], float x[4]) {
        for (int c = 0; c < 4; ++c) {
            int p = c;
            for (int r = c + 1; r < 4; ++r)
                if (std::fabs(A[r][c]) > std::fabs(A[p][c]))
                    p = r;
            if (std::fabs(A[p][c]) < 1e-9f)
                return false;
            if (p != c)
                for (int k = 0; k < 5; ++k) {
                    const float t = A[c][k];
                    A[c][k] = A[p][k];
                    A[p][k] = t;
                }
            for (int r = 0; r < 4; ++r) {
                if (r == c)
                    continue;
                const float f = A[r][c] / A[c][c];
                for (int k = c; k < 5; ++k)
                    A[r][k] -= f * A[c][k];
            }
        }
        for (int r = 0; r < 4; ++r)
            x[r] = A[r][4] / A[r][r];
        return true;
    }
    static int clampSteps(float steps, int max) {
        const int s = static_cast<int>(std::lround(steps));
        return s < 0 ? 0 : (s > max ? max : s);
    }
    float sensedNode() const { return m.sensorAt == MpcNode::Water ? water : body; }

    BrewMpcModel m;
    float body = 0.0f, water = 0.0f, head = 0.0f, probe = 0.0f;
    float probePipe[MAX_PROBE_DEAD_STEPS];
    float heaterPipe[MAX_HEATER_DEAD_STEPS];
    int probeDead = 0, heaterDead = 0;
    uint32_t pipeAt = 0;
};

} // namespace mpc
