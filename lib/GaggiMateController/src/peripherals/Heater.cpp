#include "Heater.h"
#include "HeatUpBoost.h"
#include "HeaterCoordinator.h"
#include "LagCompensationLimits.h"
#include <Arduino.h>
#include <algorithm>
#include <cmath>

Heater::Heater(TemperatureSensor *sensor, uint8_t heaterPin, const heater_error_callback_t &error_callback,
               const pid_result_callback_t &pid_callback, const heater_autotune_fail_callback_t &autotune_fail_callback)
    : sensor(sensor), heaterPin(heaterPin), taskHandle(nullptr), error_callback(error_callback), pid_callback(pid_callback),
      autotune_fail_callback(autotune_fail_callback) {

    simplePid = std::make_unique<SimplePID>(&output, &controlTemperature, &setpoint);
    simplePid->setDerivativeInput(&temperature); // D damps the measured temperature, P/I act on the prediction
    autotuner = std::make_unique<Autotune>();
}

void Heater::setup() {
    pinMode(heaterPin, OUTPUT);
    setupPid();
    // * 8 (was * 4): headroom for the MPC shadow's rollouts.
    xTaskCreate(loopTask, "Heater::loop", configMINIMAL_STACK_SIZE * 8, this, 1, &taskHandle);
}

void Heater::setupPid() {
    simplePid->setSamplingFrequency(TUNER_OUTPUT_SPAN / 1000.0f);
    simplePid->setCtrlOutputLimits(0.0f, TUNER_OUTPUT_SPAN);
    simplePid->activateSetPointFilter(false);
    simplePid->activateFeedForward(false);
    simplePid->reset();
}

void Heater::setupAutotune(int testTimeSec, int windowSize, int heaterWattage) {
    // SIMC rebuild: first BLE arg = test-duration seconds (see Autotune.h),
    // not legacy phase-margin aggressiveness. Slope threshold + confirmation
    // count owned by Autotune.h defaults (0.1 °C/s, 5 confirms) — quantisation
    // resilience. Wattage stashed for loopAutotune → combinedKff = 1000 / W.
    autotuner->setWindowsize(windowSize > 0 ? windowSize : 6);
    autotuner->setTimeOut(static_cast<float>(testTimeSec > 0 ? testTimeSec : 120));
    autotuneHeaterWattage = heaterWattage > 0 ? heaterWattage : 0;
    autotuner->reset();
}

void Heater::loop() {
    if (!sensor->isErrorState() && autotuning) {
        loopAutotune();
        return;
    }

    if (sensor->isErrorState() || setpoint <= 0.0f) {
        simplePid->setMode(SimplePID::Control::manual);
        requestOutput(false);
        output = 0.0f; // the PID no longer writes it: left alone, the next wake-up and the display see the old duty
        temperature = sensor->read();
        controlTemperature = temperature;
        std::lock_guard<std::mutex> lock(lagMutex);
        predictor.reset(); // heat in flight is no longer tracked while off; start clean on re-enable
        predictorPrimed = false;
        setpointReached = false; // the next warm-up starts afresh
        boostedOnce = boostEnded = false;
        warmupWideIntegral = 0.0f;
        if (!sensor->isErrorState()) {
            updateGroupHead(millis()); // keeps cooling with the boiler, so a warm-up knows how cold the brass is
            tickMpc(false);
        }
        return;
    }
    simplePid->setMode(SimplePID::Control::automatic);

    if (held) {
        loopHold();
        return;
    }
    if (wasHeld) {
        wasHeld = false;
        simplePid->resyncDerivative(); // the reading moved during the hold: that's no rate to brake on
    }
    loopPid();
}

// Heater off with everything else kept. As with a setpoint of 0 the predictor starts clean afterwards, but the integral
// keeps the holding power (without it a flush to target sat 0.5 °C under for ~3 min while it built back up), and the
// flush still counts as water for the boost and the integral hold.
void Heater::loopHold() {
    wasHeld = true;
    requestOutput(false);
    output = 0.0f;
    temperature = sensor->read();
    controlTemperature = temperature;
    const uint32_t now = millis();
    const float flow = pumpFlowRate != nullptr ? *pumpFlowRate : 0.0f;
    std::lock_guard<std::mutex> lock(lagMutex);
    if (flow > 0.01f) {
        lastFlowMs = now;
        flowSeen = true;
    }
    if (flow > HeatUpBoost::FLUSH_FLOW) {
        lastFlushMs = now;
        flushSeen = true;
    }
    predictor.reset();
    predictorPrimed = false;
    updateGroupHead(now);
    tickMpc(true); // heater held off: the shadow sees duty 0 and keeps planning
}

