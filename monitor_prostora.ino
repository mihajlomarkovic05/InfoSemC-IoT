
#include <driver/i2s.h>
#include <arduinoFFT.h>
#include <Wire.h>
#include "bsec.h"
#include <WiFi.h>
#include <PubSubClient.h>
#include "secrets.h"

#define I2S_PORT      I2S_NUM_0
#define I2S_BCLK      26
#define I2S_LRCL      25
#define I2S_DIN       33
#define BME_SDA       27
#define BME_SCL       32
#define LED_CRVENA    23
#define LED_ZUTA      18
#define LED_ZELENA    5
#define ZUJALICA      19

#define SAMPLE_RATE   16000
#define SAMPLES       1024
#define BIN_HZ        ((float)SAMPLE_RATE / SAMPLES)

#define FRAMES_PER_DECISION  16
#define MIN_VOICED_FRAMES    5
#define MAN_MAX_HZ           165
#define WOMAN_MAX_HZ         255
#define SPEECH_RATIO_MIN     0.70f
#define PROMINENCE_MIN       8.0f

#define IAQ_ZELENO_MAX   100
#define IAQ_ZUTO_MAX     200
#define CRVENO_PRE_ALARMA  30000UL
#define PAUZA_PISKA         2000UL
#define TRAJANJE_PISKA        30

int32_t raw[SAMPLES];
float sig[SAMPLES];
float vReal[SAMPLES];
float vImag[SAMPLES];

ArduinoFFT<float> FFT = ArduinoFFT<float>(vReal, vImag, SAMPLES, SAMPLE_RATE);
Bsec bme;
WiFiClient wifi;
PubSubClient mqtt(wifi);

const char* glas = "NIJE";
unsigned long poslednjiPokusaj = 0;

float rmsThreshold = 50;
float f0Hist[FRAMES_PER_DECISION];
int frameCount = 0;

bool uCrvenoj = false;
unsigned long pocetakCrvene = 0;
unsigned long poslednjiPisak = 0;
int preskociOkvire = 0;

void odrzavajVezu() {
  if (mqtt.connected()) { mqtt.loop(); return; }
  if (WiFi.status() != WL_CONNECTED) return;
  if (millis() - poslednjiPokusaj < 10000) return;
  poslednjiPokusaj = millis();
  if (mqtt.connect("esp32-senzor")) Serial.println("MQTT povezan");
}

void posalji() {
  if (!mqtt.connected()) return;
  char msg[220];
  snprintf(msg, sizeof(msg),
    "{\"glas\":\"%s\",\"temp\":%.1f,\"vlaznost\":%.1f,"
    "\"pritisak\":%.1f,\"iaq\":%.0f,\"tacnost\":%d,\"alarm\":%d}",
    glas, bme.temperature, bme.humidity,
    bme.pressure / 100.0f, bme.iaq, (int)bme.iaqAccuracy, uCrvenoj ? 1 : 0);
  mqtt.publish("prostor/podaci", msg);
}

void setupI2S() {
  i2s_config_t config = {
    .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX),
    .sample_rate = SAMPLE_RATE,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT,
    .channel_format = I2S_CHANNEL_FMT_ONLY_LEFT,
    .communication_format = I2S_COMM_FORMAT_STAND_I2S,
    .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
    .dma_buf_count = 16,
    .dma_buf_len = 256,
    .use_apll = false
  };

  i2s_pin_config_t pins = {
    .bck_io_num = I2S_BCLK,
    .ws_io_num = I2S_LRCL,
    .data_out_num = I2S_PIN_NO_CHANGE,
    .data_in_num = I2S_DIN
  };

  i2s_driver_install(I2S_PORT, &config, 0, NULL);
  i2s_set_pin(I2S_PORT, &pins);
  i2s_zero_dma_buffer(I2S_PORT);
}

float readFrame() {
  size_t total = 0;
  while (total < sizeof(raw)) {
    size_t n = 0;
    i2s_read(I2S_PORT, (uint8_t*)raw + total, sizeof(raw) - total, &n, portMAX_DELAY);
    total += n;
  }

  float mean = 0;
  for (int i = 0; i < SAMPLES; i++) {
    sig[i] = (float)(raw[i] >> 14);
    mean += sig[i];
  }
  mean /= SAMPLES;

  float sumSq = 0;
  for (int i = 0; i < SAMPLES; i++) {
    sig[i] -= mean;
    sumSq += sig[i] * sig[i];
  }
  return sqrtf(sumSq / SAMPLES);
}

void computeSpectrum() {
  for (int i = 0; i < SAMPLES; i++) {
    vReal[i] = sig[i];
    vImag[i] = 0;
  }
  FFT.windowing(FFTWindow::Hamming, FFTDirection::Forward);
  FFT.compute(FFTDirection::Forward);
  FFT.complexToMagnitude();
}

float speechRatio() {
  int lo = (int)(80 / BIN_HZ);
  int hi = (int)(4000 / BIN_HZ);
  float speech = 0, total = 0;
  for (int i = 1; i < SAMPLES / 2; i++) {
    float e = vReal[i] * vReal[i];
    total += e;
    if (i >= lo && i <= hi) speech += e;
  }
  return total > 0 ? speech / total : 0;
}

float estimateF0(float &prominence) {
  int minBin = (int)ceilf(75 / BIN_HZ);
  int maxBin = (int)(500 / BIN_HZ);
  float hps[64];
  float sum = 0, best = 0;
  int p = minBin;

  for (int i = minBin; i <= maxBin; i++) {
    float h = vReal[i] * vReal[2 * i] * vReal[3 * i];
    hps[i] = h;
    sum += h;
    if (h > best) { best = h; p = i; }
  }
  float mean = sum / (maxBin - minBin + 1);
  prominence = mean > 0 ? best / mean : 0;

  float delta = 0;
  if (p > minBin && p < maxBin) {
    float a = hps[p - 1], b = hps[p], c = hps[p + 1];
    float denom = a - 2 * b + c;
    if (denom != 0) delta = 0.5f * (a - c) / denom;
    if (delta > 1) delta = 1;
    if (delta < -1) delta = -1;
  }
  return (p + delta) * BIN_HZ;
}

