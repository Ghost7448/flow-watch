/*
  flow_sensor.ino
  ---------------------------------------------------------------------------
  YF-S201 water flow sensor  ->  ESP32  ->  MQTT (public HiveMQ broker)

  What it does
    * counts sensor pulses on GPIO13 with a hardware interrupt
    * converts pulses to flow rate (L/min) and cumulative volume (L)
    * publishes a small JSON payload every 2 seconds
    * raises a "continuous flow" flag when water keeps running for 60 s
      (leak / tap left open)

  Wiring (real hardware)
    YF-S201 red    -> ESP32 VIN  (5 V)
    YF-S201 black  -> ESP32 GND
    YF-S201 yellow -> 10k resistor -> ESP32 GPIO13
                      20k resistor from that same GPIO13 node -> GND
    The 10k/20k pair is a voltage divider: 5 V * 20 / (10 + 20) = 3.3 V,
    which is what the ESP32 input can take. Do not wire the yellow wire
    straight to the ESP32.

  YF-S201 calibration
    Datasheet value: 450 pulses = 1 litre, so 1 L/min = 7.5 pulses/second.
    Change PULSES_PER_LITRE below to your measured value (see README).
*/

#include <WiFi.h>
#include <PubSubClient.h>

// ---------------------------------------------------------------------------
// WiFi - these defaults are for the Wokwi simulator. Put your own router
// name and password here for real hardware.
// ---------------------------------------------------------------------------
const char* WIFI_SSID     = "Wokwi-GUEST";
const char* WIFI_PASSWORD = "";
const int   WIFI_CHANNEL  = 6;   // Wokwi-GUEST lives on channel 6; skips the scan

// ---------------------------------------------------------------------------
// MQTT - broker.hivemq.com is a free public broker, no account needed.
// The dashboard subscribes to the same topic, so keep them in sync.
// ---------------------------------------------------------------------------
const char*    MQTT_HOST      = "broker.hivemq.com";
const uint16_t MQTT_PORT      = 1883;
const char*    MQTT_CLIENT_ID = "esp32-flow-kareem-01";
const char*    MQTT_TOPIC     = "kareem/flow/esp32-01/telemetry";

// ---------------------------------------------------------------------------
// Sensor and timing
// ---------------------------------------------------------------------------
const uint8_t FLOW_PIN = 13;                 // GPIO13, sensor signal after the divider

const float PULSES_PER_LITRE = 450.0;        // YF-S201 datasheet value
const float LITRES_PER_PULSE = 1.0 / PULSES_PER_LITRE;
const float PULSES_PER_SECOND_PER_LPM = PULSES_PER_LITRE / 60.0;   // = 7.5

const uint32_t PUBLISH_INTERVAL_MS      = 2000;    // publish every 2 s
const uint32_t CONTINUOUS_FLOW_ALERT_MS = 60000;   // 60 s of unbroken flow = alert
const float    FLOW_EPSILON_LPM         = 0.05;    // below this we call it "no flow"

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------
volatile uint32_t pulseCount = 0;                  // total pulses since boot
portMUX_TYPE      pulseMux   = portMUX_INITIALIZER_UNLOCKED;

uint32_t lastPulseSnapshot = 0;
uint32_t lastPublishMs     = 0;
uint32_t lastWifiAttemptMs = 0;
uint32_t lastMqttAttemptMs = 0;
uint32_t flowStartedMs     = 0;

float totalLitres = 0.0;
float lastFlowLpm = 0.0;
bool  flowing     = false;
bool  alertActive = false;

WiFiClient   net;
PubSubClient mqtt(net);

// ---------------------------------------------------------------------------
// Interrupt: one pulse = one rising edge
// ---------------------------------------------------------------------------
void IRAM_ATTR onFlowPulse() {
  portENTER_CRITICAL_ISR(&pulseMux);
  pulseCount++;
  portEXIT_CRITICAL_ISR(&pulseMux);
}

// Read the counter without losing a pulse that lands mid-read
uint32_t readPulses() {
  portENTER_CRITICAL(&pulseMux);
  uint32_t value = pulseCount;
  portEXIT_CRITICAL(&pulseMux);
  return value;
}