void Heater::setSetpoint(float setpoint) {
    if (setpoint >= this->setpoint + 3.0f) {
        std::lock_guard<std::mutex> lock(lagMutex);
        setpointReached = false; // a jump up (steam) is a warm-up of its own
        boostedOnce = boostEnded = false;
        warmupWideIntegral = 0.0f;
    }
    if (this->setpoint != setpoint) {
        this->setpoint = setpoint;
        ESP_LOGV(LOG_TAG, "Set setpoint %f°C", setpoint);
    }
}

void Heater::setTunings(float Kp, float Ki, float Kd) {
    if (simplePid->getKp() != Kp || simplePid->getKi() != Ki || simplePid->getKd() != Kd) {
        simplePid->setControllerPIDGains(Kp, Ki, Kd, 0.0f);
        simplePid->reset();
        ESP_LOGV(LOG_TAG, "Set tunings to Kp: %f, Ki: %f, Kd: %f", Kp, Ki, Kd);
    }
}

void Heater::stop() {
    autotuning = false;
    held = false;
    setSetpoint(0.0f);
    requestOutput(false); // cut the relay now instead of on the heater task's next tick
}

void Heater::setThermalFeedforward(float *pumpFlowPtr, float incomingWaterTemp, int *valveStatusPtr) {
    pumpFlowRate = pumpFlowPtr;
    valveStatus = valveStatusPtr;
    this->incomingWaterTemp = incomingWaterTemp;

    ESP_LOGI(LOG_TAG, "Thermal feedforward setup - incoming water temp: %.1f°C, valve tracking: %s", incomingWaterTemp,
             valveStatusPtr ? "enabled" : "disabled");
    ESP_LOGI(LOG_TAG, "Feedforward will be %s based on Kff value (currently %.3f)", combinedKff > 0.0f ? "ENABLED" : "DISABLED",
             combinedKff);
}

void Heater::setFeedforwardScale(float combinedKff) {
    this->combinedKff = combinedKff;
    ESP_LOGI(LOG_TAG, "Combined feedforward gain (Kff) set to: %.3f output units per watt", combinedKff);
}

void Heater::setLagCompensation(float derivativeFilterS, float integralZoneC, float sensorDeadTimeS, float modelHeaterW,
                                float modelHeatRate, float modelLossW, float inletTempC, float waterDeadTimeS, float valveDumpMl,
                                float noRiseBrewS, float noRiseSteamS, float groupHeatCapacity, float groupCoupling,
                                float integralHoldS, float boostMarginC, float warmupIntegralZoneC, bool groupAfterBoost) {
    std::lock_guard<std::mutex> lock(lagMutex);
    simplePid->setDerivativeFilterTime(derivativeFilterS);
    simplePid->setIntegralZone(integralZoneC);
    integralZoneActive = integralZoneC > 0.0f;
    integralHoldTailMs = static_cast<uint32_t>(lag_limits::integralHoldTailMs(integralHoldS, sensorDeadTimeS));
    this->boostMarginC = boostMarginC;
    this->integralZoneC = integralZoneC;
    this->warmupIntegralZoneC = warmupIntegralZoneC;
    this->groupAfterBoost = groupAfterBoost;
    if (!integralZoneActive)
        simplePid->setIntegralHold(false);
    // The water a flush or shot draws in replaces boiler water; at 40 °C instead of the assumed 23 °C it takes ~30 %
    // less heat per ml, so a fixed guess makes the predictor (and the thermal feedforward) over-heat after a flush.
    incomingWaterTemp = inletTempC > 0.0f ? inletTempC : 23.0f;
    predictor.configure(modelHeaterW, modelHeatRate, sensorDeadTimeS, incomingWaterTemp, waterDeadTimeS);
    predictor.seedLoss(modelLossW);
    predictor.setValveDump(valveDumpMl);
    safety.setNoRiseLimits(noRiseBrewS, noRiseSteamS);
    groupHead.configure(groupHeatCapacity, groupCoupling,
                        predictor.getLossWatts() / HeatBalancePredictor::LOSS_REFERENCE_DELTA_C);
    ESP_LOGI(LOG_TAG,
             "Lag compensation: D filter %.1fs, I zone %.2f°C (pause %.1fs after flow), dead time %.1fs, predictor %s (%.0fW, "
             "%.3f°C/s, water %.1fs), inlet %.1f°C",
             derivativeFilterS, integralZoneC, integralHoldTailMs / 1000.0f, sensorDeadTimeS,
             predictor.isEnabled() ? "on" : "off", modelHeaterW, modelHeatRate, predictor.getWaterDeadTime(), incomingWaterTemp);
}

