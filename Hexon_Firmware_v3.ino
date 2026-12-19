/*
  HEXON FIRMWARE v2 (Groq edition) - ESP32-S3 (N8R2)
  v2 = BMP280 support (no humidity) + voice/touch focus timer + camera off by default
  Tap the pad -> speak ("Hexon, ...") -> laptop server (Whisper + Groq + voice) -> Hexon speaks.
  NOT compiled or tested on hardware by the author: test every part first with Test01..Test10.

  ARDUINO SETTINGS: ESP32S3 Dev Module | USB CDC On Boot: Enabled | PSRAM: QSPI PSRAM
                    Flash Size: 8MB | Partition: 8M with spiffs (3MB APP/1.5MB SPIFFS) | core 3.x
  LIBRARIES: LovyanGFX, Adafruit BME280 (+Unified Sensor, BusIO). Only if enabled below:
             Adafruit NeoPixel (LEDs), ESP32Servo (servos).

  >>> REMINDER: ENABLE_CAMERA, ENABLE_SERVOS, ENABLE_TILT and ENABLE_LEDS are all 0 (OFF) because they
  >>> are not set up yet. When you set one up, change its 0 to 1 below and upload again.
  >>> (Camera needs the ESP32-CAM module running Hexon_CAM.ino and CAM_IP filled in.)
  >>> TIMER: say "Hexon, start a 25 minute focus timer" / "Hexon, stop the timer" (needs the updated server.py),
  >>> or hold the pad for 3 seconds or more to start/stop a 25 minute timer.
*/
#include <WiFi.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Wire.h>
#include <Adafruit_BME280.h>
#include <Adafruit_BMP280.h>
#include <LovyanGFX.hpp>
#include "driver/i2s_std.h"

// =============================================================
// 1. USER SETTINGS  (edit this part)
//
// =============================================================
const char* WIFI_SSID  = "YOUR_WIFI_SSID";            // 2.4 GHz only
const char* WIFI_PASS  = "YOUR_WIFI_PASSWORD";
const char* SERVER_URL = "http://34.73.80.254:8000";  // laptop IP from ipconfig + :8000, no slash at the end
const char* THINGSPEAK_WRITE_KEY = "";                // same channel your server reads. "" = do not upload air data
const char* CAM_IP     = "192.168.1.70";              // printed by the ESP32-CAM in its Serial Monitor

// ---- feature switches: 1 = on, 0 = off ----
#define ENABLE_CAMERA   0   // ESP32-CAM photo module on Wi-Fi  <-- change to 1 when the ESP32-CAM is ready
#define ENABLE_SERVOS   0   // pan servo (wire to GPIO10)  <-- change to 1 when wired
#define ENABLE_TILT     0   // tilt servo (GPIO9)           <-- change to 1 when wired (needs ENABLE_SERVOS 1)
#define ENABLE_LEDS     0   // WS2812B ring (GPIO11)        <-- change to 1 when wired
#define ENABLE_BME280   1
#define ENABLE_MQ       1

// ---- tuning ----
#define TFT_ROTATION      1        // from Test02
#define TFT_RGB_ORDER     false    // from Test02
#define TFT_INVERT        false    // from Test02
#define TOUCH_ACTIVE      HIGH     // from Test05
#define MIC_SHIFT         14       // from Test06: smaller = louder
#define SILENCE_RMS       300      // voice louder than this counts as speech (see Test06 numbers)
#define REC_MAX_MS        6000     // longest recording
#define SILENCE_END_MS    1000     // stop after this much silence
#define SPEAKER_VOLUME    0.45f    // 0.0 - 1.0. start low
#define STUFFY_THRESHOLD  4000     // 4000 = amber face effectively off. Lower it later using your Test04 clean-air number
#define MQ_WARMUP_MS      120000
#define TEMP_OFFSET_C     0.0f
#define SLEEP_AFTER_MS    30000
#define LONG_PRESS_MS     1500
#define NUM_LEDS          8
#define LED_BRIGHTNESS    60
#define PAN_MIN 50
#define PAN_MAX 130
#define TILT_MIN 70
#define TILT_MAX 110

