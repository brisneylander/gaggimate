#include "BoilerFillPlugin.h"
#include <WiFi.h>
#include <display/core/Controller.h>
#include <display/core/Event.h>
#include <display/core/process/PumpProcess.h>

void BoilerFillPlugin::setup(Controller *controller, PluginManager *pluginManager) {
    this->controller = controller;
    pluginManager->on("controller:ready", [this](Event const &) {
        this->controller->startProcess(new PumpProcess(this->controller->getSettings().getStartupFillTime()));
    });
    pluginManager->on("controller:mode:change", [this](Event const &event) {
        int newMode = event.getInt("value");
        if (newMode != MODE_STEAM && newMode != MODE_STANDBY && this->controller->getMode() == MODE_STEAM) {
            const int fillMs = this->controller->getSettings().getSteamFillTime();
            const bool idle = !this->controller->isActive();
            this->controller->startProcess(new PumpProcess(fillMs));
            // Its cold water cools the boiler before the thermocouple shows it: flush to target allows for it
            // (only if the refill really started: startProcess() refuses while another process runs).
            if (idle && this->controller->isActive())
                this->controller->noteBoilerRefill(fillMs / 1000.0f);
        }
    });
}
