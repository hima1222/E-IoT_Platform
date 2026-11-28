# Standalone ESP32 MQTT snippets

These examples are separate from the firmware project. They connect an ESP32
to Wi-Fi with credentials in the sketch, connect to the E-IoT MQTT broker, set
online/offline status, and publish sample telemetry every five seconds.

Choose one:

- **Arduino IDE:** open `arduino/eiot_mqtt.ino`. Install the ESP32 Arduino
  board support, ArduinoJson 7, and the `MQTT` library by 256dpi.
- **PlatformIO:** open `platformio/` as a project. Its `platformio.ini`
  declares ArduinoJson and the same 256dpi `MQTT` library used by this firmware.

In the sketch, replace `YOUR_WIFI_SSID`, `YOUR_WIFI_PASSWORD`, and
`PASTE_DEVICE_TOKEN_FROM_SERVER` with your network credentials and the device
token issued by the server. The sample telemetry includes `sensor1` through
`sensor5`, `actuator`, `wifi_ssid`, and `rssi`, matching the latest firmware
payload. Sensor values and the actuator state are examples; replace them with
your own readings and hardware state.

The sketch publishes telemetry to `v1/devices/<token>/telemetry` and Wi-Fi
attributes to `v1/devices/<token>/attributes`. Before each connection it
configures a retained QoS 1 Last Will of `{"status":"offline"}` on
`v1/devices/<token>/status`; the broker publishes that Will if the client drops
unexpectedly. Once connected, the device publishes retained QoS 1
`{"status":"online"}` immediately and every 30 seconds, retrying if a publish
fails. The broker configuration uses the current firmware's host and plaintext
port 1883; do not send sensitive data over an unencrypted connection.
