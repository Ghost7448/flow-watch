# ESP32 water flow monitor (YF-S201)

Starter kit for the flow-meter project: an ESP32 counts the pulses from a YF-S201
sensor, works out the flow rate and the total litres, and publishes both over MQTT.
A single-page dashboard listens on the same topic and draws it live.

**بالعربي باختصار:** الملفات دي فيها الكود بتاع الـ ESP32، ودائرة Wokwi، والداشبورد.
شغّل `flow_sensor.ino` على الـ ESP32 (أو في Wokwi)، وافتح `index.html` في المتصفح،
واضغط Connect. لو معندكش هاردوير دلوقتي اضغط "Load sample data" عشان تشوف الداشبورد شغالة.

```
esp32-flow/
├── flow_sensor.ino          Arduino sketch for the ESP32
├── diagram.json             Wokwi project: ESP32 + 10k/20k divider + pulse source
├── diagram_sim_direct.json  Wokwi variant without the divider (see "Wokwi" below)
├── libraries.txt            tells Wokwi to install PubSubClient
├── index.html               the dashboard (one file, no build step)
├── dashboard.png            screenshot of the dashboard with sample data
└── README.md
```

## 1. Wiring

| YF-S201 wire | Goes to | Notes |
|---|---|---|
| Red (VCC, 5 V) | ESP32 **VIN** | 5 V comes from USB; the sensor needs 5 V, not 3.3 V |
| Black (GND) | ESP32 **GND** | shared ground |
| Yellow (signal) | **10 kΩ** resistor → ESP32 **GPIO13** | the 10 kΩ goes in series with the signal |
| — | **20 kΩ** from the GPIO13 node → **GND** | second half of the divider |

```
YF-S201 yellow ──[ 10 kΩ ]──┬── GPIO13
                            │
                        [ 20 kΩ ]
                            │
                           GND
```

The sensor switches its signal between 0 V and 5 V. The ESP32 input is not 5 V
tolerant, so the two resistors cut the level down:

```
5 V × 20 kΩ / (10 kΩ + 20 kΩ) = 3.33 V
```

That is safe for the ESP32 and still well above its "high" threshold. **Never wire
the yellow wire straight to the ESP32.**

## 2. The sketch

`flow_sensor.ino` does four things:

1. `attachInterrupt(..., RISING)` on GPIO13 counts one pulse per edge, inside a
   critical section so nothing is lost while the main loop reads the counter.
2. Every 2 s it turns the pulses into a flow rate and adds the volume to a running total:
   - `flow (L/min) = pulses per second ÷ 7.5`
   - `7.5 = 450 pulses per litre ÷ 60 seconds`, so `1 L/min = 7.5 Hz`
3. It publishes JSON to MQTT.
4. It sets an `alert` flag when water runs without stopping for 60 s (a leak, or a
   tap left open). The flag clears as soon as the flow stops.

Settings at the top of the file:

| Constant | Default | What it does |
|---|---|---|
| `WIFI_SSID` / `WIFI_PASSWORD` | `Wokwi-GUEST` / empty | change to your router for real hardware |
| `MQTT_HOST` / `MQTT_PORT` | `broker.hivemq.com` / `1883` | any MQTT broker works |
| `MQTT_TOPIC` | `kareem/flow/esp32-01/telemetry` | must match the dashboard |
| `FLOW_PIN` | `13` | GPIO13, the pin after the divider |
| `PULSES_PER_LITRE` | `450` | the calibration factor |
| `PUBLISH_INTERVAL_MS` | `2000` | how often it publishes |
| `CONTINUOUS_FLOW_ALERT_MS` | `60000` | how long flow must run before the alert |

Payload sent every 2 s:

```json
{"flow_lpm":2.41,"total_l":3.812,"pulses":1715,"alert":false,"rssi":-58,"uptime_s":92}
```

| Field | Meaning |
|---|---|
| `flow_lpm` | current flow, litres per minute |
| `total_l` | litres counted since the ESP32 booted |
| `pulses` | raw pulse count since boot |
| `alert` | `true` while the continuous-flow condition is met |
| `rssi` | WiFi signal strength |
| `uptime_s` | seconds since boot |

`broker.hivemq.com` is a free public broker: anyone can subscribe to a topic on it.
Pick a topic string that is yours (add a random word) and do not put anything
private in the payload.

## 3. Opening it in Wokwi

