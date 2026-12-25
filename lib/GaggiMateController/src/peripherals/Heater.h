#ifndef HEATER_H
#define HEATER_H
#include "Autotune/Autotune.h"
#include "Max31855Thermocouple.h"
#include "TemperatureSensor.h"
#include "mpc/BrewMpcController.h"
#include <SimplePID/SimplePID.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <memory>

constexpr float MAX_AUTOTUNE_TEMP = 125.0f;
constexpr float TUNER_OUTPUT_SPAN = 1000.0f;

using heater_error_callback_t = std::function<void()>;
using heater_autotune_fail_callback_t = std::function<void()>;
// Kff = combinedKff = output units per watt (disturbance feedforward), derived
// in Heater::loopAutotune as 1000 / heaterWattage when wattage > 0; 0 when the
// caller didn't supply a wattage.
using pid_result_callback_t = std::function<void(float Kp, float Ki, float Kd, float Kff)>;

class HeaterCoordinator;

class Heater {
  public:
    Heater(TemperatureSensor *sensor, uint8_t heaterPin, const heater_error_callback_t &error_callback,
           const pid_result_callback_t &pid_callback, const heater_autotune_fail_callback_t &autotune_fail_callback = nullptr);
    void setup();
    void loop();

    void setSetpoint(float setpoint);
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

    // Model-predictive brew control (HeaterSettings.brew_control): 0 = PID, 1 = shadow (PID controls, the MPC computes
    // and reports), 2 = MPC. The built-in Silvia model (mpc::BREW_MODEL_SILVIA).
    void setBrewControl(uint32_t mode, float smoothing);
    struct MpcReport {
        float waterC, dutyPct, extraLossW;
        uint8_t mode; // 0 PID (MPC off), 1 PID (shadow), 2 MPC, 3 PID after the MPC fell back
    };
    MpcReport getMpcReport() const { return {reportWater, reportDuty, reportLoss, reportMode}; }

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
    bool tickMpc(bool heaterOn); // once a second; true when it ran
    TemperatureSensor *sensor;
    uint8_t heaterPin;
    xTaskHandle taskHandle;
    std::unique_ptr<SimplePID> simplePid;
    std::unique_ptr<Autotune> autotuner;

    heater_error_callback_t error_callback;
    pid_result_callback_t pid_callback;
    heater_autotune_fail_callback_t autotune_fail_callback;
    HeaterCoordinator *coordinator = nullptr;

    float temperature = 0.0f;
    float output = 0.0f;
    float setpoint = 0.0f;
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

    // Thermal model constants
    static constexpr float WATER_DENSITY = 1.0f;        // g/ml
    static constexpr float WATER_SPECIFIC_HEAT = 4.18f; // J/(g·°C)

    // Model-predictive control. The estimator runs whenever it's enabled, in Standby too, so a warm-up starts knowing how
    // far the group head has cooled.
    static constexpr float MPC_MAX_SETPOINT_C = 110.0f;     // above: steam, on the PID
    static constexpr float MPC_STEAM_LEARN_HOLD_S = 120.0f; // loss learning held this long after steam
    static constexpr float MPC_DISAGREE_C = 3.0f;           // reading vs the model's expectation...
    static constexpr int MPC_DISAGREE_S = 30;               // ...for this long: back to the PID until the next Standby
    std::atomic<uint8_t> brewControl{0};
    float mpcSmoothing = 0.0f;
    std::unique_ptr<mpc::BrewMpcEstimator> mpcEstimator;
    std::unique_ptr<mpc::BrewMpcController> mpcController;
    unsigned long lastMpcMs = 0;
    float mpcDuty = 0.0f;
    bool mpcFellBack = false;
    int mpcDisagreeS = 0;
    volatile float reportWater = 0.0f, reportDuty = 0.0f, reportLoss = 0.0f;
    volatile uint8_t reportMode = 0;

    const char *LOG_TAG = "Heater";
    static void loopTask(void *arg);

    friend class HeaterCoordinator;
};

#endif // HEATER_H
