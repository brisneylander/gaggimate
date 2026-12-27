#ifndef HEATER_H
#define HEATER_H
#include "Autotune/Autotune.h"
#include "GroupHeadEstimate.h"
#include "HeatBalancePredictor.h"
#include "HeaterSafety.h"
#include "Max31855Thermocouple.h"
#include "TemperatureSensor.h"
#include "mpc/BrewMpcController.h"
#include <SimplePID/SimplePID.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <memory>
#include <mutex>

constexpr float MAX_AUTOTUNE_TEMP = 125.0f;
constexpr float TUNER_OUTPUT_SPAN = 1000.0f;

using heater_error_callback_t = std::function<void()>;
using heater_autotune_fail_callback_t = std::function<void()>;
// Kff = combinedKff = output units per watt (disturbance feedforward), derived
// in Heater::loopAutotune as 1000 / heaterWattage when wattage > 0; 0 when the
// caller didn't supply a wattage.
// Autotune result: suggested gains, plus the identified heat-up rate (k', °C/s), dead time (s) and the run's wattage.
using pid_result_callback_t =
    std::function<void(float Kp, float Ki, float Kd, float Kff, float heatRate, float deadTimeS, float heaterW)>;

class HeaterCoordinator;

class Heater {
  public:
    Heater(TemperatureSensor *sensor, uint8_t heaterPin, const heater_error_callback_t &error_callback,
           const pid_result_callback_t &pid_callback, const heater_autotune_fail_callback_t &autotune_fail_callback = nullptr);
    void setup();
    void loop();

    void setSetpoint(float setpoint);
    // Heater off for now with the setpoint and the PID's integral kept (flush to target). stop() clears it.
    void setHold(bool on) { held = on; }
    float getSetpoint() { return setpoint; };
    float getDutyCycle() const { return output / TUNER_OUTPUT_SPAN * 100.0f; }
    void setTunings(float Kp, float Ki, float Kd);
    void autotune(int testTimeSec, int windowSize, int heaterWattage);
    bool isAutotuning() const { return autotuning; }
    // Safety off: clears the setpoint and aborts a running autotune.
    void stop();
    // Must be attached before setup() starts the heater task.
    void setCoordinator(HeaterCoordinator *coordinator) { this->coordinator = coordinator; }

    // Thermal feedforward control
    void setThermalFeedforward(float *pumpFlowPtr = nullptr, float incomingWaterTemp = 23.0f, int *valveStatusPtr = nullptr);
    void setFeedforwardScale(float combinedKff); // Set combined Kff value (output units per watt)

    // Lag compensation; every value <= 0 keeps the legacy behaviour for that part.
    //   derivativeFilterS: low-pass time constant on the D term
    //   integralZoneC: integrate only within this |error| band, and pause the integral while water flows
    //                  and for integralHoldS afterwards (<= 0: sensorDeadTimeS)
    //   boostMarginC: the heat-up boost stops this far below the setpoint (<= 0: HeatUpBoost::BELOW_C)
    //   warmupIntegralZoneC: integral zone until a brew setpoint is first reached (<= 0: integralZoneC throughout)
    //   groupAfterBoost: count the group head's uptake from the end of the heat-up boost, not only from the setpoint
    //   sensorDeadTimeS: delay from heater power to the sensor reacting
    //   modelHeaterW / modelHeatRate (°C/s at full power), with sensorDeadTimeS: heat-balance predictor;
    //                  the PID then runs on measured + not-yet-seen temperature change
    //   modelLossW: standing loss saved from an earlier run to start the predictor from (<= 0: default guess)
    //   inletTempC: tank water temperature for the predictor and the thermal feedforward (<= 0: keep 23 °C)
    //   waterDeadTimeS: delay from water flowing to the sensor reacting (<= 0: same as sensorDeadTimeS)
    void setLagCompensation(float derivativeFilterS, float integralZoneC, float sensorDeadTimeS, float modelHeaterW,
                            float modelHeatRate, float modelLossW = 0.0f, float inletTempC = 0.0f, float waterDeadTimeS = 0.0f,
                            float valveDumpMl = 0.0f, float noRiseBrewS = 0.0f, float noRiseSteamS = 0.0f,
                            float groupHeatCapacity = 0.0f, float groupCoupling = 0.0f, float integralHoldS = 0.0f,
                            float boostMarginC = 0.0f, float warmupIntegralZoneC = 0.0f, bool groupAfterBoost = false);
    float getControlTemperature() const { return controlTemperature; }
    // Predictor's learned standing loss (W), 0 while the predictor is off.
    float getLearnedLossWatts();

    // Model-predictive control in shadow (feat/mpc's mpc/, built-in Silvia model): it computes alongside this heater and
    // reports, never controls. mode 0 off, anything else on.
    void setBrewControl(uint32_t mode, float smoothing);
    struct MpcReport {
        float waterC, dutyPct, extraLossW;
        uint8_t mode; // 0 off, 1 shadow
    };
    MpcReport getMpcReport() const { return {reportWater, reportDuty, reportLoss, reportMode}; }
    // Why the safety layer stopped the heater (HeaterSafety.h), None while it hasn't.
    HeaterSafety::Reason getSafetyReason() const { return safety.reason(); }

