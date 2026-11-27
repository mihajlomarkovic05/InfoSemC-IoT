#include <driver/i2s.h>
#include <arduinoFFT.h>

// pinovi
#define I2S_PORT      I2S_NUM_0
#define I2S_BCLK      26   // SCK
#define I2S_LRCL      25   // WS
#define I2S_DIN       33   // SD

// audio 
#define SAMPLE_RATE   16000
#define SAMPLES       1024                           // 64 ms po okviru
#define BIN_HZ        ((float)SAMPLE_RATE / SAMPLES) // 15.625 Hz po binu

// odluka (podesi po potrebi)
#define FRAMES_PER_DECISION  16     // 16 okvira = oko 1 s
#define MIN_VOICED_FRAMES    5      // koliko okvira mora imati govor
#define MAN_MAX_HZ           165    // ispod: musko
#define WOMAN_MAX_HZ         255    // 165-255: zensko, iznad: dete
#define SPEECH_RATIO_MIN     0.70f  // udeo energije u 80-4000 Hz
#define PROMINENCE_MIN       8.0f   // koliko je HPS vrh izrazen

int32_t raw[SAMPLES];
float sig[SAMPLES];
float vReal[SAMPLES];
float vImag[SAMPLES];

ArduinoFFT<float> FFT = ArduinoFFT<float>(vReal, vImag, SAMPLES, SAMPLE_RATE);

float rmsThreshold = 50;
float f0Hist[FRAMES_PER_DECISION];
int frameCount = 0;

// ---------- I2S ----------
void setupI2S() {
  i2s_config_t config = {
    .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX),
    .sample_rate = SAMPLE_RATE,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT,
    .channel_format = I2S_CHANNEL_FMT_ONLY_LEFT,   // L/R na GND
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

// citanje jednog okvira, vraca RMS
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

// FFT magnitude (jedan stupac spektrograma)
void computeSpectrum() {
  for (int i = 0; i < SAMPLES; i++) {
    vReal[i] = sig[i];
    vImag[i] = 0;
  }
  FFT.windowing(FFTWindow::Hamming, FFTDirection::Forward);
  FFT.compute(FFTDirection::Forward);
  FFT.complexToMagnitude();
}

// Udeo energije u opsegu govora (80-4000 Hz)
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

// osnovna frekvencija: Harmonic Product Spectrum 
float estimateF0(float &prominence) {
  int minBin = (int)ceilf(75 / BIN_HZ);   // oko 75 Hz
  int maxBin = (int)(500 / BIN_HZ);       // oko 500 Hz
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

// odluka na osnovu zadnjih ~1s
void decide() {
  float v[FRAMES_PER_DECISION];
  int n = 0;
  for (int i = 0; i < FRAMES_PER_DECISION; i++)
    if (f0Hist[i] > 0) v[n++] = f0Hist[i];

  if (n < MIN_VOICED_FRAMES) {
    Serial.println("NIJE");
    return;
  }

  // medijana (insertion sort)
  for (int i = 1; i < n; i++) {
    float key = v[i];
    int j = i - 1;
    while (j >= 0 && v[j] > key) { v[j + 1] = v[j]; j--; }
    v[j + 1] = key;
  }
  float median = v[n / 2];

  if (median < MAN_MAX_HZ)        Serial.println("MUSKO");
  else if (median < WOMAN_MAX_HZ) Serial.println("ZENSKO");
  else                            Serial.println("DETE");
}

// kalibracija buke
void setup() {
  Serial.begin(115200);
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
  float rms = readFrame();
  computeSpectrum();

  float prominence;
  float f0 = estimateF0(prominence);

  bool voiced = (rms > rmsThreshold) &&
                (speechRatio() >= SPEECH_RATIO_MIN) &&
                (prominence >= PROMINENCE_MIN);

  f0Hist[frameCount++] = voiced ? f0 : 0;

  if (frameCount >= FRAMES_PER_DECISION) {
    decide();
    frameCount = 0;
  }
}