// Advances the group head estimate to now (call with lagMutex held). Its loss to the room is the predictor's learned
// standing loss, so a machine needs only the group head's heat capacity and coupling.
void Heater::updateGroupHead(uint32_t now) {
    if (!groupHead.isEnabled()) {
        lastGroupMs = now;
        return;
    }
    if (lastGroupMs == 0) {
        lastGroupMs = now;
        groupHead.update(0.001f, temperature); // starts at the boiler's temperature
        return;
    }
    const float dt = static_cast<float>(now - lastGroupMs) / 1000.0f;
    if (dt < 1.0f)
        return;
    lastGroupMs = now;
    groupHead.setLossPerK(predictor.getLossWatts() / HeatBalancePredictor::LOSS_REFERENCE_DELTA_C);
    groupHead.update(std::min(dt, 10.0f), temperature);
}

float Heater::getLearnedLossWatts() {
    std::lock_guard<std::mutex> lock(lagMutex);
    return predictor.isEnabled() ? predictor.getLossWatts() : 0.0f;
}

void Heater::updateLagCompensation() {
    const uint32_t now = millis();
    const float flow = pumpFlowRate != nullptr ? *pumpFlowRate : 0.0f;
    const bool flowing = flow > 0.01f;

    std::lock_guard<std::mutex> lock(lagMutex);
    if (flowing) {
        lastFlowMs = now;
        flowSeen = true;
    }
    if (flow > HeatUpBoost::FLUSH_FLOW) {
        lastFlushMs = now;
        flushSeen = true;
    }
    if (integralZoneActive) {
        // Pause the integral while fresh water flows and until its effect has reached the sensor: the error in
        // that window is the (stale) flush, not a steady-state offset the integral should learn.
        simplePid->setIntegralHold(flowing || (flowSeen && now - lastFlowMs < integralHoldTailMs));
        // Until a brew setpoint is first reached, optionally a wider zone: a warm-up that stops short (the boost ended
        // early, the cold group head soaking up heat) is otherwise left to P alone and stalls a few degrees under.
        warmingUp = warmupIntegralZoneC > 0.0f && !setpointReached && setpoint < HeatUpBoost::STEAM_SETPOINT_C;
        simplePid->setIntegralZone(warmingUp ? warmupIntegralZoneC : integralZoneC);
    } else {
        warmingUp = false;
    }

    if (!predictor.isEnabled()) {
        controlTemperature = temperature;
        predictorPrimed = false; // switched back on later: time its first step from then, not from before
        return;
    }
    if (!predictorPrimed) {
        predictorPrimed = true;
        lastPredictorMs = now;
    } else if (now - lastPredictorMs >= static_cast<uint32_t>(TUNER_OUTPUT_SPAN)) {
        // One step per PWM window; `output` is the duty that was applied over it.
        const float dt = static_cast<float>(now - lastPredictorMs) / 1000.0f;
        lastPredictorMs = now;
        // After a cold start the group head keeps soaking up heat for minutes. Counted only once the setpoint has been
        // reached: during the climb it would make the predictor discount heat in flight, and the boost overshoot.
        if (!setpointReached && temperature >= setpoint - 0.5f) {
            setpointReached = true;
            // Take back part of what the wider warm-up zone added (Heater.h).
            simplePid->offsetIntegralState(-WARMUP_INTEGRAL_TAKE_BACK * warmupWideIntegral);
            warmupWideIntegral = 0.0f;
        }
        updateGroupHead(now);
        // Optionally from the end of the heat-up boost (brew setpoints): with a larger boost margin the boiler can stop
        // short of the setpoint, and the group head's uptake would then never be counted (2026-12-10/11 cold starts).
        const bool countGroup = setpointReached || (groupAfterBoost && boostEnded && setpoint < HeatUpBoost::STEAM_SETPOINT_C);
        predictor.setExtraLossWatts(countGroup ? groupHead.getUptakeWatts() : 0.0f);
        // No valve state known: count the water as through the valve, as before.
        const bool throughValve = valveStatus == nullptr || *valveStatus != 0;
        predictor.update(dt, output / TUNER_OUTPUT_SPAN, flowing ? flow : 0.0f, temperature, setpoint, throughValve);
    }
    controlTemperature = temperature + predictor.getCorrection();
}