Wokwi is a browser simulator: no hardware, no install.

1. Go to <https://wokwi.com> and start a new **ESP32** project.
2. Open the `sketch.ino` tab and paste the contents of `flow_sensor.ino`.
3. Open the `diagram.json` tab and paste the contents of `diagram.json`.
4. Add a new tab called `libraries.txt` and put `PubSubClient` in it.
5. Press the green play button. The serial monitor prints the flow every 2 s.

**There is no YF-S201 part in Wokwi.** The parts list has no water flow sensor, so the
diagram uses a **clock generator** as the pulse source: it emits a square wave into the
same 10 kΩ / 20 kΩ divider, and the ESP32 counts those pulses exactly like real sensor
pulses. Frequency maps straight to flow:

```
L/min = frequency (Hz) ÷ 7.5
```

So the default `20` Hz reads as **2.67 L/min**. Change the clock generator's
`frequency` attribute to try other flows: `4` Hz is 0.53 L/min, `45` Hz is 6 L/min.
Leave it running above ~0.4 Hz for a minute and the `alert` flag goes true.

One simulator caveat: the simulator drives the clock generator as 3.3 V logic, so after
the divider the pin sees about 2.2 V instead of 3.3 V, which sits close to the input
threshold. If the counter stays at zero, open `diagram_sim_direct.json` instead: it
wires the generator straight to GPIO13 so the pulse counting can be tested on its own.
**That variant is for the simulator only** - the real board always needs the divider,
because a real sensor outputs 5 V.

Wokwi has internet access (`Wokwi-GUEST` WiFi), so the simulated ESP32 really does
publish to `broker.hivemq.com` and the dashboard will pick it up.

## 4. Running the dashboard

Open `index.html` in any browser (double-click it, or drag it into a tab). It needs an
internet connection the first time, because Chart.js and the MQTT client load from a CDN.

1. Check the **Topic** field matches `MQTT_TOPIC` in the sketch.
2. Press **Connect**. The status pill turns green while water is flowing and red when
   the sensor is quiet.
3. No hardware at hand? Press **Load sample data** for three filled-in sessions, two
   alerts and a comparison, or tick **Simulate live data** to watch it move.

What is on the page:

- **Current flow** and **cumulative volume** cards, straight from the payload.
- **Status pill**: green = flowing, red = no flow, grey = nothing received for 7 s,
  amber = continuous-flow alert.
- **Flow, last minute**: a rolling 60 s Chart.js line.
- **Alerts table**: every continuous-flow event with its start time, duration and peak flow.
- **Compare two sessions**: pick any two recorded sessions and both are plotted from
  their own start, with volume, peak and alert count for each.

The broker URL is `wss://broker.hivemq.com:8884/mqtt` - port **8884** is the secure
WebSocket port for browsers, while the ESP32 uses plain MQTT on **1883**.

## 5. Calibrating

The datasheet says 450 pulses per litre, and real sensors are usually within ±10 % of
that. To measure yours:

1. Flash the sketch and open the serial monitor at 115200 baud.
2. Run a known volume through the sensor - 5 litres into a measuring jug is plenty.
   Keep the flow steady, the sensor is only accurate in its normal range.
3. Read `total_l` when you finish. If it says 5.4 L but you measured 5.0 L, the
   factor is off by that ratio:

   ```
   new PULSES_PER_LITRE = 450 × (5.4 ÷ 5.0) = 486
   ```

   In words: `PULSES_PER_LITRE_new = PULSES_PER_LITRE_old × (reported litres ÷ real litres)`.
4. Put the new number in the sketch, re-flash, and repeat once to check.

A faster way to sanity-check the flow rate: set the clock generator to a known
frequency in Wokwi, or time how long a 1 litre bottle takes to fill and compare with
the dashboard reading.

## 6. If something does not work

| Symptom | Likely cause |
|---|---|
| Serial shows `flow 0.00` while water runs | signal not reaching GPIO13: check the divider joints and that the yellow wire is on the 10 kΩ side |
| Dashboard connected but no data | topic strings differ between sketch and dashboard |
| Dashboard never connects | public broker busy, or a network that blocks WebSocket port 8884; try again or use another broker |
| Flow reads about half or double the truth | `PULSES_PER_LITRE` is wrong for your sensor, or you are counting both edges |
| Total resets to 0 | it counts since boot; that is expected after a reset |