// =============================================================
// 2. PINS (your ESP32-S3 header)
// =============================================================
#define PIN_TFT_CS    38
#define PIN_TFT_DC    39
#define PIN_TFT_MOSI  21
#define PIN_TFT_SCK   47
#define PIN_SDA       13
#define PIN_SCL       12
#define PIN_MQ         7
#define PIN_TOUCH      4
#define PIN_MIC_BCLK  40
#define PIN_MIC_WS    41
#define PIN_MIC_SD    42
#define PIN_AMP_BCLK  15
#define PIN_AMP_LRC   16
#define PIN_AMP_DIN   17
#define PIN_LED       11
#define PIN_PAN       10
#define PIN_TILT       9

#if ENABLE_LEDS
#include <Adafruit_NeoPixel.h>
Adafruit_NeoPixel strip(NUM_LEDS, PIN_LED, NEO_GRB + NEO_KHZ800);
#endif
#if ENABLE_SERVOS
#include <ESP32Servo.h>
Servo panServo, tiltServo;
#endif

// =============================================================
// 3. DISPLAY
// =============================================================
class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_ILI9341 _panel;
  lgfx::Bus_SPI _bus;
public:
  LGFX() {
    {
      auto c = _bus.config();
      c.spi_host = SPI2_HOST; c.spi_mode = 0;
      c.freq_write = 20000000; c.freq_read = 10000000;
      c.spi_3wire = false; c.use_lock = true; c.dma_channel = SPI_DMA_CH_AUTO;
      c.pin_sclk = PIN_TFT_SCK; c.pin_mosi = PIN_TFT_MOSI; c.pin_miso = -1; c.pin_dc = PIN_TFT_DC;
      _bus.config(c);
      _panel.setBus(&_bus);
    }
    {
      auto c = _panel.config();
      c.pin_cs = PIN_TFT_CS; c.pin_rst = -1; c.pin_busy = -1;
      c.panel_width = 240; c.panel_height = 320; c.offset_x = 0; c.offset_y = 0;
      c.readable = false; c.invert = TFT_INVERT; c.rgb_order = TFT_RGB_ORDER; c.bus_shared = false;
      _panel.config(c);
    }
    setPanel(&_panel);
  }
};
LGFX tft;
lgfx::LGFX_Sprite spr(&tft);

#define COL_BG     0x0841
#define COL_GREEN  0x3EF2   // Hexon website green (#3ddc97)
#define COL_AMBER  0xFD20
#define COL_BLUE   0x07FF
#define COL_VIOLET 0xB81F

// =============================================================
// 4. SHARED STATE
// =============================================================
enum State { S_IDLE, S_LISTEN, S_THINK, S_SPEAK, S_SQUINT, S_SLEEP };
volatile State state = S_IDLE;
volatile int audioLevel = 0;            // 0..100 while speaking, drives the mouth
volatile float temperature = NAN, humidity = NAN;
volatile int airRaw = 0;
volatile bool stuffy = false;
char noticeText[56] = "";
volatile uint32_t noticeUntil = 0;
uint32_t lastActivity = 0, squintUntil = 0;
bool bmeOk = false;
Adafruit_BME280 bme;
Adafruit_BMP280 bmp;
bool isBmp = false;
volatile bool timerRunning = false;
volatile uint32_t timerEndMs = 0, timerTotalMs = 1;
void handleCommand(const String& cmd);   // defined later

i2s_chan_handle_t rxCh = NULL, txCh = NULL;
uint8_t* recBuf = NULL;                  // 44-byte WAV header + PCM, lives in PSRAM
const size_t MAX_SAMPLES = (size_t)REC_MAX_MS * 16;       // 16 samples per ms at 16 kHz
const size_t MIN_SAMPLES = 8000;                          // 0.5 s

void setNotice(const char* t, uint32_t ms) {
  strncpy(noticeText, t, sizeof(noticeText) - 1);
  noticeText[sizeof(noticeText) - 1] = 0;
  noticeUntil = millis() + ms;
}

// =============================================================
// 5. FACE (runs in its own task on core 0, so it keeps animating during network waits)
// =============================================================
void pill(int x, int y, int w, int h, uint16_t col) {
  spr.fillRoundRect(x - w / 2, y - h / 2, w, h, min(w, h) / 2, col);
}

