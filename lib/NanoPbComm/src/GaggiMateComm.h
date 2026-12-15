#ifndef GAGGIMATE_COMM_H
#define GAGGIMATE_COMM_H

#include "LedEffect.h"
#include <cstdint>

// Public protocol vocabulary shared by GaggiMateClient and GaggiMateServer; firmware never sees the nanopb structs.

// Pump control mode. Integer values match gaggimate_PumpMode in the schema.
enum class PumpControlMode : uint8_t {
    Power = 0,    // drive at a fixed power percentage
    Pressure = 1, // target a pressure, flow is the limit
    Flow = 2,     // target a flow, pressure is the limit
};

// Boiler control mode. Integer values match gaggimate_BoilerMode in the schema.
enum class BoilerControlMode : uint8_t {
    Temperature = 0, // setpoint is a target temperature in degC
    Pressure = 1,    // setpoint is a target pressure in bar
};

// Brew-boiler lag compensation carried in HeaterSettings; every field 0 = off (legacy loop).
struct HeaterLagCompensation {
    float derivativeFilterS = 0.0f;   // low-pass time constant on the D term (s)
    float integralZone = 0.0f;        // integrate only while |error| < this (degC); also pauses I during water flow
    float sensorDeadTimeS = 0.0f;     // heater-to-sensor dead time (s): length of the post-flow I pause, predictor delay
    float modelHeaterW = 0.0f;        // heat-balance predictor: heater power (W)
    float modelHeatRate = 0.0f;       // heat-balance predictor: full-power heat-up rate (degC/s)
    float modelLossW = 0.0f;          // heat-balance predictor: saved standing loss to start from (W), 0 = default guess
    float inletTempC = 0.0f;          // tank water temperature (degC) for the predictor and thermal feedforward, 0 = 23
    float waterDeadTimeS = 0.0f;      // heat-balance predictor: delay from water flowing to the sensor (s), 0 = dead time
    float valveDumpMl = 0.0f;         // water the valve dumps when a flush or shot ends (ml), 0 = none
    float noRiseBrewS = 0.0f;         // heater safety: full power, no rise, at brew setpoints (s), 0 = 60
    float noRiseSteamS = 0.0f;        // heater safety: the same at steam setpoints (s), 0 = 300
    float groupHeatCapacity = 0.0f;   // group head estimate: heat capacity (J/°C), 0 = off
    float groupCoupling = 0.0f;       // group head estimate: water to group head coupling (W/°C)
    float integralHoldS = 0.0f;       // integral pause after water stops (s), 0 = sensorDeadTimeS
    float boostMarginC = 0.0f;        // heat-up boost stops this far below the setpoint (°C), 0 = 5
    float warmupIntegralZoneC = 0.0f; // integral zone until the setpoint is first reached (°C), 0 = integralZone
    bool groupAfterBoost = false;     // count the group head's uptake from the end of the boost
    uint32_t brewControl = 0;         // MPC shadow: 0 off, 1 on
    float mpcSmoothing = 0.0f;        // MPC penalty on duty changes, 0 = default
};

// Physical link carrying the controller session.
enum class LinkType : uint8_t {
    None = 0,
    Ble = 1,
    Uart = 2,
};

// Per-component commands: drive several components atomically in one frame, comparable so callers send only deltas.
struct BoilerCommand {
    uint8_t index = 0;
    BoilerControlMode mode = BoilerControlMode::Temperature;
    float setpoint = 0.0f;
    bool hold = false;
    bool operator==(const BoilerCommand &o) const {
        return index == o.index && mode == o.mode && setpoint == o.setpoint && hold == o.hold;
    }
    bool operator!=(const BoilerCommand &o) const { return !(*this == o); }
};
struct PumpCommand {
    uint8_t index = 0;
    PumpControlMode mode = PumpControlMode::Power;
    float power = 0.0f;
    float pressure = 0.0f;
    float flow = 0.0f;
    bool operator==(const PumpCommand &o) const {
        return index == o.index && mode == o.mode && power == o.power && pressure == o.pressure && flow == o.flow;
    }
    bool operator!=(const PumpCommand &o) const { return !(*this == o); }
};
struct RelayCommand {
    uint8_t index = 0;
    bool open = false;
    bool operator==(const RelayCommand &o) const { return index == o.index && open == o.open; }
    bool operator!=(const RelayCommand &o) const { return !(*this == o); }
};
// One LED output's target brightness; packed into a single LedControl message so multi-channel updates can't be split.
struct LedChannelCommand {
    uint8_t channel = 0;
    uint8_t brightness = 0;
    LedEffect effect = LedEffect::Off;
    uint8_t minBrightness = 0;
    uint16_t cycleTimeMs = 0; // Alba ignores animation fields.
    bool operator==(const LedChannelCommand &o) const {
        return channel == o.channel && brightness == o.brightness && effect == o.effect && minBrightness == o.minBrightness &&
               cycleTimeMs == o.cycleTimeMs;
    }
    bool operator!=(const LedChannelCommand &o) const { return !(*this == o); }
};

// Error codes; values match gaggimate.ErrorCode and the old string protocol so existing comparisons keep working.
constexpr int ERROR_CODE_NONE = 0;
constexpr int ERROR_CODE_COMM_SEND = 1;
constexpr int ERROR_CODE_COMM_RCV = 2;
constexpr int ERROR_CODE_PROTO_ERR = 3;
constexpr int ERROR_CODE_RUNAWAY = 4;
constexpr int ERROR_CODE_TIMEOUT = 5;
// Autotune saw no reaction within its test window (distinct from TIMEOUT): no PID persist, no watchdog-disconnect UX.
constexpr int ERROR_CODE_AUTOTUNE_TIMEOUT = 6;
// Heater safety layer (lib/GaggiMateController/src/peripherals/HeaterSafety.h): latched until a restart, like RUNAWAY.
constexpr int ERROR_CODE_HEATER_NO_RISE = 7;
constexpr int ERROR_CODE_SENSOR_JUMPS = 8;
constexpr int ERROR_CODE_FULL_POWER_TOO_LONG = 9;
constexpr int ERROR_CODE_OVER_TEMP = 10;
constexpr int ERROR_CODE_SENSOR_FAULT = 11;

#endif // GAGGIMATE_COMM_H
