/*
  Keg Monitor - Arduino Uno sketch, v1.2

  Reads 1 or 2 pressure sensors, 2 DS18B20 temperature probes and 1 flow sensor,
  and sends one JSON line every 250 ms over USB serial (38400 baud) to the
  Raspberry Pi.
  v1.2: each temperature probe has its own pin, P2 is optional (HAS_P2), and the
  pressure sensor is the 0-30 PSI one.

  Wiring:
    Pressure sensor P1 signal    -> A0   (recommended: 100 kOhm A0 -> GND)
    Pressure sensor P2 signal    -> A1   (only when HAS_P2 is true; same pull-down)
    Flow sensor signal           -> D2   (hardware interrupt; D2 or D3 only)
    DS18B20 probe T1 (beer) DATA -> D4   (the kit boards include the 4.7 kOhm pull-up)
    DS18B20 probe T2 (room) DATA -> D5
    All sensors: red/VCC = 5V rail, black/GND = GND rail

  Libraries (Arduino IDE > Tools > Manage Libraries):
    "OneWire" by Paul Stoffregen
    "DallasTemperature" by Miles Burton

  Data line (every 250 ms), the same fields as v1.1:
    {"p1_bar":0.801,"p2_bar":0.789,"p1_v":1.141,"p2_v":1.131,
     "t1_c":4.19,"t2_c":21.38,"pulses":69619,
     "ms":123456,"flow_hz":0.0,"glitches":0}

    p1_bar, p2_bar  gauge pressure, or null if the signal is outside the sensor's
                    valid band (loose wire, no power, short). P2 is always null
                    when HAS_P2 is false
    p1_v, p2_v      signal as a fraction of the supply, times 5 V (see PRESSURE)
    t1_c, t2_c      degrees C, or null if the probe is missing or gave a bad value
    pulses          flow pulses since the Arduino started (resets with the Arduino)
    ms              milliseconds since the Arduino started; if it goes down, the
                    Arduino has restarted
    flow_hz         flow pulses per second over the last interval
    glitches        pulses rejected as electrical noise since start

  The sketch sends pulses, not litres: the Pi turns pulses into litres with the
  flow sensor's formula, so a calibration needs no new upload.

  Info lines start with {"info": and are sent at start-up and whenever the
  temperature probes are searched for again. The Pi skips them.
*/

#include <OneWire.h>
#include <DallasTemperature.h>
#include <string.h>

#define FIRMWARE_VERSION "1.2"

// ---------- Pins ----------
const uint8_t PIN_P1   = A0;
const uint8_t PIN_P2   = A1;  // read only when HAS_P2 is true
const uint8_t PIN_FLOW = 2;   // must be D2 or D3 (hardware interrupt)
const uint8_t PIN_T1   = 4;   // beer probe, alone on its 1-Wire bus
const uint8_t PIN_T2   = 5;   // room probe, alone on its 1-Wire bus

// ---------- PRESSURE ----------
// These 0.5-4.5 V transducers are ratiometric: they output 10 % of their
// supply at 0 bar and 90 % at full scale. The Uno's ADC also measures as a
// fraction of the same 5 V rail, so the real USB voltage (often 4.7-5.1 V)
// cancels out. We therefore work in fractions of the supply, not in volts.
//
// Change FULL_SCALE_BAR to match your sensor (1 PSI = 0.0689476 bar):
//   0-30 PSI   -> 2.068 bar
//   0-10 PSI   -> 0.689 bar
//   0-0.5 MPa  -> 5.0 bar
//   0-80 PSI   -> 5.516 bar
const float FULL_SCALE_BAR  = 2.068;
// One pressure sensor, on A0. Set true when a second one is on A1. While it is
// false, A1 is not read: an unconnected pin floats and would give random values.
const bool  HAS_P2          = false;
const float RATIO_ZERO      = 0.10;  // 0.5 V of 5 V
const float RATIO_FULL      = 0.90;  // 4.5 V of 5 V
// Outside this band the reading cannot come from a working sensor.
// With a 100 kOhm pull-down, an unplugged signal wire reads ~0 and is caught here.
const float RATIO_MIN_VALID = 0.05;  // ~0.25 V: open wire, no power, or short to GND
const float RATIO_MAX_VALID = 0.95;  // ~4.75 V: short to 5 V or sensor fault
const uint8_t ADC_SAMPLES   = 16;