void drawFace() {
  uint32_t t = millis();
  State s = state;
  uint16_t col = stuffy ? COL_AMBER : COL_GREEN;
  spr.fillSprite(COL_BG);
  int cx1 = 98, cx2 = 222, cy = 100;
  bool blink = (t % 4300) < 140;

  switch (s) {
    case S_IDLE: {
      int ox = (int)(sin(t / 1100.0) * 10);
      int h = blink ? 6 : (stuffy ? 40 : 72);
      pill(cx1 + ox, cy, 46, h, col);
      pill(cx2 + ox, cy, 46, h, col);
      if (stuffy) spr.fillRoundRect(130, 175, 60, 6, 3, col);   // flat, tired mouth
      break;
    }
    case S_LISTEN: {
      pill(cx1, cy, 50, 100, COL_GREEN);
      pill(cx2, cy, 50, 100, COL_GREEN);
      int r = 18 + (int)((t / 60) % 14);
      spr.fillArc(8, cy, r, r + 4, 310, 360, COL_BLUE);
      spr.fillArc(8, cy, r, r + 4, 0, 50, COL_BLUE);
      spr.fillArc(312, cy, r, r + 4, 130, 230, COL_BLUE);
      break;
    }
    case S_THINK: {
      pill(cx1, 80, 34, 34, COL_GREEN);
      pill(cx2, 80, 34, 34, COL_GREEN);
      int active = (t / 300) % 3;
      for (int i = 0; i < 3; i++) spr.fillCircle(125 + i * 35, 175, 9, i == active ? COL_GREEN : 0x2104);
      break;
    }
    case S_SPEAK: {
      pill(cx1, 85, 46, 56, COL_GREEN);
      pill(cx2, 85, 46, 56, COL_GREEN);
      for (int i = 0; i < 5; i++) {
        float wob = fabs(sin(t / 90.0 + i * 1.3));
        int bh = 8 + (int)(wob * (10 + audioLevel * 0.5));
        spr.fillRoundRect(100 + i * 26, 175 - bh / 2, 14, bh, 5, COL_GREEN);
      }
      break;
    }
    case S_SQUINT: {
      spr.fillArc(cx1, cy + 25, 26, 38, 190, 350, COL_GREEN);
      spr.fillArc(cx2, cy + 25, 26, 38, 190, 350, COL_GREEN);
      break;
    }
    case S_SLEEP: {
      spr.fillRoundRect(cx1 - 26, 105, 52, 7, 3, 0x2965);
      spr.fillRoundRect(cx2 - 26, 105, 52, 7, 3, 0x2965);
      spr.setTextColor(0x6B4D);
      spr.setTextDatum(textdatum_t::middle_center);
      spr.setFont(&fonts::Font4);
      spr.drawString("z Z z", 160 + (int)(sin(t / 700.0) * 8), 60 + (int)(sin(t / 500.0) * 4));
      break;
    }
  }

  if (timerRunning && (s == S_IDLE || s == S_SLEEP || s == S_SQUINT)) {
    uint32_t now = millis();
    uint32_t left = timerEndMs > now ? timerEndMs - now : 0;
    char tl[20];
    snprintf(tl, sizeof(tl), "FOCUS %02lu:%02lu", (unsigned long)(left / 60000), (unsigned long)((left / 1000) % 60));
    spr.setFont(&fonts::Font4);
    spr.setTextDatum(textdatum_t::middle_center);
    spr.setTextColor(0xF800);
    spr.drawString(tl, 160, 165);
    int bw = (int)(280.0f * (timerTotalMs - left) / timerTotalMs);
    spr.fillRoundRect(20, 190, 280, 6, 3, 0x2104);
    if (bw > 0) spr.fillRoundRect(20, 190, bw, 6, 3, 0xF800);
  }
  spr.setFont(&fonts::Font2);
  spr.setTextDatum(textdatum_t::middle_center);
  if (millis() < noticeUntil) {
    spr.setTextColor(TFT_WHITE);
    spr.drawString(noticeText, 160, 205);
  } else if (s == S_IDLE || s == S_SLEEP) {
    char line[48];
    if (isnan(temperature)) snprintf(line, sizeof(line), "air %d", airRaw);
    else if (isnan(humidity)) snprintf(line, sizeof(line), "%.1f C   air %d", (float)temperature, airRaw);
    else snprintf(line, sizeof(line), "%.1f C   %d %%   air %d", (float)temperature, (int)humidity, airRaw);
    spr.setTextColor(stuffy ? COL_AMBER : 0x7BEF);
    spr.drawString(line, 160, 225);
  }
  spr.pushSprite(0, 0);
}