// ---------------------------------------------------------------------------
// WiFi
// ---------------------------------------------------------------------------
void connectWiFi() {
  if (WiFi.status() == WL_CONNECTED) return;

  Serial.printf("WiFi: connecting to %s\n", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD, WIFI_CHANNEL);

  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000) {
    delay(200);
    Serial.print(".");
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("WiFi: connected, IP %s\n", WiFi.localIP().toString().c_str());
  } else {
    Serial.println("WiFi: not connected yet, will retry");
  }
}

// ---------------------------------------------------------------------------
// MQTT (non-blocking: retries at most every 3 s, never stalls the sampler)
// ---------------------------------------------------------------------------
void ensureMqtt() {
  if (mqtt.connected()) {
    mqtt.loop();
    return;
  }
  if (WiFi.status() != WL_CONNECTED) return;

  uint32_t now = millis();
  if (now - lastMqttAttemptMs < 3000) return;
  lastMqttAttemptMs = now;

  Serial.printf("MQTT: connecting to %s:%u ... ", MQTT_HOST, MQTT_PORT);
  if (mqtt.connect(MQTT_CLIENT_ID)) {
    Serial.println("connected");
  } else {
    Serial.printf("failed (rc=%d)\n", mqtt.state());
  }
}

// ---------------------------------------------------------------------------
// Measure + publish
// ---------------------------------------------------------------------------
void publishReading() {
  uint32_t now       = millis();
  uint32_t elapsedMs = now - lastPublishMs;
  if (elapsedMs < 100) return;                 // first loop pass, nothing to divide by

  uint32_t pulses      = readPulses();
  uint32_t deltaPulses = pulses - lastPulseSnapshot;   // unsigned maths survives wraparound
  lastPulseSnapshot = pulses;
  lastPublishMs     = now;

  float seconds        = elapsedMs / 1000.0;
  float pulsesPerSec   = deltaPulses / seconds;
  float flowLpm        = pulsesPerSec / PULSES_PER_SECOND_PER_LPM;   // pps / 7.5
  lastFlowLpm          = flowLpm;
  totalLitres         += deltaPulses * LITRES_PER_PULSE;

  // Continuous-flow detection
  if (flowLpm > FLOW_EPSILON_LPM) {
    if (!flowing) {
      flowing       = true;
      flowStartedMs = now;
    } else if (!alertActive && (now - flowStartedMs) >= CONTINUOUS_FLOW_ALERT_MS) {
      alertActive = true;
      Serial.println("ALERT: continuous flow");
    }
  } else {
    flowing     = false;
    alertActive = false;
  }

  char payload[192];
  snprintf(payload, sizeof(payload),
           "{\"flow_lpm\":%.2f,\"total_l\":%.3f,\"pulses\":%lu,\"alert\":%s,\"rssi\":%d,\"uptime_s\":%lu}",
           flowLpm,
           totalLitres,
           (unsigned long)pulses,
           alertActive ? "true" : "false",
           WiFi.RSSI(),
           (unsigned long)(now / 1000UL));

  Serial.printf("flow %.2f L/min | total %.3f L | %s\n",
                flowLpm, totalLitres, alertActive ? "ALERT" : "ok");

  if (mqtt.connected()) {
    mqtt.publish(MQTT_TOPIC, payload);
  }
}

// ---------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println();
  Serial.println("YF-S201 flow monitor starting");

  pinMode(FLOW_PIN, INPUT_PULLDOWN);
  attachInterrupt(digitalPinToInterrupt(FLOW_PIN), onFlowPulse, RISING);

  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setKeepAlive(30);

  connectWiFi();

  lastPublishMs = millis();
  lastPulseSnapshot = readPulses();
}

void loop() {
  if (WiFi.status() != WL_CONNECTED) {
    if (millis() - lastWifiAttemptMs > 5000) {
      lastWifiAttemptMs = millis();
      connectWiFi();
    }
  }

  ensureMqtt();

  if (millis() - lastPublishMs >= PUBLISH_INTERVAL_MS) {
    publishReading();
  }

  delay(10);   // keeps the loop friendly to the WiFi stack
}