void Heater::autotune(int testTimeSec, int windowSize, int heaterWattage) {
    setupAutotune(testTimeSec, windowSize, heaterWattage);
    autotuning = true;
}

void Heater::loopPid() {
    softPwm(TUNER_OUTPUT_SPAN);
    temperature = sensor->read();
    updateLagCompensation();

    // Calculate and set disturbance feedforward BEFORE PID update
    // Only apply thermal feedforward when Kf>0, valve is open, and water is flowing
    if (combinedKff > 0.0f && pumpFlowRate && *pumpFlowRate > 0.01f && valveStatus && *valveStatus != 0) {
        float currentFlowRate = *pumpFlowRate; // Use raw flow rate for fast response
        float disturbanceGain = calculateDisturbanceFeedforwardGain();

        // Apply smoothed temperature-based safety scaling
        float tempError = temperature - setpoint;
        float rawSafetyFactor = calculateSafetyScaling(tempError);

        // Smooth safety factor transitions to reduce oscillations
        const float safetyAlpha = 0.85f; // Faster response for quicker feedforward
        float safetyFactor = safetyAlpha * rawSafetyFactor + (1.0f - safetyAlpha) * lastSafetyFactor;
        lastSafetyFactor = safetyFactor;

        disturbanceGain *= safetyFactor;

        // Set the disturbance feedforward in SimplePID
        simplePid->setDisturbanceFeedforward(currentFlowRate, disturbanceGain);

    } else {
        simplePid->setDisturbanceFeedforward(0.0f, 0.0f);
    }

    // MPC in control (brew_control 2): it sets the heater once a second; the safety layer still checks every output.
    // The PID is held reset meanwhile so it takes over cleanly (steam, fallback).
    if (mpcInControl()) {
        if (tickMpc(true) && mpcInControl()) {
            output = mpcDuty * TUNER_OUTPUT_SPAN;
            checkSafety(pumpFlowRate != nullptr && *pumpFlowRate > 0.01f);
            plot(output, 1.0f, 1);
        }
        simplePid->reset();
        return;
    }

    // Now run PID with proper feedforward integrated
    const float integralBefore = simplePid->getIntegralState();
    bool pidUpdated = simplePid->update();
    if (pidUpdated) {
        // Far below the setpoint with no water about: full power (HeatUpBoost.h).
        std::lock_guard<std::mutex> lock(lagMutex);
        if (warmingUp && std::fabs(setpoint - controlTemperature) >= integralZoneC)
            warmupWideIntegral += simplePid->getIntegralState() - integralBefore;
        if (HeatUpBoost::active(predictor.isEnabled(), setpoint, controlTemperature, flushSeen, millis() - lastFlushMs,
                                boostMarginC)) {
            output = TUNER_OUTPUT_SPAN;
            boostedOnce = true;
        } else if (boostedOnce) {
            boostEnded = true;
        }
    }

    if (pidUpdated) {
        checkSafety(pumpFlowRate != nullptr && *pumpFlowRate > 0.01f);
        plot(output, 1.0f, 1);
    }
    tickMpc(true);
}