void faceTask(void*) {
  for (;;) { drawFace(); vTaskDelay(pdMS_TO_TICKS(40)); }
}

void bootText(const char* a, const char* b = "") {
  tft.fillScreen(COL_BG);
  tft.setTextColor(TFT_WHITE);
  tft.setTextSize(2);
  tft.setCursor(10, 20);  tft.print(a);
  tft.setCursor(10, 60);  tft.print(b);
}

// =============================================================
// 6. AUDIO (I2S)
// =============================================================
void audioBegin() {
  i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  ESP_ERROR_CHECK(i2s_new_channel(&cc, NULL, &rxCh));
  i2s_std_config_t rc = {
    .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(16000),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO),
    .gpio_cfg = {
      .mclk = I2S_GPIO_UNUSED, .bclk = (gpio_num_t)PIN_MIC_BCLK, .ws = (gpio_num_t)PIN_MIC_WS,
      .dout = I2S_GPIO_UNUSED, .din = (gpio_num_t)PIN_MIC_SD,
      .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false },
    },
  };
  rc.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;      // if the mic is silent, try I2S_STD_SLOT_RIGHT
  ESP_ERROR_CHECK(i2s_channel_init_std_mode(rxCh, &rc));

  i2s_chan_config_t cc2 = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
  ESP_ERROR_CHECK(i2s_new_channel(&cc2, &txCh, NULL));
  i2s_std_config_t tc = {
    .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(16000),   // the server sends 16 kHz mono PCM
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
    .gpio_cfg = {
      .mclk = I2S_GPIO_UNUSED, .bclk = (gpio_num_t)PIN_AMP_BCLK, .ws = (gpio_num_t)PIN_AMP_LRC,
      .dout = (gpio_num_t)PIN_AMP_DIN, .din = I2S_GPIO_UNUSED,
      .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false },
    },
  };
  ESP_ERROR_CHECK(i2s_channel_init_std_mode(txCh, &tc));
}

void put16(uint8_t* p, uint16_t v) { p[0] = v & 255; p[1] = v >> 8; }
void put32(uint8_t* p, uint32_t v) { p[0] = v & 255; p[1] = (v >> 8) & 255; p[2] = (v >> 16) & 255; p[3] = v >> 24; }
void writeWavHeader(uint8_t* b, uint32_t dataBytes) {
  memcpy(b, "RIFF", 4);  put32(b + 4, 36 + dataBytes);
  memcpy(b + 8, "WAVEfmt ", 8);  put32(b + 16, 16);  put16(b + 20, 1);  put16(b + 22, 1);
  put32(b + 24, 16000);  put32(b + 28, 32000);  put16(b + 32, 2);  put16(b + 34, 16);
  memcpy(b + 36, "data", 4);  put32(b + 40, dataBytes);
}