// ---------- FLOW ----------
// Datasheet: F (Hz) = 18 x Q (L/min) - 3, so about 450 Hz (2.2 ms between
// pulses) at its 25 L/min maximum, and about 60 Hz at a normal pour. Edges
// closer together than this are electrical noise (long cable, cooler
// compressor) and are not counted.
const unsigned long MIN_PULSE_GAP_US = 1000;

// ---------- TEMPERATURE ----------
// T1 = beer (D4), T2 = room (D5). Each probe has its own pin, so the pin gives
// the label: no addresses to copy, and the probes cannot swap.
const unsigned long TEMP_INTERVAL_MS   = 1000;  // 12-bit conversion takes up to 750 ms
const unsigned long RESCAN_INTERVAL_MS = 10000; // look for missing probes this often
const uint8_t       MAX_TEMP_FAILURES  = 5;     // bad reads in a row before searching again
const float         TEMP_MIN_C         = -20.0; // anything outside is a bad read here
const float         TEMP_MAX_C         = 60.0;

// ---------- Timing ----------
const unsigned long SEND_INTERVAL_MS = 250;
// 38400 baud, not 115200: a 16 MHz Uno is 2.1 % off at 115200 and 0.2 % off at
// 38400. On the CH340 clone, 115200 lost about 1 byte in 200 on the way to the Pi.
// The Pi must read at the same speed.
const unsigned long SERIAL_BAUD      = 38400;

// ---------- Globals ----------
volatile unsigned long flowPulses   = 0;
volatile unsigned long flowGlitches = 0;
volatile unsigned long lastPulseUs  = 0;

OneWire oneWireT1(PIN_T1);
OneWire oneWireT2(PIN_T2);
DallasTemperature busT1(&oneWireT1);
DallasTemperature busT2(&oneWireT2);
DallasTemperature *const tempBus[2] = {&busT1, &busT2};

DeviceAddress probeAddr[2];
bool    probePresent[2] = {false, false};  // found on its bus at the last search
uint8_t probeFailures[2] = {0, 0};
float   tempC[2] = {NAN, NAN};

unsigned long lastSend        = 0;
unsigned long lastTempRequest = 0;
unsigned long lastRescan      = 0;
unsigned long lastSentPulses  = 0;

// ---------- Flow ----------
void onFlowPulse() {
  unsigned long t = micros();
  if (t - lastPulseUs < MIN_PULSE_GAP_US) {
    flowGlitches++;
    return;
  }
  lastPulseUs = t;
  flowPulses++;
}

// ---------- Pressure ----------
// Mean ADC reading as a fraction of the supply (0.0-1.0).
float readRatio(uint8_t pin) {
  analogRead(pin);  // discard: the first sample after switching channel can
                    // still hold charge from the previous channel
  unsigned long sum = 0;
  for (uint8_t i = 0; i < ADC_SAMPLES; i++) {
    sum += analogRead(pin);
  }
  return (sum / (float)ADC_SAMPLES) / 1023.0;
}

float ratioToBar(float r) {
  if (isnan(r) || r < RATIO_MIN_VALID || r > RATIO_MAX_VALID) return NAN;
  return (r - RATIO_ZERO) / (RATIO_FULL - RATIO_ZERO) * FULL_SCALE_BAR;
}

// ---------- Temperature ----------
void printAddress(const uint8_t *a) {
  for (uint8_t i = 0; i < 8; i++) {
    if (a[i] < 16) Serial.print('0');
    Serial.print(a[i], HEX);
  }
}

void printFloatOrNull(float x, uint8_t decimals) {
  if (isnan(x)) Serial.print(F("null"));
  else Serial.print(x, decimals);
}

void printInfo(const __FlashStringHelper *event) {
  Serial.print(F("{\"info\":\""));
  Serial.print(event);
  Serial.print(F("\",\"fw\":\"" FIRMWARE_VERSION "\",\"full_scale_bar\":"));
  Serial.print(FULL_SCALE_BAR, 3);
  Serial.print(F(",\"has_p2\":"));
  Serial.print(HAS_P2 ? F("true") : F("false"));
  Serial.print(F(",\"min_pulse_gap_us\":"));
  Serial.print(MIN_PULSE_GAP_US);
  Serial.print(F(",\"temp_sensors\":"));
  Serial.print((uint8_t)(probePresent[0] + probePresent[1]));
  for (uint8_t i = 0; i < 2; i++) {
    Serial.print(F(",\"t"));
    Serial.print(i + 1);
    Serial.print(F("_addr\":"));
    if (probePresent[i]) {
      Serial.print('"');
      printAddress(probeAddr[i]);
      Serial.print('"');
    } else {
      Serial.print(F("null"));  // no probe answers on this pin: check its wiring
    }
  }
  Serial.println('}');
}