void Heater::loopAutotune() {
    simplePid->setMode(SimplePID::Control::manual);
    autotuner->reset();
    long microseconds;
    long loopInterval = (static_cast<long>(TUNER_OUTPUT_SPAN) - 1L) * 1000L;
    while (autotuning && !autotuner->isFinished()) {
        microseconds = micros();
        // Re-check sensor every iteration. Heater::loop entry gate sampled
        // once — mid-test fault would leave relay stuck at full power for
        // rest of window. Max31855Thermocouple::read() returns 0 on fault;
        // neither overtemp guard nor autotuner state machine detects it.
        if (sensor->isErrorState()) {
            output = 0.0f;
            autotuning = false;
            softPwm(TUNER_OUTPUT_SPAN);
            ESP_LOGE(LOG_TAG, "Autotune aborted: sensor fault mid-test");
            if (error_callback) {
                error_callback();
            }
            return;
        }
        temperature = sensor->read();
        output = 0.0f;
        if (autotuner->maxPowerOn) {
            output = TUNER_OUTPUT_SPAN;
        }
        checkSafety(false);
        ESP_LOGI(LOG_TAG, "Autotuner Cycle: Temperature=%.2f", temperature);
        autotuner->update(temperature, millis() / 1000.0f);
        // Stop before the coast carries the boiler past the limit, rather than at the limit: end the run like a timeout
        // (gains kept, no error state) instead of a runaway stop.
        if (autotuner->maxPowerOn && autotuner->predictedCoast(temperature) >= MAX_AUTOTUNE_TEMP) {
            output = 0.0f;
            autotuning = false;
            softPwm(TUNER_OUTPUT_SPAN);
            ESP_LOGW(LOG_TAG, "Autotune stopped at %.1f°C: would coast to %.1f°C, past %.1f°C; gains kept", temperature,
                     autotuner->predictedCoast(temperature), MAX_AUTOTUNE_TEMP);
            if (autotune_fail_callback)
                autotune_fail_callback();
            return;
        }
        while (autotuning && micros() - microseconds < loopInterval) {
            softPwm(TUNER_OUTPUT_SPAN);
            vTaskDelay(1 / portTICK_PERIOD_MS);
        }
        if (temperature > MAX_AUTOTUNE_TEMP) {
            output = 0.0f;
            autotuning = false;
            softPwm(TUNER_OUTPUT_SPAN);
            // Overtemp abort. Preserve NVS gains — skip pid_callback. Surface
            // as runaway so display drops machine into standby.
            ESP_LOGE(LOG_TAG, "Autotune aborted: temperature %.1f°C exceeds %.1f°C", temperature, MAX_AUTOTUNE_TEMP);
            if (error_callback) {
                error_callback();
            }
            return;
        }
    }
    output = 0.0f;
    softPwm(TUNER_OUTPUT_SPAN);
    if (!autotuning.exchange(false)) {
        ESP_LOGW(LOG_TAG, "Autotune aborted by safety stop");
        return;
    }

    if (autotuner->isTimedOut()) {
        // Reaction/inflection never detected in window. Keep NVS PID — never
        // call pid_callback with zeros (#672 crash). Use dedicated
        // autotune-fail callback (→ ERROR_CODE_AUTOTUNE_TIMEOUT) so display
        // doesn't mistake it for runaway + force pump/valve off.
        // getTimeOut() = configured window. getSystemDelay() only set on
        // success path — reads 0 here.
        ESP_LOGW(LOG_TAG, "Autotune timed out (no inflection within %.1f s) — gains preserved", autotuner->getTimeOut());
        if (autotune_fail_callback) {
            autotune_fail_callback();
        }
        return;
    }

    // Disturbance feedforward (output units per watt of heat loss). With
    // TUNER_OUTPUT_SPAN=1000 and a known heater wattage, "1 watt of
    // compensation maps to (1000 / wattage) PWM duty units". 0 when wattage
    // wasn't supplied — preserves prior no-disturbance-FF behaviour.
    // Variable name avoids shadowing the Heater member combinedKff (Sonar
    // cpp:S1117).
    const float kffFromWattage = autotuneHeaterWattage > 0 ? TUNER_OUTPUT_SPAN / static_cast<float>(autotuneHeaterWattage) : 0.0f;

    // The display saves the identified model and offers the gains; it sends them back only if the user applies them, so
    // hand-tuned gains survive a run that was only meant to measure the boiler.
    pid_callback(autotuner->getKp() * 1000.0f, autotuner->getKi() * 1000.0f, autotuner->getKd() * 1000.0f, kffFromWattage,
                 autotuner->getSystemGain(), autotuner->getSystemDelay(), static_cast<float>(autotuneHeaterWattage));

    ESP_LOGI(LOG_TAG, "Autotuning finished: Kp=%.4f, Ki=%.4f, Kd=%.4f, Kff=%.4f", autotuner->getKp() * 1000.0f,
             autotuner->getKi() * 1000.0f, autotuner->getKd() * 1000.0f, kffFromWattage);
    // Setpoint-FF (SIMC's 1/k') logged for diagnostics — currently unrouted
    // (SimplePID gainFF stays 0); useful for sanity-checking the identifier
    // without affecting the runtime FF path that uses kffFromWattage above.
    ESP_LOGI(LOG_TAG, "SIMC params: L=%.2fs k'=%.4f°C/s tau2=%.2fs fc=%.4fHz wattage=%dW setpoint_FF=%.2f",
             autotuner->getSystemDelay(), autotuner->getSystemGain(), autotuner->getSystemTau2(), autotuner->getCrossoverFreq(),
             autotuneHeaterWattage, autotuner->getKff() * 1000.0f);
}