void decide() {
  float v[FRAMES_PER_DECISION];
  int n = 0;
  for (int i = 0; i < FRAMES_PER_DECISION; i++)
    if (f0Hist[i] > 0) v[n++] = f0Hist[i];

  if (n < MIN_VOICED_FRAMES) {
    glas = "NIJE";
    Serial.println("Govor: NIJE");
    return;
  }

  for (int i = 1; i < n; i++) {
    float key = v[i];
    int j = i - 1;
    while (j >= 0 && v[j] > key) { v[j + 1] = v[j]; j--; }
    v[j + 1] = key;
  }
  float median = v[n / 2];

  if (median < MAN_MAX_HZ)        glas = "MUSKO";
  else if (median < WOMAN_MAX_HZ) glas = "ZENSKO";
  else                            glas = "DETE";
  Serial.printf("Govor: %s\n", glas);
}

void setupBME() {
  Wire.begin(BME_SDA, BME_SCL);

  Wire.beginTransmission(0x76);
  uint8_t adresa = (Wire.endTransmission() == 0) ? 0x76 : 0x77;
  bme.begin(adresa, Wire);

  bsec_virtual_sensor_t lista[] = {
    BSEC_OUTPUT_IAQ,
    BSEC_OUTPUT_SENSOR_HEAT_COMPENSATED_TEMPERATURE,
    BSEC_OUTPUT_SENSOR_HEAT_COMPENSATED_HUMIDITY,
    BSEC_OUTPUT_RAW_PRESSURE,
    BSEC_OUTPUT_RAW_GAS
  };
  bme.updateSubscription(lista, 5, BSEC_SAMPLE_RATE_LP);

  if (bme.bsecStatus != BSEC_OK || bme.bme68xStatus != BME68X_OK)
    Serial.printf("BME680 greska: bsec=%d bme=%d\n", (int)bme.bsecStatus, (int)bme.bme68xStatus);
}

void diode(bool zelena, bool zuta, bool crvena) {
  digitalWrite(LED_ZELENA, zelena);
  digitalWrite(LED_ZUTA, zuta);
  digitalWrite(LED_CRVENA, crvena);
}

void updateAir() {
  if (!bme.run()) return;

  Serial.printf("T=%.1f C  vlaznost=%.1f %%  pritisak=%.1f hPa  gas=%.0f ohm  IAQ=%.0f (tacnost %d)\n",
                bme.temperature, bme.humidity, bme.pressure / 100.0f,
                bme.gasResistance, bme.iaq, (int)bme.iaqAccuracy);

  if (bme.iaqAccuracy == 0) {
    Serial.println("Vazduh: stabilizacija senzora...");
    diode(false, !digitalRead(LED_ZUTA), false);
    uCrvenoj = false;
    return;
  }

  bool crvena = bme.iaq > IAQ_ZUTO_MAX;
  bool zuta   = !crvena && bme.iaq > IAQ_ZELENO_MAX;
  diode(!crvena && !zuta, zuta, crvena);

  if (crvena && !uCrvenoj) pocetakCrvene = millis();
  uCrvenoj = crvena;

}

void updateBuzzer() {
  if (!uCrvenoj || millis() - pocetakCrvene < CRVENO_PRE_ALARMA) return;
  if (millis() - poslednjiPisak < PAUZA_PISKA) return;

  poslednjiPisak = millis();
  digitalWrite(ZUJALICA, HIGH);
  delay(TRAJANJE_PISKA);
  digitalWrite(ZUJALICA, LOW);
  preskociOkvire = 3;
}

void setup() {
  Serial.begin(115200);
  pinMode(LED_CRVENA, OUTPUT);
  pinMode(LED_ZUTA, OUTPUT);
  pinMode(LED_ZELENA, OUTPUT);
  pinMode(ZUJALICA, OUTPUT);
  digitalWrite(ZUJALICA, LOW);

  diode(true, true, true);
  delay(3000);
  diode(false, false, false);

  WiFi.begin(WIFI_IME, WIFI_LOZINKA);
  mqtt.setServer(BROKER_IP, 1883);
  mqtt.setBufferSize(256);
  mqtt.setSocketTimeout(2);

  setupBME();
  setupI2S();
  delay(500);

  Serial.println("Kalibracija, cuti!");
  const int N = 16;
  float sum = 0;
  for (int i = 0; i < N; i++) sum += readFrame();
  rmsThreshold = (sum / N) * 3.0f + 20.0f;
  Serial.println("Spremno.");
}

void loop() {
  static unsigned long t = 0;
if (millis() - t > 3000) {
  t = millis();
  Serial.printf("WiFi=%d  MQTT=%d\n", WiFi.status(), mqtt.state());
}
  odrzavajVezu();
  updateAir();
  updateBuzzer();

  float rms = readFrame();
  computeSpectrum();

  float prominence;
  float f0 = estimateF0(prominence);

  bool voiced = (rms > rmsThreshold) &&
                (speechRatio() >= SPEECH_RATIO_MIN) &&
                (prominence >= PROMINENCE_MIN);

  if (preskociOkvire > 0) {
    voiced = false;
    preskociOkvire--;
  }

  f0Hist[frameCount++] = voiced ? f0 : 0;

  if (frameCount >= FRAMES_PER_DECISION) {
    decide();
    posalji();
    frameCount = 0;
  }
}