  private:
    void setupPid();
    void setupAutotune(int testTimeSec, int windowSize, int heaterWattage);
    void loopPid();
    void loopAutotune();
    float softPwm(uint32_t windowSize);
    void requestOutput(bool on);
    void writeOutput(bool on);
    void plot(float optimumOutput, float outputScale, uint8_t everyNth);
    float calculateDisturbanceFeedforwardGain();
    float calculateSafetyScaling(float tempError);
    void updateLagCompensation();
    TemperatureSensor *sensor;
    uint8_t heaterPin;
    xTaskHandle taskHandle;
    std::unique_ptr<SimplePID> simplePid;
    std::unique_ptr<Autotune> autotuner;

    heater_error_callback_t error_callback;
    pid_result_callback_t pid_callback;
    heater_autotune_fail_callback_t autotune_fail_callback;
    HeaterCoordinator *coordinator = nullptr;

    float temperature = 0.0f;        // measured (what safety checks and telemetry use)
    float controlTemperature = 0.0f; // PID input: measured + predictor correction
    float output = 0.0f;
    float setpoint = 0.0f;
    std::atomic<bool> held{false};
    bool wasHeld = false;
    void loopHold();
    int plotCount = 0;

    unsigned long windowStartTime = 0;

    // Autotune variables
    std::atomic<bool> autotuning{false};
    // Stashed at autotune-start (BLE field 3) so loopAutotune can derive
    // combinedKff = 1000 / wattage on completion. 0 ⇒ caller didn't supply
    // wattage (older display firmware) ⇒ skip combinedKff derivation.
    int autotuneHeaterWattage = 0;

    // Thermal feedforward variables
    float *pumpFlowRate = nullptr;
    int *valveStatus = nullptr;
    float lastSafetyFactor = 1.0f; // For smooth safety scaling transitions
    float incomingWaterTemp = 23.0f;
    float heaterEfficiency = 0.95f; // 95% efficiency (immersion heater)
    float heatLossWatts = 5.0f;     // 5W heat loss (well-insulated boiler)
    float combinedKff = 0.0f;       // Combined feedforward gain (output units per watt) - disabled by default

    // Lag compensation state (written from the comms task, read on the heater task)
    std::mutex lagMutex;
    HeatBalancePredictor predictor;
    // The group head's uptake after a cold start, counted by the predictor as a loss once the setpoint has been reached
    // (GroupHeadEstimate.h). Runs in Standby too, so a warm-up knows how cold the brass is.
    GroupHeadEstimate groupHead;
    bool setpointReached = false;
    uint32_t lastGroupMs = 0;
    void updateGroupHead(uint32_t now);
    HeaterSafety safety;
    bool safetyReported = false;
    void checkSafety(bool flowing);
    bool integralZoneActive = false;
    uint32_t integralHoldTailMs = 0;
    float boostMarginC = 0.0f;                              // heat-up boost stop margin (°C), 0 = HeatUpBoost::BELOW_C
    float integralZoneC = 0.0f, warmupIntegralZoneC = 0.0f; // normal and warm-up integral zones (°C)
    bool groupAfterBoost = false;                           // count the group head from the boost's end
    bool boostedOnce = false, boostEnded = false;           // this warm-up: the boost has run / has run and stopped
    // Warm-up integral zone: what it let into the integral outside integralZoneC (°C·s), and the share of that taken back
    // when the setpoint is first reached. Learned on the climb, it otherwise holds the boiler ~0.5-0.9 °C over for minutes
    // (2026-12-13 cold start); the simulator settles on arrival with 0.4-0.6 taken back, and sags with all of it.
    static constexpr float WARMUP_INTEGRAL_TAKE_BACK = 0.5f;
    bool warmingUp = false;
    float warmupWideIntegral = 0.0f;
    uint32_t lastFlowMs = 0;
    bool flowSeen = false;
    uint32_t lastFlushMs = 0; // flow above HeatUpBoost::FLUSH_FLOW (a flush or shot, not steam pump assist)
    bool flushSeen = false;
    uint32_t lastPredictorMs = 0;
    bool predictorPrimed = false;

    // Thermal model constants
    static constexpr float WATER_DENSITY = 1.0f;        // g/ml
    static constexpr float WATER_SPECIFIC_HEAT = 4.18f; // J/(g·°C)

    bool tickMpc(bool heaterOn); // once a second; true when it ran
    bool mpcInControl() const;   // brew_control 2, not fallen back, brew setpoint
    // The estimator runs in Standby too, so a warm-up starts knowing how far the group head has cooled.
    // brew_control: 0 off, 1 shadow (the PID heats, the MPC computes and reports), 2 the MPC heats (through the same
    // safety layer), with the PID taking over for steam and, until the next Standby, if the MPC falls back.
    static constexpr float MPC_MAX_SETPOINT_C = 110.0f; // above: steam, the MPC plans nothing
    static constexpr float MPC_DISAGREE_C = 3.0f;       // reading vs the model's expectation...
    static constexpr int MPC_DISAGREE_S = 30;           // ...for this long: back to the PID until the next Standby
    float mpcDuty = 0.0f;
    bool mpcFellBack = false;
    int mpcDisagreeS = 0;
    static constexpr float MPC_STEAM_LEARN_HOLD_S = 120.0f; // loss learning held this long after steam
    std::atomic<uint8_t> brewControl{0};
    float mpcSmoothing = 0.0f;
    std::unique_ptr<mpc::BrewMpcEstimator> mpcEstimator;
    std::unique_ptr<mpc::BrewMpcController> mpcController;
    unsigned long lastMpcMs = 0;
    volatile float reportWater = 0.0f, reportDuty = 0.0f, reportLoss = 0.0f;
    volatile uint8_t reportMode = 0;

    const char *LOG_TAG = "Heater";
    static void loopTask(void *arg);

    friend class HeaterCoordinator;
};

#endif // HEATER_H