float Heater::softPwm(uint32_t windowSize) {
    // software PWM timer
    unsigned long msNow = millis();
    if (msNow - windowStartTime >= windowSize) {
        windowStartTime = msNow;
    }
    float optimumOutput = output;

    requestOutput(static_cast<unsigned long>(optimumOutput) > (msNow - windowStartTime));
    return optimumOutput;
}

void Heater::requestOutput(bool on) {
    if (coordinator != nullptr)
        coordinator->request(this, on);
    else
        writeOutput(on);
}

// The only place the heater pin is driven: the safety layer has the last word.
void Heater::writeOutput(bool on) { digitalWrite(heaterPin, on && safety.permits() ? HIGH : LOW); }

void Heater::checkSafety(bool flowing) {
    if (safety.observe(millis(), temperature, output / TUNER_OUTPUT_SPAN, flowing, setpoint, sensor->isErrorState()))
        return;
    output = 0.0f;
    writeOutput(false);
    if (!safetyReported) {
        safetyReported = true;
        ESP_LOGE(LOG_TAG, "Heater safety stop: %s", HeaterSafety::describe(safety.reason()));
        if (error_callback)
            error_callback();
    }
}

void Heater::plot(float optimumOutput, float outputScale, uint8_t everyNth) {
    if (plotCount >= everyNth) {
        plotCount = 1;
        ESP_LOGI(LOG_TAG, "PID Plot: output=%.2f, input=%.2f, setpoint=%.2f", optimumOutput * outputScale, temperature, setpoint);
    } else
        plotCount++;
}

float Heater::calculateDisturbanceFeedforwardGain() {
    if (combinedKff <= 0.0f || !pumpFlowRate || *pumpFlowRate <= 0.01f) {
        return 0.0f;
    }

    float currentFlowRate = *pumpFlowRate; // Use raw flow rate for fast response

    // Calculate temperature difference (target - incoming water temperature)
    float tempDelta = setpoint - incomingWaterTemp;
    if (tempDelta <= 0.0f)
        return 0.0f;

    // Calculate thermal power needed per ml/s of flow (Watts per ml/s)
    float powerPerFlowRate = WATER_DENSITY * WATER_SPECIFIC_HEAT * tempDelta + (heatLossWatts / currentFlowRate);
    powerPerFlowRate /= heaterEfficiency;

    // Apply combined Kff directly (output units per watt)
    float gainPerFlowRate = powerPerFlowRate * combinedKff;

    return gainPerFlowRate;
}

float Heater::calculateSafetyScaling(float tempError) {
    // tempError = temperature - setpoint
    // Use smoother, less aggressive safety scaling to reduce oscillations
    if (tempError > 1.0f) {
        return 0.0f; // No FF if more than 1.0°C above setpoint
    } else if (tempError >= 0.0f) {
        // Gradual reduction: 100% at 0°C error, 70% at +1.0°C error
        return 0.7f + 0.3f * (1.0f - tempError / 1.0f);
    } else if (tempError > -1.0f) {
        // Scale from 70% to 100% as temperature drops below setpoint
        return 0.7f + 0.3f * std::abs(tempError) / 1.0f;
    } else {
        return 1.0f; // Full FF when more than 1.0°C below setpoint
    }
}