// Records until silence or REC_MAX_MS. Returns number of 16-bit samples stored after the WAV header.
size_t recordAudio() {
  static int32_t raw[320];                          // 20 ms
  int16_t* pcm = (int16_t*)(recBuf + 44);
  size_t got = 0, n = 0;
  i2s_channel_enable(rxCh);
  uint32_t t = millis();
  while (millis() - t < 150) i2s_channel_read(rxCh, raw, sizeof(raw), &got, 100);   // let the mic settle
  uint32_t t0 = millis(), lastVoice = t0;
  bool heard = false;
  while (n + 320 <= MAX_SAMPLES && millis() - t0 < (uint32_t)REC_MAX_MS + 500) {
    i2s_channel_read(rxCh, raw, sizeof(raw), &got, 100);
    int cnt = got / 4;
    if (cnt == 0) continue;
    int64_t sum = 0;
    for (int i = 0; i < cnt; i++) sum += (raw[i] >> MIC_SHIFT);
    int32_t mean = (int32_t)(sum / cnt);
    uint64_t acc = 0;
    for (int i = 0; i < cnt; i++) {
      int32_t v = (raw[i] >> MIC_SHIFT) - mean;
      if (v > 32767) v = 32767;
      if (v < -32768) v = -32768;
      pcm[n + i] = (int16_t)v;
      acc += (uint64_t)((int64_t)v * v);
    }
    n += cnt;
    int rms = (int)sqrt((double)(acc / cnt));
    if (rms > SILENCE_RMS) { heard = true; lastVoice = millis(); }
    if (heard && millis() - lastVoice > SILENCE_END_MS) break;
    if (!heard && millis() - t0 > 3500) break;      // nobody spoke
    if (digitalRead(PIN_TOUCH) == TOUCH_ACTIVE && millis() - t0 > 600 && heard) break;   // tap again = stop
  }
  i2s_channel_disable(rxCh);
  return heard ? n : 0;
}

// Reads raw 16 kHz mono 16-bit PCM from the server and plays it while it downloads.
void playStream(WiFiClient* s, int total) {
  static int16_t in16[1024];
  static int16_t out[2048];                         // stereo copy of 1024 samples
  uint8_t* in8 = (uint8_t*)in16;
  int have = 0, remaining = total;
  uint32_t lastData = millis();
  size_t w;
  state = S_SPEAK;
  i2s_channel_enable(txCh);
  while (remaining != 0 && (s->connected() || s->available()) && millis() - lastData < 8000) {
    int avail = s->available();
    if (avail <= 0) { delay(2); continue; }
    int want = min(avail, (int)sizeof(in16) - have);
    int got = s->readBytes(in8 + have, want);
    if (got <= 0) continue;
    lastData = millis();
    if (remaining > 0) remaining -= got;
    int nbytes = have + got;
    int ns = (nbytes & ~1) / 2;
    int peak = 0;
    for (int i = 0; i < ns; i++) {
      int v = in16[i];
      if (abs(v) > peak) peak = abs(v);
      int16_t o = (int16_t)(v * SPEAKER_VOLUME);
      out[2 * i] = o; out[2 * i + 1] = o;
    }
    audioLevel = min(100, peak / 150);
    i2s_channel_write(txCh, out, ns * 4, &w, 3000);
    if (nbytes & 1) { in8[0] = in8[nbytes - 1]; have = 1; } else have = 0;
  }
  memset(out, 0, sizeof(out));
  for (int i = 0; i < 4; i++) i2s_channel_write(txCh, out, sizeof(out), &w, 1000);   // short silence at the end
  i2s_channel_disable(txCh);
  audioLevel = 0;
}

// returns 0 = played an answer, 1 = server heard no "Hexon", -1 = error
int uploadAndPlay(size_t wavBytes) {
  if (WiFi.status() != WL_CONNECTED) { setNotice("No Wi-Fi", 3000); return -1; }
  HTTPClient http;
  http.setReuse(false);
  http.setConnectTimeout(5000);
  http.setTimeout(45000);
  http.begin(String(SERVER_URL) + "/talk");
  http.addHeader("Content-Type", "audio/wav");
  const char* keys[] = {"x-cmd"};
  http.collectHeaders(keys, 1);
  int code = http.POST(recBuf, wavBytes);
  Serial.printf("POST /talk -> %d\n", code);
  if (code != 200) {
    char m[40]; snprintf(m, sizeof(m), "Server error %d", code);
    setNotice(m, 4000);
    http.end();
    return -1;
  }
  int total = http.getSize();
  String cmd = http.header("x-cmd");
  if (total == 0) { http.end(); return 1; }
  playStream(http.getStreamPtr(), total);
  http.end();
  handleCommand(cmd);
  return 0;
}

