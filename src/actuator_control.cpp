#include "actuator_control.h"
#include "sensor_data.h"

namespace ActuatorControl {

namespace {
    uint8_t pin;
    bool state = false;
}  // namespace

// Configures the GPIO. Starts OFF.
void begin(uint8_t gpioPin) {
    pin = gpioPin;
    pinMode(pin, OUTPUT);
    digitalWrite(pin, LOW);
    state = false;
}

// "1" -> HIGH, anything else -> LOW. Always acks the resulting state.
void handleCommand(const String &payload) {
    bool nextState = payload == "1";
    if (state == nextState) return;
    state = nextState;
    digitalWrite(pin, state ? HIGH : LOW);
    SensorData::actuatorChanged();
}

bool isOn() {
    return state;
}

}  // namespace ActuatorControl