void Heater::loopTask(void *arg) {
    TickType_t lastWake = xTaskGetTickCount();
    auto *heater = static_cast<Heater *>(arg);
    while (true) {
        heater->loop();
        xTaskDelayUntil(&lastWake, pdMS_TO_TICKS(10));
    }
}

void Heater::setBrewControl(uint32_t mode, float smoothing) {
    brewControl = static_cast<uint8_t>(mode <= 2 ? mode : 0);
    mpcSmoothing = smoothing;
}

bool Heater::mpcInControl() const {
    return brewControl.load() == 2 && !mpcFellBack && mpcEstimator && mpcController && setpoint < MPC_MAX_SETPOINT_C;
}

// MPC shadow: once a second, the estimator takes the reading and the duty this heater applied over the second just
// ended, and the controller plans what it would do. Reported only; `output` is never touched.
bool Heater::tickMpc(bool heaterOn) {
    if (brewControl.load() == 0) {
        reportMode = 0;
        return false;
    }
    const unsigned long now = millis();
    if (mpcEstimator && now - lastMpcMs < 1000UL)
        return false;
    if (!mpcEstimator) {
        mpcEstimator = std::make_unique<mpc::BrewMpcEstimator>(mpc::BREW_MODEL_SILVIA);
        mpcController = std::make_unique<mpc::BrewMpcController>();
        mpcEstimator->reset(temperature, temperature < 60.0f);
        lastMpcMs = now;
        return false;
    }
    lastMpcMs = now;
    if (mpcSmoothing > 0.0f)
        mpcController->smoothing = mpcSmoothing;
    const float applied = heaterOn ? output / TUNER_OUTPUT_SPAN : 0.0f;
    const float flow = pumpFlowRate != nullptr && *pumpFlowRate > mpc::BrewMpcEstimator::MIN_FLOW_ML_S ? *pumpFlowRate : 0.0f;
    // Steaming draws heat the model doesn't have (the steam itself): keep it out of the learned loss, and for
    // MPC_STEAM_LEARN_HOLD_S after, while the boiler comes back down to brew temperature.
    if (setpoint >= MPC_MAX_SETPOINT_C)
        mpcEstimator->pauseLearning(MPC_STEAM_LEARN_HOLD_S);
    mpcEstimator->setDraw(incomingWaterTemp, mpc::SHOT_DRAW_SCALE); // the display's tank estimate, sent as it changes
    mpcEstimator->update(temperature, applied, flow);
    const uint8_t mode = brewControl.load();
    mpcDisagreeS = std::fabs(mpcEstimator->innovation()) > MPC_DISAGREE_C ? mpcDisagreeS + 1 : 0;
    if (mode == 2 && !mpcFellBack && mpcDisagreeS >= MPC_DISAGREE_S) {
        mpcFellBack = true;
        simplePid->reset();
        ESP_LOGW(LOG_TAG, "MPC: reading and model disagree by %.1f °C for %d s, back to the PID until Standby",
                 mpcEstimator->innovation(), mpcDisagreeS);
    }
    if (!heaterOn) {
        // Standby: the next warm-up starts afresh (and gives the MPC control again after a fallback).
        mpcFellBack = false;
        mpcDisagreeS = 0;
        mpcController->reset(0.0f);
        mpcDuty = 0.0f;
    } else if (setpoint < MPC_MAX_SETPOINT_C) {
        mpcDuty = mpcController->updateHeldFlow(*mpcEstimator, setpoint, flow);
    } else {
        mpcDuty = 0.0f;
        mpcController->reset(applied);
    }
    reportWater = mpcEstimator->controlledC();
    reportDuty = mpcDuty * 100.0f;
    reportLoss = mpcEstimator->extraLossW();
    reportMode = mode == 1 ? 1 : (mpcFellBack || setpoint >= MPC_MAX_SETPOINT_C ? 3 : 2);
    return true;
}