// =============================================================
// 7. SENSORS, CLOUD AIR UPLOAD, CAMERA, SERVOS, LEDS
// =============================================================
void readSensors() {
#if ENABLE_BME280
  if (bmeOk) {
    if (isBmp) { temperature = bmp.readTemperature() + TEMP_OFFSET_C; humidity = NAN; }
    else { temperature = bme.readTemperature() + TEMP_OFFSET_C; humidity = bme.readHumidity(); }
  }
#endif
#if ENABLE_MQ
  long sum = 0;
  for (int i = 0; i < 16; i++) sum += analogRead(PIN_MQ);
  airRaw = sum / 16;
  stuffy = (millis() > MQ_WARMUP_MS) && (airRaw > STUFFY_THRESHOLD);
#endif
}

void uploadAir() {
  if (strlen(THINGSPEAK_WRITE_KEY) == 0 ||
      WiFi.status() != WL_CONNECTED) {
    Serial.println("ThingSpeak: Wi-Fi disconnected or key missing");
    return;
  }

  HTTPClient h;
  h.setConnectTimeout(5000);
  h.setTimeout(5000);

  String url = String("http://api.thingspeak.com/update?api_key=")
               + THINGSPEAK_WRITE_KEY
               + "&field1=" + airRaw;

  if (!isnan(temperature))
    url += "&field2=" + String((float)temperature, 1);

  if (!isnan(humidity))
    url += "&field3=" + String((float)humidity, 0);

  h.begin(url);

  int code = h.GET();
  String response = h.getString();

  Serial.printf("ThingSpeak HTTP: %d\n", code);
  Serial.printf("ThingSpeak response: %s\n", response.c_str());

  h.end();
}

void takePhoto() {
#if ENABLE_CAMERA
  setNotice("Taking photo...", 3000);
  HTTPClient h;
  h.setConnectTimeout(3000);
  h.setTimeout(10000);
  h.begin(String("http://") + CAM_IP + "/snap");
  int c = h.GET();
  h.end();
  if (c == 200) {
    Serial.printf("Photo ready: http://%s/last.jpg\n", CAM_IP);
    setNotice("Photo saved (see camera /last.jpg)", 6000);
  } else {
    Serial.printf("Camera error %d\n", c);
    setNotice("Camera not reachable", 4000);
  }
#else
  setNotice("Camera is switched off", 3000);
#endif
}

void headMove(int pan, int tilt) {
#if ENABLE_SERVOS
  panServo.write(constrain(pan, PAN_MIN, PAN_MAX));
#if ENABLE_TILT
  tiltServo.write(constrain(tilt, TILT_MIN, TILT_MAX));
#endif
#endif
}

void ledsShow(uint8_t r, uint8_t g, uint8_t b) {
#if ENABLE_LEDS
  for (int i = 0; i < NUM_LEDS; i++) strip.setPixelColor(i, strip.Color(r, g, b));
  strip.show();
#endif
}

// reacts when the face state changes
void onStateChange(State s) {
  if (s == S_LISTEN) { ledsShow(0, 0, 255); headMove(90, 90); }
  else if (s == S_THINK) { ledsShow(120, 0, 200); headMove(90, 80); }
  else if (s == S_SPEAK) { ledsShow(0, 200, 200); headMove(90, 90); }
  else if (s == S_SQUINT) { ledsShow(0, 255, 0); }
  else if (s == S_SLEEP) { ledsShow(0, 0, 0); }
  else { if (stuffy) ledsShow(255, 100, 0); else ledsShow(0, 80, 0); }
}

void beep(int times) {
  static int16_t b[320];
  size_t w; float ph = 0;
  i2s_channel_enable(txCh);
  for (int k = 0; k < times; k++) {
    for (int blk = 0; blk < 40; blk++) {
      for (int i = 0; i < 320; i += 2) {
        int16_t v = (int16_t)(sinf(ph) * 2700);
        ph += 2 * 3.14159265f * 880.0f / 16000.0f;
        b[i] = v; b[i + 1] = v;
      }
      i2s_channel_write(txCh, b, sizeof(b), &w, 1000);
    }
    memset(b, 0, sizeof(b));
    for (int blk = 0; blk < 8; blk++) i2s_channel_write(txCh, b, sizeof(b), &w, 1000);
  }
  i2s_channel_disable(txCh);
}

void startTimer(int mins) {
  timerTotalMs = (uint32_t)mins * 60000UL;
  timerEndMs = millis() + timerTotalMs;
  timerRunning = true;
  setNotice("Focus timer started", 3000);
}
void stopTimer() { timerRunning = false; setNotice("Timer stopped", 3000); }