// Search both 1-Wire buses. Each bus has one probe; if there are more, the
// first one found is used.
void findProbes() {
  for (uint8_t i = 0; i < 2; i++) {
    tempBus[i]->begin();
    probePresent[i] = tempBus[i]->getAddress(probeAddr[i], 0);
    probeFailures[i] = 0;
    tempBus[i]->setResolution(12);
    tempBus[i]->setWaitForConversion(false);  // never stall the 250 ms data lines
    tempBus[i]->requestTemperatures();
  }
  lastTempRequest = millis();
  lastRescan = lastTempRequest;
}

float readProbe(uint8_t i) {
  if (!probePresent[i]) return NAN;
  float t = tempBus[i]->getTempC(probeAddr[i]);  // returns -127 on CRC or bus error
  if (t == DEVICE_DISCONNECTED_C) return NAN;
  if (t == 85.0) return NAN;  // DS18B20 power-on value: no conversion happened
  if (t < TEMP_MIN_C || t > TEMP_MAX_C) return NAN;
  return t;
}

void updateTemperatures(unsigned long now) {
  if (now - lastTempRequest < TEMP_INTERVAL_MS) return;

  bool needRescan = false;
  for (uint8_t i = 0; i < 2; i++) {
    float t = readProbe(i);
    tempC[i] = t;
    if (isnan(t)) {
      if (probeFailures[i] < 255) probeFailures[i]++;
      if (probeFailures[i] >= MAX_TEMP_FAILURES) needRescan = true;
    } else {
      probeFailures[i] = 0;
    }
  }

  if (needRescan && now - lastRescan >= RESCAN_INTERVAL_MS) {
    findProbes();
    printInfo(F("temperature probes searched again"));
    return;
  }

  for (uint8_t i = 0; i < 2; i++) tempBus[i]->requestTemperatures();
  lastTempRequest = now;
}

// ---------- Main ----------
void setup() {
  Serial.begin(SERIAL_BAUD);

  pinMode(PIN_FLOW, INPUT_PULLUP);  // weak (20-50 kOhm); add 4.7-10 kOhm on long cables
  attachInterrupt(digitalPinToInterrupt(PIN_FLOW), onFlowPulse, FALLING);

  findProbes();
  printInfo(F("keg_monitor started"));
}

void loop() {
  unsigned long now = millis();

  updateTemperatures(now);

  if (now - lastSend >= SEND_INTERVAL_MS) {
    unsigned long elapsed = now - lastSend;
    lastSend = now;

    noInterrupts();  // copy the 32-bit counters atomically
    unsigned long pulses = flowPulses;
    unsigned long glitches = flowGlitches;
    interrupts();

    float r1 = readRatio(PIN_P1);
    float r2 = HAS_P2 ? readRatio(PIN_P2) : NAN;
    float flowHz = (pulses - lastSentPulses) * 1000.0 / elapsed;
    lastSentPulses = pulses;

    Serial.print(F("{\"p1_bar\":"));   printFloatOrNull(ratioToBar(r1), 3);
    Serial.print(F(",\"p2_bar\":"));   printFloatOrNull(ratioToBar(r2), 3);
    Serial.print(F(",\"p1_v\":"));     Serial.print(r1 * 5.0, 3);
    Serial.print(F(",\"p2_v\":"));     printFloatOrNull(r2 * 5.0, 3);
    Serial.print(F(",\"t1_c\":"));     printFloatOrNull(tempC[0], 2);
    Serial.print(F(",\"t2_c\":"));     printFloatOrNull(tempC[1], 2);
    Serial.print(F(",\"pulses\":"));   Serial.print(pulses);
    Serial.print(F(",\"ms\":"));       Serial.print(now);
    Serial.print(F(",\"flow_hz\":"));  Serial.print(flowHz, 1);
    Serial.print(F(",\"glitches\":")); Serial.print(glitches);
    Serial.println('}');
  }
}