void handleCommand(const String& cmd) {
  if (cmd.startsWith("timer:")) {
    int m = cmd.substring(6).toInt();
    if (m > 0) startTimer(m); else stopTimer();
  }
}

// =============================================================
// 8. ONE CONVERSATION TURN
// =============================================================
void voiceTurn() {
  lastActivity = millis();
  state = S_LISTEN;
  size_t n = recordAudio();
  if (n < MIN_SAMPLES) { setNotice("I did not hear you", 2500); state = S_IDLE; return; }
  writeWavHeader(recBuf, n * 2);
  state = S_THINK;
  int r = uploadAndPlay(44 + n * 2);
  if (r == 0) { state = S_SQUINT; squintUntil = millis() + 1200; }
  else if (r == 1) { setNotice("Say \"Hexon\" first", 3000); state = S_IDLE; }
  else state = S_IDLE;
  lastActivity = millis();
}

void onShortTap() {
  lastActivity = millis();
  if (state == S_SLEEP) { state = S_IDLE; return; }     // first tap only wakes up
  if (state == S_IDLE) voiceTurn();
}

void onLongPress() {
  lastActivity = millis();
  if (state == S_SLEEP) state = S_IDLE;
  takePhoto();
}

void handleTouch() {
  static bool down = false;
  static uint32_t downAt = 0;
  bool d = (digitalRead(PIN_TOUCH) == TOUCH_ACTIVE);
  if (d && !down) { down = true; downAt = millis(); }
  if (!d && down) {
    down = false;
    uint32_t held = millis() - downAt;
    if (held >= 3000) { lastActivity = millis(); if (timerRunning) stopTimer(); else startTimer(25); }
    else if (held >= LONG_PRESS_MS) onLongPress();
    else if (held >= 30) onShortTap();
  }
}

// =============================================================
// WEB DASHBOARD LINK (added): the dashboard talks to Hexon on port 80
// =============================================================
WebServer web(80);

void sendJson(const String& body) {
  web.sendHeader("Access-Control-Allow-Origin", "*");
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "application/json", body);
}

void webStatus() {
  const char* names[] = {"idle", "listen", "think", "speak", "squint", "sleep"};
  uint32_t now = millis(), end = timerEndMs;
  uint32_t left = (timerRunning && end > now) ? (end - now) / 1000 : 0;
  String j = String("{\"state\":\"") + names[state] + "\"";
  j += ",\"temp\":" + (isnan(temperature) ? String("null") : String((float)temperature, 1));
  j += ",\"hum\":" + (isnan(humidity) ? String("null") : String((float)humidity, 0));
  j += ",\"air\":" + String((int)airRaw);
  j += String(",\"stuffy\":") + (stuffy ? "true" : "false");
  j += ",\"left\":" + String(left);
  j += ",\"total\":" + String(timerTotalMs / 1000);
  j += String(",\"camera\":") + (ENABLE_CAMERA ? "true" : "false");
  j += String(",\"camIp\":\"") + CAM_IP + "\"}";
  sendJson(j);
}

void webTimer() {                       // /timer?min=25 starts, /timer?min=0 stops
  if (!web.hasArg("min")) { sendJson("{\"ok\":false}"); return; }
  int m = constrain((int)web.arg("min").toInt(), 0, 180);
  handleCommand("timer:" + String(m));
  sendJson("{\"ok\":true}");
}

void webPhoto() { takePhoto(); sendJson("{\"ok\":true}"); }

void webTask(void*) {                   // own task, so it answers while Hexon is listening or speaking
  for (;;) { web.handleClient(); vTaskDelay(pdMS_TO_TICKS(10)); }
}

void webBegin() {
  if (MDNS.begin("hexon")) MDNS.addService("http", "tcp", 80);
  web.on("/status", webStatus);
  web.on("/timer", webTimer);
  web.on("/photo", webPhoto);
  web.begin();
  xTaskCreatePinnedToCore(webTask, "web", 8192, NULL, 1, NULL, 0);
  Serial.printf("Dashboard link: http://%s  (or http://hexon.local)\n", WiFi.localIP().toString().c_str());
}

// =============================================================
// 9. SETUP AND LOOP
// =============================================================
void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n=== HEXON starting ===");
  Serial.printf("Camera:%s  Servos:%s  Tilt:%s  LEDs:%s\n", ENABLE_CAMERA ? "ON" : "off", ENABLE_SERVOS ? "ON" : "off",
                ENABLE_TILT ? "ON" : "off", ENABLE_LEDS ? "ON" : "off");
  pinMode(PIN_TOUCH, INPUT);
  analogReadResolution(12);
  analogSetPinAttenuation(PIN_MQ, ADC_11db);

  tft.init();
  tft.setRotation(TFT_ROTATION);
  bootText("Hexon starting", "");

  if (!psramFound()) { Serial.println("NO PSRAM: set Tools > PSRAM > QSPI PSRAM"); bootText("NO PSRAM", "Set QSPI PSRAM"); while (true) delay(1000); }
  recBuf = (uint8_t*)ps_malloc(44 + MAX_SAMPLES * 2 + 1024);
  spr.setPsram(true);
  spr.setColorDepth(16);
  if (!spr.createSprite(tft.width(), tft.height())) { Serial.println("Sprite failed"); bootText("Sprite failed", ""); while (true) delay(1000); }
  if (!recBuf) { Serial.println("recBuf failed"); while (true) delay(1000); }

#if ENABLE_BME280
  Wire.begin(PIN_SDA, PIN_SCL);
  bmeOk = bme.begin(0x76) || bme.begin(0x77);
  if (!bmeOk) { isBmp = bmp.begin(0x76) || bmp.begin(0x77); bmeOk = isBmp; }
  Serial.println(bmeOk ? (isBmp ? "BMP280 ok (no humidity)" : "BME280 ok") : "Temp sensor NOT found");
#endif
#if ENABLE_LEDS
  strip.begin(); strip.setBrightness(LED_BRIGHTNESS); strip.show();
#endif
#if ENABLE_SERVOS
  ESP32PWM::allocateTimer(0); ESP32PWM::allocateTimer(1);
  panServo.setPeriodHertz(50); panServo.attach(PIN_PAN, 500, 2400);
#if ENABLE_TILT
  tiltServo.setPeriodHertz(50); tiltServo.attach(PIN_TILT, 500, 2400);
#endif
  headMove(90, 90);
#endif

  bootText("Wi-Fi...", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) delay(300);
  WiFi.setSleep(false);
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("Wi-Fi ok, IP %s\n", WiFi.localIP().toString().c_str());
    bootText("Wi-Fi OK", WiFi.localIP().toString().c_str());
  } else {
    Serial.println("Wi-Fi FAILED (2.4 GHz? name/password?)");
    bootText("Wi-Fi FAILED", "2.4 GHz only");
  }
  delay(1500);

  audioBegin();
  readSensors();
  lastActivity = millis();
  state = S_IDLE;
  xTaskCreatePinnedToCore(faceTask, "face", 8192, NULL, 1, NULL, 0);
  webBegin();
  Serial.println("Ready. Tap the pad, then say: Hexon, how is the air?");
}

void loop() {
  static State lastState = (State)-1;
  static uint32_t lastSensor = 0, lastUpload = 0, lastWifiTry = 0;

  handleTouch();

  if (state != lastState) { lastState = state; onStateChange(state); }
  if (state == S_SQUINT && millis() > squintUntil) state = S_IDLE;
  if (state == S_IDLE && millis() - lastActivity > SLEEP_AFTER_MS) state = S_SLEEP;
  if (timerRunning && millis() >= timerEndMs) {
    timerRunning = false;
    lastActivity = millis();
    if (state == S_SLEEP) state = S_IDLE;
    setNotice("Timer done!", 8000);
    beep(3);
  }

  if (millis() - lastSensor > 2000) { lastSensor = millis(); readSensors(); }
  if ((state == S_IDLE || state == S_SLEEP) && millis() - lastUpload > 20000) { lastUpload = millis(); uploadAir(); }

  if (WiFi.status() != WL_CONNECTED && millis() - lastWifiTry > 10000) { lastWifiTry = millis(); WiFi.reconnect(); }
  delay(5);
}
