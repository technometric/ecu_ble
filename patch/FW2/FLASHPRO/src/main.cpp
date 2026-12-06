#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

// R48: a true blocked tick lets CPU1 idle run; a scheduler yield alone
// need not run a lower-priority idle task. Loop-task background work only.
// Never call from ISR, timer callback, critical section, or wire exchange.
static inline void fpBackgroundCooperate() {
    static TickType_t last = 0;
    const TickType_t period = pdMS_TO_TICKS(20);
    const TickType_t now = xTaskGetTickCount();
    if (TickType_t(now - last) >= (period ? period : TickType_t(1))) {
        vTaskDelay(1);
        last = xTaskGetTickCount();
    }
}

// SS34 R2: reserve stack before Arduino creates loopTask.
#ifdef SET_LOOP_TASK_STACK_SIZE
SET_LOOP_TASK_STACK_SIZE(24 * 1024);
#else
size_t getArduinoLoopTaskStackSize(void) { return 24 * 1024; }
#endif
static void fpStackReport(const char* stage) {
    Serial.printf("[STACK] %s HWM=%lu bytes HEAP=%lu\n", stage,
        (unsigned long)uxTaskGetStackHighWaterMark(nullptr),
        (unsigned long)ESP.getFreeHeap());
}

#include <driver/gpio.h>
#include <driver/uart.h>
#include <driver/twai.h>
#include <esp_mac.h>
#include <esp_gap_bt_api.h>
#include <atomic>
#include <BluetoothSerial.h>
#include <esp_arduino_version.h>
// V27: choose the BluetoothSerial API matching the Arduino ESP32 core.
#if ESP_ARDUINO_VERSION_MAJOR >= 4
#define FP_BT_MODERN_API 1
#else
#define FP_BT_MODERN_API 0
#include <esp_spp_api.h>
#endif
#include <ArduinoJson.h>
#include <Update.h>
#include <SPIFFS.h>
#include <Preferences.h> // R44 recovery registry, separate from staging SPIFFS
#include <esp_partition.h>
#include <esp_timer.h>
#include <Wire.h>
#include <mbedtls/base64.h>
// V26: self-contained SHA-256 streaming implementation (FIPS 180-4).
// No dependency on ESP-IDF's optional mbedTLS SHA-256 headers or symbols.
// The digest is identical to standard SHA-256, not a replacement checksum.
#include <stdint.h>
#include <stddef.h>
#include <string.h>
struct FPSha256 {
    uint32_t h[8];
    uint64_t total;
    size_t used;
    uint8_t buffer[64];
};
static uint32_t fpShaRor(uint32_t v, unsigned n) { return (v >> n) | (v << (32 - n)); }
static void fpShaTransform(FPSha256* ctx, const uint8_t* data) {
    static const uint32_t k[64] = {
        0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
        0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
        0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
        0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
        0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
        0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
        0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
        0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
    };
    uint32_t w[64];
    for (unsigned i=0;i<16;++i) {
        const uint8_t* p=data+4*i;
        w[i]=(uint32_t(p[0])<<24)|(uint32_t(p[1])<<16)|(uint32_t(p[2])<<8)|uint32_t(p[3]);
    }
    for (unsigned i=16;i<64;++i) {
        uint32_t x=w[i-15], y=w[i-2];
        w[i]=w[i-16]+(fpShaRor(x,7)^fpShaRor(x,18)^(x>>3))+w[i-7]+(fpShaRor(y,17)^fpShaRor(y,19)^(y>>10));
    }
    uint32_t a=ctx->h[0],b=ctx->h[1],c=ctx->h[2],d=ctx->h[3],e=ctx->h[4],f=ctx->h[5],g=ctx->h[6],h=ctx->h[7];
    for (unsigned i=0;i<64;++i) {
        uint32_t t1=h+(fpShaRor(e,6)^fpShaRor(e,11)^fpShaRor(e,25))+((e&f)^(~e&g))+k[i]+w[i];
        uint32_t t2=(fpShaRor(a,2)^fpShaRor(a,13)^fpShaRor(a,22))+((a&b)^(a&c)^(b&c));
        h=g;g=f;f=e;e=d+t1;d=c;c=b;b=a;a=t1+t2;
    }
    ctx->h[0]+=a;ctx->h[1]+=b;ctx->h[2]+=c;ctx->h[3]+=d;
    ctx->h[4]+=e;ctx->h[5]+=f;ctx->h[6]+=g;ctx->h[7]+=h;
}
static void fpShaInit(FPSha256* ctx) { memset(ctx,0,sizeof(*ctx)); }
static int fpShaStart(FPSha256* ctx) {
    static const uint32_t initial[8]={0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u};
    fpShaInit(ctx);memcpy(ctx->h,initial,sizeof(initial));return 0;
}
static int fpShaUpdate(FPSha256* ctx,const uint8_t* data,size_t len) {
    if(len==0)return 0;
    if(!data || uint64_t(len)> (UINT64_MAX/8u)-ctx->total)return -1;
    ctx->total+=len;
    while(len) {
        if(ctx->used==0 && len>=64) {fpShaTransform(ctx,data);data+=64;len-=64;continue;}
        size_t n=64-ctx->used;if(n>len)n=len;
        memcpy(ctx->buffer+ctx->used,data,n);ctx->used+=n;data+=n;len-=n;
        if(ctx->used==64){fpShaTransform(ctx,ctx->buffer);ctx->used=0;}
    }
    return 0;
}
static int fpShaFinish(FPSha256* ctx,uint8_t* digest) {
    if(!digest)return -1;
    const uint64_t bits=ctx->total*8u;
    ctx->buffer[ctx->used++]=0x80;
    if(ctx->used>56) {memset(ctx->buffer+ctx->used,0,64-ctx->used);fpShaTransform(ctx,ctx->buffer);ctx->used=0;}
    memset(ctx->buffer+ctx->used,0,56-ctx->used);
    for(unsigned i=0;i<8;++i)ctx->buffer[63-i]=uint8_t(bits>>(8*i));
    fpShaTransform(ctx,ctx->buffer);
    for(unsigned i=0;i<8;++i)for(unsigned j=0;j<4;++j)digest[4*i+j]=uint8_t(ctx->h[i]>>(24-8*j));
    return 0;
}
static void fpShaFree(FPSha256* ctx) {fpShaInit(ctx);}

// ==========================================
// KONFIGURASI PIN, VERSI, CHIP ID & MODE BENCH
// ==========================================
#define FIRMWARE_VERSION        "0.0.1.5"
#define BT_DEVICE_NAME          "FLASHPRO"

// Set ke 'false' agar membaca ECU fisik asli via interface K-Line non-inverting.
// Hanya ubah ke 'true' jika sedang mengetes UI Android di meja tanpa motor.
#define ENABLE_BENCH_SIMULATION false

#define KLINE_RX_PIN            16
#define KLINE_TX_PIN            17
#define YMH_KLINE_RX_PIN        KLINE_RX_PIN
#define YMH_KLINE_TX_PIN        KLINE_TX_PIN
#define I2C_SDA_PIN             21
#define I2C_SCL_PIN             22
#define LED_STATUS_PIN          2
#define LED_TX_RX_PIN           4  // ESP32 D4 = GPIO4, active HIGH
// R59: four-key OLED board. 3V3 -> 1K series -> switch -> GPIO.
// Internal pull-down sets the released state; press is HIGH.
#define BTN_UP_PIN              25 // K1
#define BTN_DOWN_PIN            26 // K2
#define BTN_ENTER_PIN           27 // K3
#define BTN_BACK_PIN            23 // K4
#define OBD_CAN_TX_PIN 32
#define OBD_CAN_RX_PIN 33 // SN65HVD230 3.3V RXD

BluetoothSerial SerialBT;
HardwareSerial KLineSerial(2); // Shared physical K-Line
HardwareSerial& YamahaKLineSerial = KLineSerial; // One UART driver only

// SS34 interface: cathode -> TX; anode -> RX + LV channel.
// External pull-up on LV, protected automotive interface on HV.
// The diode decouples push-pull UART TX when ECU pulls the bus LOW.
// Shared UART2 GPIO16/17; retain Bluetooth SPP protocol.
// Optional Honda session command from supplemental main.cpp; default OFF
// to preserve the original ECU handshake until bench compatibility is proven.
#ifndef FP_SS34_HONDA_EXPLICIT_SESSION
#define FP_SS34_HONDA_EXPLICIT_SESSION 0
#endif
static constexpr uint32_t FP_KLINE_BAUD = 10400;
static void fpKlineIdlePins(int tx, int rx) {
    pinMode(rx, INPUT); // external LV pull-up; no 12 V on GPIO
    gpio_set_level(static_cast<gpio_num_t>(tx), 1); // preload output latch
    pinMode(tx, OUTPUT);
    digitalWrite(tx, HIGH); // release diode-coupled bus
}
static bool fpKlineIdleOk(int rx, const char* tag) {
    if (digitalRead(rx) == HIGH) return true;
    Serial.printf("[%s] RX_IDLE_LOW GPIO=%d; check pull-up/interface/GND\n", tag, rx);
    return false;
}
static void fpKlineBegin(HardwareSerial& port, int rx, int tx) {
    port.begin(FP_KLINE_BAUD, SERIAL_8N1, rx, tx, false);
}
// Independent TX/RX activity LED. No delay or GPIO toggling on the protocol path.
// The ESP timer task services the LED even when loop() is busy flashing an ECU.
static std::atomic<bool> fpLedActivityPending{false};
static esp_timer_handle_t fpLedActivityTimer = nullptr;
static std::atomic<bool> fpBtLedPaired{false};
static std::atomic<bool> fpLedTimerRunning{false};
// R36: LED indicates stored Classic Bluetooth bonding, not the SPP link.
// Active HIGH. Paired: 4.6 s OFF, ON 100 ms, OFF 150 ms, ON 100 ms, OFF 50 ms.
static bool fpBtLedLevel(bool paired, uint64_t elapsedUs) {
    if (!paired) return (elapsedUs / 150000u) % 2u == 0u;
    const uint64_t t = elapsedUs % 5000000u;
    return (t >= 4600000u && t < 4700000u) || (t >= 4850000u && t < 4950000u);
}
static void fpBtLedTick(int64_t now) {
    static bool initialized = false, previousPaired = false, previousLevel = false;
    static int64_t phaseStart = 0;
    const bool paired = fpBtLedPaired.load(std::memory_order_relaxed);
    const bool changed = !initialized || paired != previousPaired;
    if (changed) { phaseStart = now; previousPaired = paired; }
    const bool level = fpBtLedLevel(paired, uint64_t(now - phaseStart));
    if (changed || level != previousLevel) {
        digitalWrite(LED_STATUS_PIN, level ? HIGH : LOW);
        previousLevel = level;
    }
    initialized = true;
}
static void fpBtLedSet(bool paired) {
    fpBtLedPaired.store(paired, std::memory_order_relaxed);
    if (!fpLedTimerRunning.load(std::memory_order_relaxed))
        digitalWrite(LED_STATUS_PIN, paired ? LOW : HIGH);
}
// Poll only in setup/loop, not from ESP timer or Bluetooth callbacks.
// Keep the last known state on API failure; do not alter the bond database.
static bool fpBtBondReady = false;
static int fpBtBondCount = -1;
static bool fpBtBondReadError = false;
static uint32_t fpBtBondPollAt = 0;
static void fpBtBondPoll(bool force = false) {
    if (!fpBtBondReady) return;
    const uint32_t now = millis();
    if (!force && uint32_t(now - fpBtBondPollAt) < 500u) return;
    fpBtBondPollAt = now;
    const int count = esp_bt_gap_get_bond_device_num();
    if (count < 0) {
        if (!fpBtBondReadError) Serial.printf("[BT BOND] query failed rc=%d; retaining last LED state\n", count);
        fpBtBondReadError = true;
        return;
    }
    if (count != fpBtBondCount || fpBtBondReadError) {
        Serial.printf("[BT BOND] count=%d paired=%d LED=%s\n", count, int(count > 0), count > 0 ? "DOUBLE_BLINK" : "FAST_BLINK");
        fpBtBondCount = count;
    }
    fpBtBondReadError = false;
    fpBtLedSet(count > 0);
}
static void fpBtBondStart(bool ready) {
    fpBtBondReady = ready;
    if (ready) fpBtBondPoll(true);
    else fpBtLedSet(false);
}
static inline void fpLedActivity() {
    fpLedActivityPending.store(true, std::memory_order_relaxed);
}
static void fpLedActivityTick(void*) {
    static bool lit = false;
    static int64_t nextChangeUs = 0;
    const int64_t now = esp_timer_get_time();
    fpBtLedTick(now);
    if (now < nextChangeUs) return;
    if (lit) {
        digitalWrite(LED_TX_RX_PIN, LOW);
        lit = false;
        nextChangeUs = now + 40000; // visible OFF gap during continuous traffic
    } else if (fpLedActivityPending.exchange(false, std::memory_order_relaxed)) {
        digitalWrite(LED_TX_RX_PIN, HIGH);
        lit = true;
        nextChangeUs = now + 60000;
    }
}
static void fpLedActivityBegin() {
    pinMode(LED_TX_RX_PIN, OUTPUT);
    digitalWrite(LED_TX_RX_PIN, LOW);
    esp_timer_create_args_t args = {};
    args.callback = fpLedActivityTick;
    args.dispatch_method = ESP_TIMER_TASK;
    args.name = "txrx_led";
    esp_err_t rc = esp_timer_create(&args, &fpLedActivityTimer);
    if (rc == ESP_OK) {
        rc = esp_timer_start_periodic(fpLedActivityTimer, 10000);
        if (rc != ESP_OK) {
            esp_timer_delete(fpLedActivityTimer);
            fpLedActivityTimer = nullptr;
        }
    }
    if (rc != ESP_OK) {
        Serial.printf("[LED TX/RX] timer unavailable rc=%d; communication unaffected\n", int(rc));
    } else {
        fpLedTimerRunning.store(true, std::memory_order_relaxed);
        Serial.println("[LED TX/RX] GPIO4 active HIGH, K-Line + Bluetooth SPP");
        Serial.println("[LED BT] GPIO2 active HIGH; waiting 150/150ms; bonded double blink every 5s");
    }
}
static inline size_t fpLedKlineWrite(const uint8_t* data, size_t len) {
    const size_t n = KLineSerial.write(data, len);
    if (n) fpLedActivity();
    return n;
}
static inline size_t fpLedKlineWrite(uint8_t data) {
    const size_t n = KLineSerial.write(data);
    if (n) fpLedActivity();
    return n;
}
static inline int fpLedKlineRead() {
    const int v = KLineSerial.read();
    if (v >= 0) fpLedActivity();
    return v;
}

// V32: Yamaha activity uses the same GPIO4 LED but never accesses Honda UART2.
static inline size_t fpLedYmhWrite(const uint8_t* data, size_t len) {
    const size_t n = YamahaKLineSerial.write(data, len);
    if (n) fpLedActivity();
    return n;
}
static inline int fpLedYmhRead() {
    const int v = YamahaKLineSerial.read();
    if (v >= 0) fpLedActivity();
    return v;
}

static std::atomic<uint32_t> fpBtEpoch{0};
static inline void fpBtLinkChanged() {
    fpBtEpoch.fetch_add(1, std::memory_order_relaxed);
}
#if !FP_BT_MODERN_API
static void fpBtEvent(esp_spp_cb_event_t event,esp_spp_cb_param_t*) {
    if(event==ESP_SPP_SRV_OPEN_EVT || event==ESP_SPP_CLOSE_EVT) {
        fpBtLinkChanged();
    }
}
#endif
// Keep the SPP stream and existing session-boundary handling on both APIs.
static bool fpBtBegin() {
#if FP_BT_MODERN_API
    const auto status = SerialBT.begin(BT_DEVICE_NAME);
    if (!static_cast<bool>(status)) {
        Serial.printf("[BT API 4.x] begin failed: %s\n", status.toString());
        return false;
    }
    const auto opened = SerialBT.onConnect([](const BTAddress&) { fpBtLinkChanged(); });
    const auto closed = SerialBT.onDisconnect([](const BTAddress&) { fpBtLinkChanged(); });
    if (!static_cast<bool>(opened) || !static_cast<bool>(closed)) {
        Serial.println("[BT API 4.x] callback registration failed; SPP stopped");
        SerialBT.end();
        return false;
    }
    Serial.println("[BT API] 4.x BTStatus + onConnect/onDisconnect");
    return true;
#else
    const esp_err_t rc = SerialBT.register_callback(fpBtEvent);
    if (rc != ESP_OK) {
        Serial.printf("[BT API legacy] callback registration failed rc=%d\n", int(rc));
        return false;
    }
    const bool ok = static_cast<bool>(SerialBT.begin(BT_DEVICE_NAME));
    if (ok) Serial.println("[BT API] legacy SPP callback");
    return ok;
#endif
}


// ==========================================
// DATABASE PEMETAAN ECM ID HONDA (KEIHIN & SHINDENGEN)
// ==========================================
struct HondaEcuInfo {
    const char* hexId;      // 5-Byte ECM ID (10 karakter Hex)
    const char* partNumber; // Kode Part Resmi Honda
    const char* modelName;  // Nama Motor
    int sizeKB;             // Ukuran File BIN (48 / 64 KB)
    int vendor;             // 1 = Keihin, 2 = Shindengen
};

const HondaEcuInfo HONDA_ECU_DB[] = {
    // --- VARIO SERIES ---
    {"0104832101", "38770-K59-A71", "VARIO 150 ESP (2015-2017)",     64, 1},
    {"0104832201", "38770-K59-A72", "VARIO 150 ESP (2015-2017)",     64, 1},
    {"0105372101", "38770-K59-N11", "VARIO 150 NEW KEYLESS",         64, 1},
    {"0104822101", "38770-K60-B61", "VARIO 125 ESP (2015-2017)",     64, 1},
    {"0105362101", "38770-K60-B71", "VARIO 125 NEW (2018+)",         64, 1},
    {"0103392101", "38770-KZR-601", "VARIO 125 OLD TECHNO",          48, 1},

    // --- BEAT & SCOOPY SERIES ---
    {"0104352101", "38770-K25-601", "BEAT FI / SCOOPY FI (NON-ESP)", 48, 2},
    {"0104802101", "38770-K44-V01", "BEAT ESP / POP (2015-2016)",    48, 2},
    {"0105132101", "38770-K81-N11", "BEAT ESP ECO (2016-2019)",      48, 2},
    {"0105672101", "38770-K1A-N11", "BEAT DELUXE / GENIO (KOJ)",     64, 2},
    {"0105142101", "38770-K93-N01", "SCOOPY ESP RING 12 (2017+)",    48, 2},
    {"0105782101", "38770-K2F-N11", "SCOOPY PRESTIGE / STYLISH",     64, 2},

    // --- PCX & ADV SERIES ---
    {"0105332101", "38770-K97-N01", "PCX 150 LOKAL (2018-2020)",     64, 1},
    {"0105812101", "38770-K1Z-N21", "PCX 160 (2021+)",               64, 1},
    {"0105582101", "38770-K0W-N01", "ADV 150 (2019-2021)",           64, 1},

    // --- SPORT / CUB SERIES ---
    {"0104912101", "38770-K56-N01", "SONIC 150R / SUPRA GTR",        64, 1},
    {"0104922101", "38770-K15-921", "CB150R STREETFIRE (K15G)",      64, 1},
    {"0105022101", "38770-K45-N41", "CBR150R LED (K45G)",            64, 1},
    {"0105292101", "38770-K84-901", "CRF 150L",                      64, 1}
};

// Imported 417 source profiles; only supported and matching images may be programmed.
struct FPProfile { const char* id; const char* part; const char* model; const char* mcu; const char* vendor; uint32_t size, base; int32_t idOffset; uint8_t mode; };
static const FPProfile FP_PROFILES[]={
 {"0100020202", "38770-MEE-612", "CBR 600 RR", "M32R", "", 262144, 0, -1, 3},
 {"0100020203", "38770-MEE-613", "CBR 600 RR", "M32R", "", 262144, 0, -1, 3},
 {"0100020302", "38770-MEE-622", "CBR 600 RR", "M32R", "", 262144, 0, -1, 3},
 {"01000F0102", "38770-MEL-643", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"01000F0202", "38770-MEL-613", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"01000F0302", "38770-MEL-622", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"01001A0101", "38770-MEL-D01", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"01001B0101", "38770-MEE-D01", "CBR 600 RR", "M32R", "", 262144, 0, -1, 3},
 {"01001B0301", "38770-MEE-F02", "CBR 600 RR", "M32R", "", 262144, 0, -1, 3},
 {"01001B0401", "38770-MEE-A02", "CBR 600 RR", "M32R", "", 262144, 0, -1, 3},
 {"01002B0101", "38770-MEL-D21", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"01002B0301", "38770-MEL-F21", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"01002B0401", "38770-MEL-A21", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"01002B0402", "38770-MEL-A22", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"01002B0502", "38770-MEL-L22", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"01002D0F01", "38770-KTM-781", "SUPRA X ANF", "R8C", "Keihin", 32768, 0, 31956, 1},
 {"0100300101", "38770-MFA-D03", "CBF 1000", "M32R", "", 262144, 0, -1, 3},
 {"0100330103", "38770-MFJ-D04", "CBR 600 RR", "M32R", "", 262144, 0, 163171, 3},
 {"0100330171", "38770-N1A-D00", "CBR 600 RR HRC", "M32R", "", 262144, 0, -1, 3},
 {"0100330302", "38770-MFJ-F03", "CBR 600 RR", "M32R", "", 262144, 0, 163171, 3},
 {"0100450103", "38770-KTW-903", "SH 300", "", "", 57344, 0, -1, 0},
 {"01004C0601", "38770-MFM-702", "CB 400", "M32R", "", 262144, 0, -1, 3},
 {"01004C0701", "38770-MFM-651", "CB 400", "M32R", "", 262144, 0, -1, 3},
 {"01005E0103", "38770-MFL-644", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"01005E0301", "38770-MFL-622", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"01005E0401", "38770-MFL-671", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"01005E0503", "38770-MFL-773", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"01005E0601", "38770-MFL-702", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"01005EFD74", "38770-NLR-B31", "CBR 1000 RR HRC", "M32R", "", 262144, 0, -1, 3},
 {"01005F0F01", "38770-KVL-N21", "SUPRA X ANF", "H8C", "Keihin", 32768, 0, 31956, 2},
 {"01006A0101", "38770-MFN-D01", "CB 1000 R", "M32R", "", 262144, 0, -1, 3},
 {"01006A0301", "38770-MFN-F01", "CB 1000 R", "M32R", "", 262144, 0, -1, 3},
 {"01006B0801", "38770-GFM-601", "SCR 110", "H8", "", 57344, 0, -1, 2},
 {"01006D1101", "38770-GGE-941", "LEAD 110", "H8", "", 57344, 0, -1, 2},
 {"01007B0101", "38770-MFR-642", "VT 1300", "", "", 262144, 0, -1, 0},
 {"01007C0102", "38770-MFJ-D42", "CBR 600 RR", "M32R", "", 262144, 0, -1, 3},
 {"01008F0101", "38770-MFT-642", "FJS 400 Silver Wing", "", "", 262144, 0, -1, 0},
 {"01009C0101", "38770-MEW-D41", "DEAUVILLE 700", "", "", 262144, 0, -1, 0},
 {"0100AA0301", "38770-MGE-623", "VFR 1200", "SH705", "", 1048576, 0, -1, 0},
 {"0100B00102", "38770-MFL-761", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"0100B00301", "38770-MFL-741", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"0100B00401", "38770-MFL-691", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"0100B00501", "38770-MFL-861", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"0100B00601", "38770-MFL-J41", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"0100B00801", "38770-MFL-871", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"0100B41101", "38770-GGE-901", "LEAD 110", "H8C", "Keihin", 57344, 0, -1, 2},
 {"0100B70101", "38770-MFL-D21", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"0100B70301", "38770-MFL-F21", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"0100B70401", "38770-MFL-A21", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"0100B70501", "38770-MFL-L21", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"0100B70601", "38770-MFL-J21", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"0100B80502", "38770-KYJ-922", "CBR 250 R", "H8C", "Keihin", 57344, 0, 50158, 2},
 {"0100B80D01", "38770-KYJ-901", "CBR 250 R", "H8C", "Keihin", 57344, 0, 50158, 2},
 {"0100B80F01", "38770-KYJ-971", "CBR 250 R", "H8C", "Keihin", 57344, 0, 50158, 2},
 {"0100C50D02", "38770-KPP-T03", "CBR 150 R | CS 150 R", "H8C", "Keihin", 57344, 0, 50124, 2},
 {"0100C60102", "38770-KTY-H52", "CBR 125", "", "", 0, 0, -1, 0},
 {"0100CE0D02", "38770-KWW-643", "Wave 110", "R8C", "Keihin", 49152, 16384, 38813, 1},
 {"0100CF0F01", "38770-KWZ-751", "REVO AT", "R8C", "Keihin", 32768, 0, 31956, 1},
 {"0100DB0D01", "38770-KYL-T01", "WAVE 125i", "H8C", "Keihin", 57344, 0, 31874, 2},
 {"0100DF0D02", "38770-KVB-S52", "Click 110", "R8C", "Keihin", 49152, 16384, 38812, 1},
 {"0100E00101", "38770-MGM-D11", "CBR 600 F", "M32R", "", 262144, 0, -1, 3},
 {"0100E80F01", "38770-KYZ-712", "SUPRA X 125 - HELM IN", "R8C", "Keihin", 49152, 16384, 38812, 1},
 {"0100E80F02", "38770-KYZ-713", "SUPRA X 125 - HELM IN", "R8C", "Keihin", 49152, 16384, 38813, 1},
 {"0100ED0101", "38770-MGF-D12", "FJS 600 Silver Wing", "", "", 262144, 0, -1, 0},
 {"0100F30101", "38770-MGP-D01", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"0100F30301", "38770-MGP-F01", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"0100F30401", "38770-MGP-A01", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"0100F30501", "38770-MGP-L01", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"0100F30601", "38770-MGP-J01", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"0100F91103", "38770-KVG-V42", "AIR BLADE", "R8C", "", 49152, 16384, -1, 1},
 {"0100FA1001", "38770-KPP-N02", "CBR 150 R", "H8C", "Keihin", 57344, 0, -1, 2},
 {"0100FB0101", "38770-KWW-C52", "FUTURE 125", "R8C", "Keihin", 49152, 16384, 38813, 1},
 {"0100FC0101", "38770-MGH-641", "VFR 1200 X", "SH705", "", 1048576, 0, -1, 0},
 {"0101010D02", "38770-KZL-C01", "Spacy 110", "R8C", "Keihin", 49152, 16384, 38861, 1},
 {"0101021101", "38770-KZL-E12", "Spacy 110", "R8C", "Keihin", 49152, 16384, 38861, 1},
 {"0101030101", "38770-MGE-D11", "VFR 1200", "SH705", "", 1048576, 0, -1, 0},
 {"0101050D02", "38770-KZV-T03", "Super Cub | NBC 110", "R8C", "Keihin", 49152, 16384, 38813, 1},
 {"0101080801", "38770-KVK-B31", "CB 300", "H8C", "", 57344, 0, -1, 2},
 {"01010C1101", "38770-KYZ-V21", "FUTURE 125", "", "Keihin", 49152, 16384, 38813, 0},
 {"01010E0D01", "38770-KYZ-T03", "FUTURE 125", "R8C", "Keihin", 49152, 16384, 38813, 1},
 {"0101110F01", "38770-KPP-602", "CBR 150 R", "H8C", "Keihin", 57344, 0, 50124, 2},
 {"0101190101", "38770-MGE-D41", "VFR 1200", "SH705", "", 1048576, 0, -1, 0},
 {"01011A0101", "38770-KZZ-932", "CRF 250 L", "M16C", "Keihin", 131072, 917504, 55908, 1},
 {"01011A0102", "38770-KZZ-93A", "CRF 250 L", "M16C", "Keihin", 131072, 917504, 55929, 1},
 {"01011A0503", "38770-KZZ-914", "CRF 250 L", "M16C", "", 131072, 917504, -1, 1},
 {"01011A0D01", "38770-KZZ-902", "CRF 250 L", "M16C", "Keihin", 131072, 917504, 55908, 1},
 {"01011A0D02", "38770-KZZ-903", "CRF 250 L", "M16C", "Keihin", 131072, 917504, 55929, 1},
 {"01011B0F02", "38770-K15-903", "CB 150 R", "R8C", "Keihin", 49152, 16384, 37704, 1},
 {"01011E0F01", "38770-KZL-C31", "Spacy 110", "R8C", "Keihin", 49152, 16384, 38861, 1},
 {"0101200F01", "38770-K18-902", "VERZA 150", "R8C", "Keihin", 49152, 16384, 38861, 1},
 {"0101220801", "38770-MCG-602", "Nx400i Falcon", "M16C", "", 131072, 917504, -1, 1},
 {"0101230F01", "30400-KZRA-601", "VARIO 125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0101250101", "38770-MGZ-D02", "CB 500 F | CBR 500 R", "MPC560", "Keihin", 262144, 0, 98247, 0},
 {"0101250501", "38770-MGZ-A03", "CB 500 F | CBR 500 R", "MPC560", "Keihin", 262144, 0, 98247, 0},
 {"0101250701", "38770-MGZ-U02", "CBR 500 R", "MPC560", "", 262144, 0, -1, 0},
 {"0101250801", "38770-MGZ-B01", "CB 500 F | CBR 500 R", "MPC560", "Keihin", 262144, 0, 98247, 0},
 {"0101250B01", "38770-MGZ-C02", "CB 500 F | CBR 500 R", "MPC560", "Keihin", 262144, 0, 98247, 0},
 {"0101250B02", "38770-MGZ-C03", "CB 500 F | CBR 500 R", "MPC560", "Keihin", 262144, 0, 98247, 0},
 {"0101270D01", "38770-K20-901", "Zoomer X", "R8C", "Keihin", 49152, 16384, 38861, 1},
 {"0101280801", "38770-MGZ-B81", "CB 500 X", "MPC560", "Keihin", 262144, 0, 98247, 0},
 {"0101310802", "38770-KWT-703", "XRE 300", "M16C", "Keihin", 131072, 917504, 61475, 1},
 {"0101320671", "38770-KYJ-R11", "CBR 250 R  HRC", "SPC560", "Keihin", 262144, 0, 71751, 0},
 {"0101340F01", "38770-K25-901", "BeAT 110 | SCOOPY 110", "R8C", "Keihin", 49152, 16384, 38861, 1},
 {"0101340F11", "38770-K25A-901", "BeAT 110 | SCOOPY 110", "R8C", "Keihin", 49152, 16384, 38861, 1},
 {"0101350101", "38770-K26-931", "Grom | MSX 125", "R8C", "Keihin", 49152, 16384, 38861, 1},
 {"0101350501", "38770-K26-911", "Grom | MSX 125", "R8C", "Keihin", 49152, 16384, 38861, 1},
 {"0101350601", "38770-K26-921", "Grom | MSX 125", "R8C", "Keihin", 49152, 16384, 38861, 1},
 {"0101350D01", "38770-K26-901", "Grom | MSX 125", "R8C", "", 49152, 16384, 38861, 1},
 {"0101390102", "38770-MGC-D32", "CB 1100", "MPC560", "", 262144, 0, -1, 0},
 {"0101420101", "38770-MJC-D01", "CBR 600 RR", "M32R", "", 262144, 0, -1, 3},
 {"0101420171", "38770-N1A-D11", "CBR 600 RR HRC", "M32R", "", 262144, 0, -1, 3},
 {"0101420401", "38770-MJC-A01", "CBR 600 RR", "M32R", "", 262144, 0, -1, 3},
 {"01014E0401", "38770-MJE-A02", "CBR 650 F", "MPC560", "", 262144, 0, -1, 0},
 {"01014E0D03", "38770-MJE-T15", "CBR 650 F", "MPC560", "Keihin", 262144, 0, 89970, 0},
 {"01014E1201", "38770-MJE-G12", "CB 650 F 35KW", "MPC560", "", 262144, 0, -1, 0},
 {"01015B0D01", "38770-KZZ-A22", "CRF 250 L", "M16C", "Keihin", 131072, 917504, 55929, 1},
 {"01015F1101", "38770-KYZ-V71", "FUTURE 125", "R8C", "Keihin", 49152, 16384, 38813, 1},
 {"0101610D01", "38770-K03-T61", "Wave 110", "R8C", "Keihin", 49152, 16384, 38813, 1},
 {"0101651101", "30400-K44F-V01", "VISION 110", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0101690F01", "30400-KZRJ-B11", "VARIO 125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0101700F01", "38770-KYE-942", "MEGA PRO", "R8C", "Keihin", 49152, 16384, 39834, 1},
 {"0101730F01", "30400-KZRA-651", "VARIO 125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0101740101", "38770-K33-D02", "CBR 300", "M16C", "", 131072, 917504, -1, 1},
 {"0101740D02", "38770-K33-T53", "CBR 250 R", "M16C", "Keihin", 131072, 917504, 56167, 1},
 {"0101790101", "38770-K33-D22", "CBR 250 R", "M16C", "", 131072, 917504, -1, 1},
 {"0101790F02", "38770-K33-N03", "CBR 250 R", "R8C", "Keihin", 131072, 917504, 56167, 1},
 {"0101830101", "38770-MGP-D62", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"0101830302", "38770-MGP-F63", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"0101830401", "38770-MGP-A92", "CBR 1000 RR", "M32R", "Keihin", 262144, 0, 156181, 3},
 {"0101830D01", "38770-MGP-T42", "CBR 1000 RR", "M32R", "", 262144, 0, -1, 3},
 {"0101850D01", "38770-K16-B01", "BeAT 110 | SCOOPY 110", "R8C", "Keihin", 49152, 16384, 38861, 1},
 {"0101870F02", "38770-K03-N32", "REVO 110", "R8C", "Keihin", 65536, 32768, 9110, 1},
 {"0101880D01", "38770-K03-H01", "Wave 110", "R8C", "Keihin", 65536, 32768, 9110, 1},
 {"01018B0F01", "38770-K41-N01", "Blade 125 | Supra X 125", "R8C", "", 65536, 32768, 9110, 1},
 {"0101980101", "30400-K35A-T01", "PCX-125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0101981101", "30400-K35A-V01", "PCX-125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0101990D01", "30400-K36F-T01", "PCX-150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"01019C0101", "38770-MJE-D41", "CB 650 F", "MPC560", "Keihin", 262144, 0, 89970, 0},
 {"01019C0D02", "38770-MJE-T52", "CBR 650 F", "MPC560", "", 262144, 0, 89970, 0},
 {"01019C1201", "38770-MJE-G52", "CB 650 F 35KW", "MPC560", "", 262144, 0, -1, 0},
 {"0101A10F01", "38770-K46-N01", "VARIO 110 | BeAT 110", "R8C", "Keihin", 65536, 32768, 9110, 1},
 {"0101AE0F01", "30400-KZRM-B31", "VARIO 125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0101B00D01", "38770-K16-B61", "SCOOPY 110", "R8C", "Keihin", 65536, 32768, 9110, 1},
 {"0101B10F01", "38770-K45-N01", "CBR 150 R", "R8C", "Keihin", 65536, 32768, 11854, 1},
 {"0101B11100", "38770-K45-N11", "CBR 150 R", "R8C", "Keihin", 65536, 32768, 11854, 1},
 {"0101B30D01", "38770-KYZ-T41", "WAVE 125i", "R8C", "Keihin", 65536, 32768, 9110, 1},
 {"0101B80103", "38770-K53-D03", "SH-300", "R8C", "", 98304, 32768, -1, 1},
 {"0101BA0D01", "38770-KZV-A61", "Dream 110", "R8C", "Keihin", 65536, 32768, 9110, 1},
 {"0101BE0F01", "30400-KZRM-B21", "VARIO 125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0101C40F01", "30400-K59A-A11", "VARIO 150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0101C50F01", "30400-K60A-B11", "VARIO 125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0101C60D01", "38770-K20-T01", "Zoomer X", "R8C", "Keihin", 65536, 32768, 9110, 1},
 {"0101C90F01", "38770-K56-N01", "SONIC 150", "R8C", "Keihin", 65536, 32768, 12730, 1},
 {"0101C90F11", "38770-K56-N01 (ROM variant 11)", "SONIC 150 (ROM variant 11)", "R8C", "Keihin", 65536, 32768, 12730, 1},
 {"0101CA0F01", "38770-K56-N11", "SUPRA GTR 150", "R8C", "Keihin", 65536, 32768, 12730, 1},
 {"0101CB1101", "38770-K56-V01", "WINNER 150", "R8C", "Keihin", 65536, 32768, 12730, 1},
 {"0101CD1801", "38770-K56-M01", "RS 150 R", "R8C", "Keihin", 65536, 32768, 12730, 1},
 {"0101CE0F01", "30400-K36J-N11", "PCX-150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0101D00D01", "30400-K60F-T01", "VARIO 125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0101D30F01", "30400-K25G-611", "SCOOPY 110", "V850", "Shindengen", 262144, 65536, -1, 4},
 {"0101D30F02", "30400-K25-601", "SCOOPY old", "V850", "Shindengen", 262144, 65536, -1, 4},
 {"0101D40F01", "30400-K25G-601", "BeAT 110", "V850", "Shindengen", 262144, 65536, -1, 4},
 {"0101D60D02", "30400-K50A-T02", "Moove 110", "V850", "Shindengen", 262144, 65536, -1, 4},
 {"0101DA0F01", "38770-K15-921", "CB 150 R", "R8C", "Keihin", 65536, 32768, 12730, 1},
 {"0101DD0101", "38770-MJW-D11", "CB 500 F", "MPC560", "Keihin", 262144, 0, 101271, 0},
 {"0101DD0801", "38770-MJW-B31", "CB 500 F", "MPC560", "Keihin", 262144, 0, 101275, 0},
 {"0101DD0D01", "38770-MJW-T11", "CBR 500 R", "MPC560", "", 262144, 0, 101271, 0},
 {"0101DD0F01", "38770-MJW-N11", "CBR 500 R", "MPC560", "", 262144, 0, -1, 0},
 {"0101DE0101", "38770-MJW-D91", "CB 500 X", "MPC560", "Keihin", 262144, 0, 101271, 0},
 {"0101DE0F01", "38770-MJW-???", "CB 500 X", "MPC560", "Keihin", 262144, 0, -1, 0},
 {"0101E20F01", "30400-K60A-B01", "VARIO 125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0101E31101", "30400-K12H-931", "LEAD 125", "V850", "Shindengen", 262144, 65536, -1, 4},
 {"0101E40601", "38770-K64-J01", "CBR 250 RR", "SH705X", "Keihin", 524288, 0, -1, 0},
 {"0101E40F03", "38770-K64-N04", "CBR 250 RR", "SH705X", "", 524288, 0, 327918, 0},
 {"0101E40F11", "38770-K64-N01", "CBR 250 RR", "SH705X", "", 524288, 0, 327410, 0},
 {"0101EF1801", "38770-KZV-M71", "Dream 110", "R8C", "Keihin", 65536, 32768, 9110, 1},
 {"0101F20101", "38770-MJW-D51", "CB 500 F", "MPC560", "Keihin", 262144, 0, 101271, 0},
 {"0101F20801", "38770-MJW-B41", "CB 500 F", "MPC560", "Keihin", 262144, 0, 101275, 0},
 {"0101F20F01", "38770-MJW-N41", "CB 500 F", "MPC560", "", 262144, 0, -1, 0},
 {"0101F30F01", "38770-K18-941", "VERZA 150", "R8C", "Keihin", 65536, 32768, 9133, 1},
 {"0101F30F11", "38770-K18G-941", "VERZA 150", "R8C", "Keihin", 65536, 32768, 9133, 1},
 {"0101F80F01", "30400-K46-N31", "VARIO 110", "MPC5602D", "Keihin", 262144, 0, 242390, 0},
 {"0101FA0F01", "30400-K46-N21", "VARIO 110", "SPC560", "Keihin", 262144, 0, 242390, 0},
 {"0101FD1101", "30400-K01J-611", "SH MODE 125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0101FE1101", "30400-K02K-701", "SH MODE 150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0101FF0D01", "30400-K20J-T21", "Zoomer X", "V850", "Shindengen", 262144, 65536, -1, 4},
 {"0102040F01", "38770-K45-N42", "CBR 150 R", "R8C", "Keihin", 65536, 32768, 13564, 1},
 {"01020D1101", "30400-K66A-V01", "AIR BLADE 125", "V850", "Shindengen", 262144, 65536, -1, 4},
 {"01020E1801", "38770-K07-M51", "Wave 110", "R8C", "Keihin", 65536, 32768, 9144, 1},
 {"0102101011", "38770-MJE-S11", "CBR 650 F", "MPC560", "", 262144, 0, -1, 0},
 {"0102130101", "38770-K26-B42", "Grom | MSX 125", "R8C", "Keihin", 65536, 32768, 9144, 1},
 {"0102130501", "38770-K26-B13", "Grom | MSX 125", "R8C", "Keihin", 65536, 32768, 9144, 1},
 {"0102130D01", "38770-K26-B02", "Grom | MSX 125", "R8C", "Keihin", 65536, 32768, 9144, 1},
 {"0102141801", "38770-K73-M02", "FUTURE 125", "R8C", "Keihin", 65536, 32768, 9144, 1},
 {"0102170A01", "30400-K35K-K21", "PCX-150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0102180D01", "30400-K36S-T31", "PCX-150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"01021D1111", "30400-K77A-V01", "SH MODE 125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"01022D1101", "30400-K78A-V11", "SH MODE 125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0102310101", "38770-KPN-E21", "CB 125 F", "", "Keihin", 0, 0, -1, 0},
 {"0102320F01", "38770-K84-901", "CRF 150 L", "R8C", "Keihin", 65536, 32768, 13823, 1},
 {"0102360101", "38770-KZZ-J81", "CRF 250 L", "R8C", "Keihin", 98304, 32768, 15683, 1},
 {"0102360D01", "38770-KZZ-J01", "CRF 250 L", "R8C", "Keihin", 98304, 32768, 15683, 1},
 {"0102360F01", "38770-KZZL-L41", "CRF 250 RALLY", "R8C", "Keihin", 98304, 32768, 15683, 1},
 {"0102360F11", "38770-KZZ-L41", "CRF 250 RALLY", "R8C", "Keihin", 98304, 32768, 15683, 1},
 {"0102410F01", "30400-K81A-N12", "BeAT 110", "V850", "Shindengen", 262144, 65536, -1, 4},
 {"0102410F11", "30400-K81A-N11", "BeAT 110", "V850", "Shindengen", 262144, 65536, -1, 4},
 {"0102420F01", "30400-K81A-N02", "BeAT 110", "V850", "Shindengen", 262144, 65536, -1, 4},
 {"0102450F01", "30400-K59F-A01", "VARIO 150", "V850", "Shindengen", 262144, 65536, -1, 4},
 {"0102460F01", "30400-K60K-B31", "VARIO 125", "V850", "Shindengen", 262144, 65536, -1, 4},
 {"0102470F01", "30400-K60K-B21", "VARIO 125", "V850", "Shindengen", 262144, 65536, -1, 4},
 {"0102480401", "38770-MKF-A22", "CBR 1000 RR", "SH705X", "", 1048576, 0, -1, 0},
 {"0102490101", "38770-MKF-D43", "CBR 1000 RR", "SH705X", "", 1048576, 0, -1, 0},
 {"0102490501", "38770-MKF-L13", "CBR 1000 RR", "SH705X", "", 1048576, 0, -1, 0},
 {"0102490E01", "38770-MKF-H11", "CBR 1000 RR", "SH705X", "", 1048576, 0, -1, 0},
 {"0102560101", "38770-MJP-DA1", "CRF 1000", "", "", 524288, 0, -1, 0},
 {"0102570501", "38770-K26-C31", "Grom | MSX 125", "R8C", "Keihin", 65536, 32768, 9740, 1},
 {"0102570601", "38770-K26-C01", "Grom | MSX 125", "R8C", "Keihin", 98304, 32768, 11534, 1},
 {"0102580D01", "38770-K73-T32", "WAVE 125i", "R8C", "Keihin", 65536, 32768, 9144, 1},
 {"01025A0D01", "38770-K87-T52", "Rebel 300", "M16C", "", 131072, 917504, -1, 1},
 {"01025C0F01", "38770-MKG-N52", "Rebel 500", "MPC560", "", 262144, 0, 88006, 0},
 {"0102611101", "30400-K29K-961", "SH MODE 125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0102650601", "38770-K64-R02", "CBR 250 RR HRC", "SH705X", "Keihin", 524288, 0, -1, 0},
 {"0102671101", "38770-K73-V02", "FUTURE 125", "R8C", "Keihin", 65536, 32768, 11122, 1},
 {"0102681101", "38770-G90-V02", "Wave 110", "R8C", "Keihin", 65536, 32768, 9144, 1},
 {"0102691801", "30400-K81F-M02", "BeAT 110", "V850", "Shindengen", 262144, 65536, -1, 4},
 {"01026A1101", "30400-K12K-V11", "LEAD 125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0102780D01", "38770-MJW-???", "CB 500 X", "MPC560", "", 262144, 0, -1, 0},
 {"0102780F01", "38770-MJW-???", "CB 500 X", "MPC560", "Keihin", 262144, 0, -1, 0},
 {"01027D0101", "38770-MJE-BB1", "CBR 650 F", "MPC560", "", 524288, 0, -1, 0},
 {"01027D0701", "38770-MJE-VB1", "CBR 650 F", "MPC560", "", 524288, 0, -1, 0},
 {"01027D0D01", "38770-MJE-TB1", "CB 650 F", "MPC560", "", 524288, 0, -1, 0},
 {"01027D0E02", "38770-MJE-HB3", "CBR 650 F", "MPC560", "Keihin", 524288, 0, -1, 0},
 {"01027F0F01", "30400-K93-N01", "SCOOPY 110", "SPC560", "Keihin", 262144, 0, 247968, 0},
 {"0102800D01", "30400-K93-T21", "SCOOPY 110", "SPC560", "Keihin", 262144, 0, 247968, 0},
 {"0102810D01", "30400-K93-T01", "SCOOPY 110", "SPC560", "Keihin", 262144, 0, 247968, 0},
 {"0102831901", "30400-K93-M01", "SCOOPY 110", "SPC560", "keihin", 262144, 0, 247968, 0},
 {"0102850101", "38770-MKF-D72", "CBR 1000 RR SP2", "SH705X", "", 1048576, 0, -1, 0},
 {"0102850111", "38770-MKFA-D72", "CBR 1000 RR SP2", "SH705X", "", 1048576, 0, -1, 0},
 {"01028501FF", "38770-NLS-000", "CBR 1000 RR SP2 HRC", "SH705X", "", 1048576, 0, -1, 0},
 {"0102890101", "38770-K95-A41", "CRF 250 R", "M16C", "", 131072, 917504, -1, 1},
 {"0102950101", "30400-K96A-T01", "PCX-150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0102951101", "30400-K96A-V01", "PCX-150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0102970701", "30400-K97A-U01", "PCX-150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0102971101", "30400-K97A-V01", "PCX-150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0102990D01", "30400-K97F-T01", "PCX-150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"01029B1F01", "38770-CAP-H01", "XRM 125", "R8C", "Keihin", 65536, 32768, 9740, 1},
 {"01029E1801", "38770-K76-M02", "Dream 110", "R8C", "Keihin", 65536, 32768, 10302, 1},
 {"01029F1801", "38770-K07-MA2", "Wave 110", "R8C", "Keihin", 65536, 32768, 9740, 1},
 {"0102A00D01", "38770-K94-T02", "CB 150 R", "R8C", "Keihin", 98304, 32768, 15951, 1},
 {"0102A10101", "38770-K98-E02", "CBR 125 R", "R8C", "", 98304, 32768, -1, 1},
 {"0102A22101", "38770-K0A-R11", "CB 250 R", "R8C", "Keihin", 98304, 32768, 15951, 1},
 {"0102A40101", "38770-MKK-D02", "Africa Twin", "SH705X", "Keihin", 1048576, 0, -1, 0},
 {"0102AD1801", "38770-K73-M41", "WAVE 125i", "R8C", "Keihin", 65536, 32768, 9144, 1},
 {"0102B10101", "38770-K53-DB2", "SH 300", "", "", 0, 0, -1, 0},
 {"0102B50D01", "38770-K76-T62", "Dream Super Cub", "R8C", "Keihin", 65536, 32768, 10302, 1},
 {"0102B70D02", "38770-K0A-T11", "CB 300 R", "R8C", "Keihin", 98304, 32768, 15951, 1},
 {"0102B90D01", "38770-K58-T81", "Wave 110", "R8C", "Keihin", 65536, 32768, 9740, 1},
 {"0102C70F01", "30400-K97G-N01", "PCX-150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0102CA0101", "38770-K0F-V01", "Monkey | Z 125", "R8C", "Keihin", 98304, 32768, 12851, 1},
 {"0102CA0501", "38770-K0F-A01", "Monkey | Z 125", "R8C", "Keihin", 98304, 32768, 12851, 1},
 {"0102CA0D01", "38770-K0F-T01", "Monkey | Z 125", "R8C", "Keihin", 98304, 32768, 12851, 1},
 {"0102D71F01", "38770-KPG-H01", "RS 125", "R8C", "Keihin", 65536, 32768, 9740, 1},
 {"0102D80F01", "30400-K61-601", "BeAT POP", "SPC560", "Keihin", 262144, 0, 247968, 0},
 {"0102DD0501", "38770-K28-A62", "CRF 125 F", "R8C", "", 65536, 32768, -1, 1},
 {"0102DE0501", "38770-KYK-D12", "CRF 110 F", "R8C", "", 65536, 32768, 13081, 1},
 {"0102E20F01", "30400-K81H-N62", "BeAT 110", "V850", "Shindengen", 262144, 65536, -1, 4},
 {"0102E30F01", "30400-K81H-N52", "BeAT 110", "V850", "Shindengen", 262144, 65536, -1, 4},
 {"0102E31801", "30400-K81H-M11", "BeAT 110", "V850", "Shindengen", 262144, 65536, -1, 4},
 {"0102E40F01", "38770-K58-N41", "REVO 110", "R8C", "", 65536, 32768, 9740, 1},
 {"0102E50D01", "30400-K0B-T01", "FORZA 300", "M32R", "Keihin", 524288, 0, 99416, 3},
 {"0102E51801", "38770-K0B-M01", "FORZA 300", "M32R", "Keihin", 524288, 0, 99416, 3},
 {"0102E70F01", "38770-K18-961", "CB 150 VERZA", "R8C", "Keihin", 65536, 32768, 10302, 1},
 {"0102E80501", "38770-MKE-A71", "CRF 450 R", "M16C", "", 131072, 917504, -1, 1},
 {"0102E90501", "38770-MKE-A81", "CRF 450 RX", "", "", 0, 0, -1, 0},
 {"0102F20111", "38770-MJW-DR1", "CBR 500 R", "MPC560", "Keihin", 262144, 0, 101303, 0},
 {"0102F20511", "38770-MJW-AQ1", "CBR 500 R", "MPC560", "Keihin", 262144, 0, 101303, 0},
 {"0102F30811", "38770-MJW-BT1", "CB 500 F", "MPC560", "Keihin", 262144, 0, 101303, 0},
 {"0102F60102", "38770-MKJ-D02", "CB 1000 R", "SH705X", "", 1048576, 0, -1, 0},
 {"0102F70F01", "30400-K46-NB1", "VARIO 110", "SPC560", "Keihin", 262144, 0, 247968, 0},
 {"0102F80F01", "30400-K46-NA1", "VARIO 110", "SPC560", "Keihin", 262144, 0, 247968, 0},
 {"0103011101", "30400-K66G-VE1", "AIR BLADE 125", "V850", "Shindengen", 262144, 65536, -1, 4},
 {"0103050101", "38770-MKN-D51", "CBR 650 R", "MPC560", "", 524288, 0, -1, 0},
 {"0103050701", "38770-MKU-U51", "CBR 650 F", "SPC560", "", 524288, 0, -1, 0},
 {"0103051201", "38770-MKU-???", "CBR 650 F", "SPC560", "", 524288, 0, -1, 0},
 {"0103060F01", "30400-K59J-A71", "VARIO 150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0103060F11", "30400-K59J-A711", "VARIO 150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0103070D01", "30400-K59K-T11", "VARIO 150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0103080F01", "30400-K60R-B61", "VARIO 125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0103090F01", "30400-K60R-B71", "VARIO 125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"01030A0D01", "30400-K60S-T73", "Click 125i", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"01030B0F03", "30400-K60S-M61", "Click 125i", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"01030E0501", "38770-K0G-962", "Super Cub | C125A", "R8C", "", 0, 32768, -1, 1},
 {"01030E0D01", "38770-K0G-902", "CT 125", "R8C", "Keihin", 98304, 32768, 14230, 1},
 {"0103100F01", "30400-K0J-N11", "GENIO 110", "RH850", "Keihin", 262144, 0, 215946, 0},
 {"0103110F01", "30400-K0J-N01", "GENIO 110", "RH850", "Keihin", 262144, 0, 215946, 0},
 {"0103130F01", "38770-K15-601", "CB 150 R", "R8C", "Keihin", 65536, 32768, 13823, 1},
 {"0103130F11", "38770-K15-888", "CB 150 R", "R8C", "Keihin", 65536, 32768, 13823, 1},
 {"0103141101", "38770-K73-V42", "FUTURE 125", "R8C", "Keihin", 65536, 32768, 11122, 1},
 {"0103151801", "30400-K59L-M01", "VARIO 150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0103160801", "38770-K99-B02", "CRF 250 F", "M16C", "", 131072, 917504, -1, 1},
 {"0103180F01", "38770-K0C-N01", "FORZA 250", "M32R", "Keihin", 524288, 0, 99416, 3},
 {"01031A0701", "38770-MKU-U11", "CBR 650 R", "SPC560", "", 524288, 0, -1, 0},
 {"01031A0D01", "38770-MKN-T11", "CBR 650 F", "MPC560", "", 524288, 0, -1, 0},
 {"01031A1001", "38770-MKNA-S11", "CBR 650 F", "", "", 524288, 0, -1, 0},
 {"01031A1201", "38770-MKNA-(?G52)", "CBR 650 F", "", "", 524288, 0, -1, 0},
 {"01031A1801", "38770-MKN-U11", "CBR 650 R", "MPC560", "", 524288, 0, -1, 0},
 {"0103250F01", "38770-K45-NA1", "CBR 150 R", "R8C", "Keihin", 65536, 32768, 13823, 1},
 {"0103261801", "38770-K47-M01", "Dash 125", "R8C", "Keihin", 65536, 32768, 9740, 1},
 {"0103261811", "38770-K47H-M01", "EX5 Fi", "R8C", "Keihin", 65536, 32768, 9740, 1},
 {"01032B1101", "30400-K29M-V81", "SH MODE 125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0103380101", "38770-MKFA-DK2", "CBR 1000 RR", "SH705X", "", 1048576, 0, -1, 0},
 {"0103380D01", "38770-MKFA-A22", "CBR 1000 RR", "SH705X", "", 1048576, 0, -1, 0},
 {"01033E0D01", "38770-K73-TC1", "WAVE 125i", "R8C", "Keihin", 65536, 32768, 9144, 1},
 {"0103470F01", "30400-K97G-N31", "PCX-150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"01034C0D01", "38770-K58-TC2", "Wave 110", "R8C", "Keihin", 65536, 32768, 11122, 1},
 {"01034C0D11", "38770-K58-TC1", "Wave 110", "R8C", "Keihin", 65536, 32768, 11122, 1},
 {"01034F1801", "38770-K73-M62", "WAVE 125i", "R8C", "Keihin", 65536, 32768, 11122, 1},
 {"0103591101", "38770-K56-V51", "WINNER 150", "R8C", "Keihin", 65536, 32768, 13823, 1},
 {"0103610F01", "38770-K64-NA1", "CBR 250 RR", "SH705X", "", 524288, 0, 342138, 0},
 {"0103750F01", "38770-MKG-N81", "Rebel 500", "MPC560", "", 262144, 0, 88006, 0},
 {"0103790F01", "30400-K1AA-N11", "BeAT 110 K1A", "RH850:v1", "Shindengen", 262144, 65536, -1, 5},
 {"0103790F02", "30400-K1AA-N12", "BeAT 110 K1A", "RH850:v1", "Shindengen", 262144, 65536, -1, 5},
 {"0103790F03", "30400-K1AA-N13", "BeAT 110 K1A", "RH850:v1", "Shindengen", 262144, 65536, -1, 5},
 {"01037A0F01", "30400-K1AA-N01", "BeAT 110 K1A", "RH850:v1", "Shindengen", 262144, 65536, -1, 5},
 {"01037A0F02", "30400-K1AA-N02", "BeAT 110 K1A", "RH850:v1", "Shindengen", 262144, 65536, -1, 5},
 {"01037A0F03", "30400-K1AA-N03", "BeAT 110 K1A", "RH850:v1", "Shindengen", 262144, 65536, -1, 5},
 {"01037A1802", "30400-K1AA-M02", "BeAT 110 K1A", "RH850:v1", "Shindengen", 262144, 65536, -1, 5},
 {"01037B0F01", "30400-K0WA-N01", "ADV 150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"01037B0F11", "30400-K0WA-N11", "ADV 150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"01037C0D01", "30400-K0WF-T01", "ADV 150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0103890F01", "38770-K64-ND1", "CBR 250 RR", "SH705X", "Keihin", 1048576, 0, 457748, 0},
 {"0103891801", "38770-K64-MB1", "CBR 250 RR", "SH705X", "Keihin", 1048576, 0, 457748, 0},
 {"01038A1101", "30400-K1FA-V02", "AIR BLADE 150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"01038A1111", "30400-K1FA-V01", "AIR BLADE 150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"01038B1101", "30400-K1G-V01", "AIR BLADE 125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"01038D1101", "38770-K90-VC1", "Wave 110", "R8C", "Keihin", 65536, 32768, 11122, 1},
 {"0103920F01", "38770-K56-NJ1", "SUPRA GTR 150", "R8C", "Keihin", 65536, 32768, 13823, 1},
 {"0103931801", "38770-K56-M91", "RS 150 R v2", "R8C", "Keihin", 65536, 32768, 13823, 1},
 {"0103951101", "30400-K12M-V91", "LEAD 125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0103960601", "30400-K12M-J61", "LEAD 125", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"01039A1F01", "38770-KPY-H61", "XRM 125", "R8C", "Keihin", 65536, 32768, 9740, 1},
 {"0103BB1101", "30400-K1NA-V01", "SH MODE", "RH850:v1", "Shindengen", 262144, 65536, -1, 5},
 {"0103CF0D01", "30400-K1ZF-T11", "PCX 160", "RH850:v1", "Shindengen", 393216, 65536, -1, 5},
 {"0103D00D01", "30400-K1ZF-T01", "PCX 160", "RH850:v1", "Shindengen", 393216, 65536, -1, 5},
 {"0103EB0D01", "38770-K26-G01", "Grom | MSX 125", "R8C", "Keihin", 98304, 32768, 12128, 1},
 {"0103ED1101", "38770-K73-V81", "FUTURE 125", "R8C", "Keihin", 65536, 32768, 11122, 1},
 {"0103F90D01", "38770-K2E-T02", "CT 125", "R8C", "Keihin", 98304, 32768, 14230, 1},
 {"0103FA0D01", "38770-K1M-T01", "Dream 110", "R8C", "", 65536, 32768, -1, 1},
 {"0104030F01", "30400-K1ZG-N31", "PCX 160", "RH850:v1", "Shindengen", 393216, 65536, -1, 5},
 {"0104040F01", "30400-K1ZG-N21", "PCX 160", "RH850:v1", "Shindengen", 393216, 65536, -1, 5},
 {"0104070501", "38770-K1T-T11", "CRF 300 L", "R8C", "Keihin", 98304, 32768, 15800, 1},
 {"0104070D01", "38770-K1T-T01", "CRF 300 L", "R8C", "Keihin", 98304, 32768, 15800, 1},
 {"0104070F01", "38770-K1T-N01", "CRF 250 RALLY", "R8C", "Keihin", 98304, 32768, 15800, 1},
 {"0104071F01", "38770-K1T-H01", "CRF 300 L", "R8C", "Keihin", 98304, 32768, 15800, 1},
 {"0104080F01", "30400-K2F-N01", "SCOOPY 110", "RH850", "Keihin", 262144, 0, 224455, 0},
 {"01040F0D01", "38770-K2J-T01", "Wave 110", "R8C", "Keihin", 65536, 32768, 11154, 1},
 {"0104110D01", "38770-K45-TL2", "CBR 150 R", "R8C", "Keihin", 65536, 32768, 13823, 1},
 {"0104110F01", "38770-K45-NL1", "CBR 150 R", "R8C", "Keihin", 65536, 32768, 13823, 1},
 {"0104110F11", "38770-K45-NL1-PP1", "CBR 150 R", "R8C", "Keihin", 65536, 32768, 13823, 1},
 {"0104130F01", "30400-K2F-N11", "SCOOPY 110", "RH850", "Keihin", 262144, 0, 224455, 0},
 {"0104140D01", "30400-K2F-T21", "SCOOPY 110", "RH850", "Keihin", 262144, 0, 224455, 0},
 {"01041A1F01", "38770-KPY-H01", "XRM 125", "R8C", "Keihin", 65536, 32768, 9740, 1},
 {"01041F0D01", "38770-K0F-T61", "Monkey | Z 125", "R8C", "Keihin", 98304, 32768, 12128, 1},
 {"0104220D01", "38770-K0G-T22", "C 125", "R8C", "Keihin", 98304, 32768, 14230, 1},
 {"0104271801", "30400-K0WH-M11", "ADV 150", "V850", "Shindengen", 393216, 65536, -1, 4},
 {"0104281801", "38770-K73-M81", "WAVE 125i", "R8C", "Keihin", 65536, 32768, 11122, 1},
 {"0104290F01", "38770-K15-711", "CB 150 R", "R8C", "Keihin", 65536, 32768, 13823, 1},
 {"0104421F01", "38770-KPG-H21", "RS 125", "R8C", "Keihin", 65536, 32768, 9740, 1},
 {"0104431801", "38770-K2P-M01", "RSX 150", "R8C", "Keihin", 98304, 32768, 16255, 1},
 {"0104530F01", "38770-K3B-N01", "CB 150 X", "R8C", "Keihin", 65536, 32768, 13823, 1},
 {"0104540D01", "38770-K2W-T01", "DAX 125", "R8C", "Keihin", 98304, 32768, 12128, 1},
 {"01045B1801", "38770-K47-M61", "Dash 125i v4", "R8C", "Keihin", 98304, 32768, 12128, 1},
 {"01046B0F01", "30400-K2SA-N02", "VARIO 160", "RH850:v1", "Shindengen", 262144, 65536, -1, 5},
 {"01046C1801", "30400-K2SA-M12", "VARIO 160", "RH850:v1", "Shindengen", 262144, 65536, -1, 5},
 {"01046D0D01", "30400-K2SF-T01", "Click 160", "RH850:v1", "Shindengen", 262144, 65536, -1, 5},
 {"01046F1111", "30400-K2ZA-V01", "AIR BLADE 160", "RH850:v1", "Shindengen", 262144, 65536, -1, 5},
 {"0104701111", "30400-K3AA-V01", "AIR BLADE 150", "RH850:v1", "Shindengen", 262144, 65536, -1, 5},
 {"0104780D01", "30400-K2TA-T02", "LEAD 125", "RH850:v1", "Shindengen", 262144, 65536, -1, 5},
 {"01047B0D01", "38770-K3F-T01", "WAVE 125i", "R8C", "Keihin", 65536, 32768, 11122, 1},
 {"01047E0D01", "38770-K2E-T11", "CT 125", "R8C", "Keihin", 65536, 32768, 11154, 1},
 {"0104881101", "38770-K2P-V61", "WINNER X ", "R8C", "Keihin", 98304, 32768, 13823, 1},
 {"01048C0F01", "30400-K0WL-NA1", "ADV 160", "RH850:v1", "Shindengen", 393216, 65536, -1, 5},
 {"01048D0F01", "30400-K0WL-NB1-IN01", "ADV 160", "RH850:v1", "Shindengen", 393216, 65536, -1, 5},
 {"01048D0F11", "30400-K0WL-NB1-IN11", "ADV 160", "RH850:v1", "Shindengen", 393216, 65536, -1, 5},
 {"01048D1801", "30400-K0WL-MA1", "ADV 160", "RH850:v1", "Shindengen", 393216, 65536, -1, 5},
 {"01048E0D01", "30400-K0WM-TA1", "ADV 160", "RH850:v1", "Shindengen", 393216, 65536, -1, 5},
 {"0104960F11", "38770-K58R-N81", "REVO 110", "R8C", "Keihin", 65536, 32768, 11122, 1},
 {"0104971801", "38770-K3K-M01", "RS 150 R V3", "R8C", "Keihin", 98304, 32768, 16255, 1},
 {"0104A40F01", "30400-K0J-N61", "GENIO 110", "RH850", "Keihin", 262144, 0, 224455, 0},
 {"0104A50F01", "30400-K0J-N71", "GENIO 110", "RH850", "Keihin", 262144, 0, 224455, 0},
 {"0104AF0F01", "38770-K41-NC1", "SUPRA X 125", "R8C", "Keihin", 65536, 32768, 11122, 1},
 {"0104AF0F11", "38770-K41K-NC1", "SUPRA X 125", "R8C", "Keihin", 65536, 32768, 11122, 1},
 {"0104C60D01", "38770-K1T-TA1", "CRF 300 RALLY", "R8C", "Keihin", 98304, 32768, 15800, 1},
 {"0104D80F01", "30400-K2VG-N42", "VARIO 125", "RH850:v1", "Shindengen", 262144, 65536, -1, 5},
 {"0104D90F01", "30400-K2VG-N32", "VARIO 125", "RH850:v1", "Shindengen", 262144, 65536, -1, 5},
 {"0104F00F01", "30400-K2F-N91", "SCOOPY 110", "RH850", "Keihin", 262144, 0, 224455, 0},
 {"0104F10F01", "30400-K2F-N81", "SCOOPY 110", "RH850", "Keihin", 262144, 0, 224455, 0},
 {"0104F20D01", "30400-K2F-T91", "SCOOPY 110", "RH850", "Keihin", 262144, 0, 224455, 0},
 {"0104F30D01", "30400-K2F-T81", "SCOOPY 110", "RH850", "Keihin", 262144, 0, 224455, 0},
 {"0105020F01", "30400-K1ZN-N51", "PCX 160", "RH850:v1", "Shindengen", 393216, 65536, -1, 5},
 {"0105030F01", "30400-K1ZN-N41", "PCX 160", "RH850:v1", "Shindengen", 393216, 65536, -1, 5},
 {"0105040D01", "30400-K1ZP-T71", "PCX 160", "RH850:v1", "Shindengen", 393216, 65536, -1, 5},
 {"0105050D01", "30400-K1ZP-T51", "PCX 160", "RH850:v1", "Shindengen", 393216, 65536, -1, 5},
 {"01052A0D01", "30400-K3MF-T01", "Giorno 125", "RH850:v1", "Shindengen", 262144, 65536, -1, 5},
 {"05003E0402", "\\?\\?\\?\\?\\?-\\?\\?\\?-\\?\\?\\?", "Mystery ATV", "", "", 262144, 0, -1, 0},
 {"0800AB0101", "38770-MGE-D02", "VFR 1200", "SH705", "", 1048576, 0, -1, 0},
 {"0801040101", "38770-MGH-D21", "VFR 1200 X DCT", "SH705", "", 1048576, 0, -1, 0},
 {"08017D0101", "38770-MGH-N12", "VFR 1200 X DCT", "SH705", "", 1048576, 0, -1, 0},
 {"0801DF0101", "38770-MKA-D71", "Integra 750", "MPC560", "", 524288, 0, -1, 0},
 {"0801EB0502", "38770-HL6-A05", "Talon 1000", "MPC560", "", 524288, 0, -1, 0},
 {"08024C0101", "38770-MKH-D01", "X-ADV 750", "MPC560", "Keihin", 524288, 0, -1, 0},
 {"08024CFFFE", "38770-MKH-D42", "X-ADV 750 35KW", "MPC560", "", 524288, 0, -1, 0},
 {"08024CFFFF", "38770-MKH-D22", "X-ADV 750", "MPC560", "Keihin", 524288, 0, -1, 0},
 {"0802560F01", "38770-MJP-ND2", "CRF1000L AfricanTwin", "", "Keihin", 524288, 0, 102639, 0},
 {"0802E60E01", "38770-MKH-C02", "X-ADV 750", "MPC560", "Keihin", 524288, 0, -1, 0},
 {"0802E60E02", "38770-MKH-C03", "X-ADV 750", "MPC560", "Keihin", 524288, 0, -1, 0},
 {"9999999999", "38770-MGM-G11", "CB 600 F", "M32R", "", 262144, 0, -1, 3},
 // RevMap R4 additions: identification only; programming remains disabled.
 {"0105260D01","DREAM 110 K1M-T31","DREAM 110 K1M-T31","OTHER","Keihin",65536,0,-1,0},
 {"0106770F01","GENIO 110 KOJ-NA1","GENIO 110 KOJ-NA1","OTHER","Keihin",262144,0,-1,0},
 {"0106780F01","GENIO 110 KOJ-NB1","GENIO 110 KOJ-NB1","OTHER","Keihin",262144,0,-1,0},
 {"0106770F11","GENIO 110 KOJJ-NA1","GENIO 110 KOJJ-NA1","OTHER","Keihin",262144,0,-1,0},
 {"0106780F11","GENIO 110 KOJJ-NB1","GENIO 110 KOJJ-NB1","OTHER","Keihin",262144,0,-1,0},
 {"0104960F01","REVO K58-N81","REVO K58-N81","OTHER","Keihin",65536,0,-1,0},
 {"0105A70F01","SCOOPY 110 K2F-NC1","SCOOPY 110 K2F-NC1","OTHER","Keihin",262144,0,-1,0},
 {"0105A80F01","SCOOPY 110 K2F-ND1","SCOOPY 110 K2F-ND1","OTHER","Keihin",262144,0,-1,0},
 {"01062A0F01","VERZA K18-641","VERZA K18-641","OTHER","Keihin",65536,0,-1,0},
 {"0105550D01","WAVE 110 K2J-TH1","WAVE 110 K2J-TH1","OTHER","Keihin",65536,0,-1,0},
 {"0106120F01","ADV 160 K0WW-ND2","ADV 160 K0WW-ND2","RH850B","Shindengen",393216,0,-1,0},
 {"0106250F01","ADV 160 K0WW-NE2","ADV 160 K0WW-NE2","RH850B","Shindengen",393216,0,-1,0},
 {"01058B0F01","BEAT 110 K1AL-N81-IN01","BEAT 110 K1AL-N81-IN01","RH850","Shindengen",262144,0,-1,0},
 {"01058B0F11","BEAT 110 K1AL-N81-IN11","BEAT 110 K1AL-N81-IN11","RH850","Shindengen",262144,0,-1,0},
 {"01058D0F01","BEAT 110 K1AL-NA1","BEAT 110 K1AL-NA1","RH850","Shindengen",262144,0,-1,0},
 {"01058C0F01","BEAT 110 K1AL-N91","BEAT 110 K1AL-N91","RH850","Shindengen",262144,0,-1,0},
 {"01058E0F01","BEAT 110 K1AL-NB1","BEAT 110 K1AL-NB1","RH850","Shindengen",262144,0,-1,0},
 {"0104DC0D01","CLICK 125 K2VH-T11","CLICK 125 K2VH-T11","RH850","Shindengen",262144,0,-1,0},
 {"0104DA1F01","CLICK 125 K2VJ-H31","CLICK 125 K2VJ-H31","RH850","Shindengen",262144,0,-1,0},
 {"0106431F01","CLICK 125 K2VN-HF1","CLICK 125 K2VN-HF1","RH850","Shindengen",262144,0,-1,0},
 {"0106421F01","CLICK 125 K2VN-HD1","CLICK 125 K2VN-HD1","RH850","Shindengen",262144,0,-1,0},
 {"0105B80F01","PCX 160 K1ZV-NA1","PCX 160 K1ZV-NA1","RH850B","Shindengen",393216,0,-1,0},
 {"0105B80F02","PCX 160 K1ZV-NA2","PCX 160 K1ZV-NA2","RH850B","Shindengen",393216,0,-1,0},
 {"0105B70F01","PCX 160 K1ZV-NC1","PCX 160 K1ZV-NC1","RH850B","Shindengen",393216,0,-1,0},
 {"0105B60F01","PCX 160 K1ZV-NF1","PCX 160 K1ZV-NF1","RH850B","Shindengen",393216,0,-1,0},
 {"0105B90F01","PCX 160 K1ZV-NF1b","PCX 160 K1ZV-NF1b","RH850B","Shindengen",393216,0,-1,0},
 {"0105770F01","STYLO K3VA-NO1","STYLO K3VA-NO1","RH850","Shindengen",262144,0,-1,0},
 {"0106400F01","VARIO 125 K2VM-N81","VARIO 125 K2VM-N81","RH850","Shindengen",262144,0,-1,0},
 {"0106410F01","VARIO 125 K2VM-NA1","VARIO 125 K2VM-NA1","RH850","Shindengen",262144,0,-1,0},
 {"0106411111","VARIO 125 K2VM-V51","VARIO 125 K2VM-V51","RH850","Shindengen",262144,0,-1,0},
 {"01065E0F01","VARIO 160 K2SM-N81","VARIO 160 K2SM-N81","RH850","Shindengen",262144,0,-1,0},
};
static const FPProfile* fpProfile(const String& id){for(const auto& p:FP_PROFILES)if(id.equalsIgnoreCase(p.id))return &p;return nullptr;}
// RevMap R4 registry: metadata, not a physical programming authorization.
struct FPR4Honda { const char* id; const char* part; const char* vendor; const char* type; const char* start; const char* checksum; const char* address; uint32_t size; };
static const FPR4Honda FP_R4_HONDA[]={
 {"0101340F01","BEAT 110 K25-901","KEIHIN","OTHER","4000","7600","0x97CD",49152},
 {"0101A10F01","BEAT 110 K46-N01","KEIHIN","OTHER","8000","0","0x2396",65536},
 {"0102D80F01","BEAT POP 110 K61-601","KEIHIN","OTHER","0","3FFF8","0x3C8A0",262144},
 {"01018B0F01","BLADE K41-N01","KEIHIN","OTHER","8000","0","0x2396",65536},
 {"0104290F01","CB150 K15-711","KEIHIN","OTHER","8000","0","0x35FF",65536},
 {"0104530F01","CB150 X K38-N01","KEIHIN","OTHER","8000","0","0x35FF",65536},
 {"0103130F01","CB150R K15-601","KEIHIN","OTHER","8000","0","0x35FF",65536},
 {"01011B0F02","CB150R K15-903","KEIHIN","OTHER","4000","7600","0x9348",49152},
 {"0101DA0F01","CB150R K15-921","KEIHIN","OTHER","8000","0","0x31BA",65536},
 {"0101B10F01","CBR150 K45-N01","KEIHIN","OTHER","8000","0","0x2E4E",65536},
 {"0101B11100","CBR150 K45-N11","KEIHIN","OTHER","8000","0","0x2E4E",65536},
 {"0102040F01","CBR150 K45-N42","KEIHIN","OTHER","8000","0","0x34FC",65536},
 {"0103250F01","CBR150 K45-NA1","KEIHIN","OTHER","8000","0","0x35FF",65536},
 {"0104110F11","CBR150 K45-NL1","KEIHIN","OTHER","8000","0","0x35FF",65536},
 {"0100DF0D02","CLICK 110 KVB-S52","KEIHIN","OTHER","4000","7600","0x979C",49152},
 {"0102320F01","CRF150L K84-901","KEIHIN","OTHER","8000","0","0x35FF",65536},
 {"0104071F01","CRF300L K1T-HA1","KEIHIN","OTHER","8000","0","0x3DB8",98304},
 {"01047E0D01","CT 125 K2E-T11","KEIHIN","OTHER","8000","0","0x2B92",65536},
 {"0103FA0D01","DREAM 110 K1M-T01","KEIHIN","OTHER","8000","0","0x2B92",65536},
 {"0105260D01","DREAM 110 K1M-T31","KEIHIN","OTHER","8000","0","0x2B92",65536},
 {"0102B50D01","DREAM SUPER CUB K76-T62","KEIHIN","OTHER","8000","0","0x283E",65536},
 {"01010E0D01","FUTURE 125 KYZ-T03","KEIHIN","OTHER","4000","7600","0x979D",49152},
 {"0103110F01","GENIO 110 KOJ-N01","KEIHIN","OTHER","0","3FFF8","0x34B8A",262144},
 {"0103100F01","GENIO 110 KOJ-N11","KEIHIN","OTHER","0","3FFF8","0x34B8A",262144},
 {"0104A40F01","GENIO 110 KOJ-N61","KEIHIN","OTHER","0","3FFF8","0x36CC7",262144},
 {"0104A50F01","GENIO 110 KOJ-N71","KEIHIN","OTHER","0","3FFF8","0x36CC7",262144},
 {"0106770F01","GENIO 110 KOJ-NA1","KEIHIN","OTHER","0","3FFF8","0x36CC7",262144},
 {"0106780F01","GENIO 110 KOJ-NB1","KEIHIN","OTHER","0","3FFF8","0x36CC7",262144},
 {"0106770F11","GENIO 110 KOJJ-NA1","KEIHIN","OTHER","0","3FFF8","0x36CC7",262144},
 {"0106780F11","GENIO 110 KOJJ-NB1","KEIHIN","OTHER","0","3FFF8","0x36CC7",262144},
 {"0101350D01","GROM MSX 125 K26-901","KEIHIN","OTHER","4000","7600","0x97CD",49152},
 {"0101350501","GROM MSX 125 K26-911","KEIHIN","OTHER","4000","7600","0x97CD",49152},
 {"0101350601","GROM MSX 125 K26-921","KEIHIN","OTHER","4000","7600","0x97CD",49152},
 {"0102130D01","GROM MSX 125 K26-B02","KEIHIN","OTHER","8000","0","0x23B8",65536},
 {"0101700F01","MEGAPRO 150 KYE-942","KEIHIN","OTHER","4000","7600","0x9B9A",49152},
 {"0101870F02","REVO K03-N32","KEIHIN","OTHER","8000","0","0x2396",65536},
 {"0102E40F01","REVO K58-N41","KEIHIN","OTHER","8000","0","0x260C",65536},
 {"0104960F01","REVO K58-N81","KEIHIN","OTHER","8000","0","0x2B72",65536},
 {"0104960F11","REVO K58R-N81","KEIHIN","OTHER","8000","0","0x2B72",65536},
 {"0102D71F01","RS 125 KPG-H01","KEIHIN","OTHER","8000","0","0x260C",65536},
 {"0104421F01","RS 125 KPG-H21","KEIHIN","OTHER","8000","0","0x260C",65536},
 {"0104080F01","SCOOPY K2F-N01","KEIHIN","OTHER","0","3FFF8","0x36CC7",262144},
 {"0104130F01","SCOOPY K2F-N11","KEIHIN","OTHER","0","3FFF8","0x36CC7",262144},
 {"0104F10F01","SCOOPY K2F-N81","KEIHIN","OTHER","0","3FFF8","0x36CC7",262144},
 {"0104F00F01","SCOOPY K2F-N91","KEIHIN","OTHER","0","3FFF8","0x36CC7",262144},
 {"01027F0F01","SCOOPY K93-N01","KEIHIN","OTHER","0","3FFF8","0x3C8A0",262144},
 {"0105A70F01","SCOOPY 110 K2F-NC1","KEIHIN","OTHER","0","3FFF8","0x36CC7",262144},
 {"0105A80F01","SCOOPY 110 K2F-ND1","KEIHIN","OTHER","0","3FFF8","0x36CC7",262144},
 {"0104140D01","SCOOPY 110 K2F-T21","KEIHIN","OTHER","0","3FFF8","0x36CC7",262144},
 {"0104F30D01","SCOOPY 110 K2F-T81","KEIHIN","OTHER","0","3FFF8","0x36CC7",262144},
 {"0104F20D01","SCOOPY 110 K2F-T91","KEIHIN","OTHER","0","3FFF8","0x36CC7",262144},
 {"0102810D01","SCOOPY 110 K93-T01","KEIHIN","OTHER","0","3FFF8","0x3C8A0",262144},
 {"0102800D01","SCOOPY 110 K93-T21","KEIHIN","OTHER","0","3FFF8","0x3C8A0",262144},
 {"0101C90F01","SONIC K56-N01","KEIHIN","OTHER","8000","0","0x31BA",65536},
 {"0101010D02","SPACY 110 KZL-C01","KEIHIN","OTHER","4000","7600","0x97CD",49152},
 {"01011E0F01","SPACY 110 KZL-C31","KEIHIN","OTHER","4000","7600","0x97CD",49152},
 {"0104AF0F01","SUPRA X 125 K41-NC1","KEIHIN","OTHER","8000","0","0x2B72",65536},
 {"0104AF0F11","SUPRA X 125 K41K-NC1","KEIHIN","OTHER","8000","0","0x2B72",65536},
 {"0100E80F01","SUPRA X 125 HELM IN KYZ-712","KEIHIN","OTHER","4000","7600","0x979C",49152},
 {"0100E80F02","SUPRA X 125 HELM IN KYZ-713","KEIHIN","OTHER","4000","7600","0x979D",49152},
 {"01002D0F01","SUPRA X ANF KTM-781","KEIHIN","H8C","0","7FEF","0x7CD4",57344},
 {"01005F0F01","SUPRA X ANF KVL-N21","KEIHIN","H8C","0","7FEF","0xC248",57344},
 {"0101CA0F01","SUPRAGTR150 K56-N11","KEIHIN","OTHER","8000","0","0x31BA",65536},
 {"0103920F01","SUPRAGTR150 K56-NJ1","KEIHIN","OTHER","8000","0","0x35FF",65536},
 {"0101F80F01","VARIO 110 K46-N31","KEIHIN","OTHER","0","3FFF8","0x3B2D6",262144},
 {"0101FA0F01","VARIO 110 K46-N21","KEIHIN","OTHER","0","3FFF8","0x3B2D6",262144},
 {"0102F80F01","VARIO 110 K46-NA1","KEIHIN","OTHER","0","3FFF8","0x3C8A0",262144},
 {"0102F70F01","VARIO 110 K46-NB1","KEIHIN","OTHER","0","3FFF8","0x3C8A0",262144},
 {"0101200F01","VERZA K18-902","KEIHIN","OTHER","4000","7600","0x97CD",49152},
 {"01062A0F01","VERZA K18-641","KEIHIN","OTHER","8000","0","0x283E",65536},
 {"0101F30F01","VERZA K18-941","KEIHIN","OTHER","8000","0","0x23AD",65536},
 {"0101F30F11","VERZA K18G-941","KEIHIN","OTHER","8000","0","0x23AD",65536},
 {"0102E70F01","VERZA K18-961","KEIHIN","OTHER","8000","0","0x283E",65536},
 {"0101880D01","WAVE 110 K03-H01","KEIHIN","OTHER","8000","0","0x2396",65536},
 {"0101610D01","WAVE 110 K03-T61","KEIHIN","OTHER","4000","7600","0x979D",49152},
 {"01040F0D01","WAVE 110 K2J-T01","KEIHIN","OTHER","8000","0","0x2B92",65536},
 {"0105550D01","WAVE 110 K2J-TH1","KEIHIN","OTHER","8000","0","0x2B92",65536},
 {"0102B90D01","WAVE 110 K58-T81","KEIHIN","OTHER","8000","0","0x260C",65536},
 {"01034C0D11","WAVE 110 K58-TC1","KEIHIN","OTHER","8000","0","0x2B72",65536},
 {"01034C0D01","WAVE 110 K58-TC2","KEIHIN","OTHER","8000","0","0x2B72",65536},
 {"0100CE0D02","WAVE 110 KWW-643","KEIHIN","OTHER","4000","7600","0x979D",49152},
 {"01047B0D01","WAVE 125 K3F-T01","KEIHIN","OTHER","8000","0","0x2B72",65536},
 {"0102580D01","WAVE 125 K73-T32","KEIHIN","OTHER","8000","0","0x23B8",65536},
 {"01033E0D01","WAVE 125 K73-TC1","KEIHIN","OTHER","8000","0","0x23B8",65536},
 {"0101B30D01","WAVE 125 KYZ-T41","KEIHIN","OTHER","8000","0","0x2396",65536},
 {"01029B1F01","XRM 125 CAP-H01","KEIHIN","OTHER","8000","0","0x260C",65536},
 {"01041A1F01","XRM 125 KPY-H01","KEIHIN","OTHER","8000","0","0x260C",65536},
 {"01039A1F01","XRM 125 KPY-H61","KEIHIN","OTHER","8000","0","0x260C",65536},
 {"0101270D01","ZOOMER X K20-901","KEIHIN","OTHER","4000","7600","0x97CD",49152},
 {"0101C60D01","ZOOMER X K20-T01","KEIHIN","OTHER","8000","0","0x2396",65536},
 {"01037B0F11","ADV 150 K0WA-N11","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"01037C0D01","ADV 150 K0WF-T01","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"01037B0F01","ADV 150 KOWA-N01","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"01048C0F01","ADV 160 KOWL-NA1","SHINDENGEN","RH850B","auto","auto","0x800",393216},
 {"01048D0F01","ADV 160 KOWL-NB1-IN01","SHINDENGEN","RH850B","auto","auto","0x800",393216},
 {"01048D0F11","ADV 160 KOWL-NB1-IN11","SHINDENGEN","RH850B","auto","auto","0x800",393216},
 {"01048E0D01","ADV 160 K0WM-TA1","SHINDENGEN","RH850B","auto","auto","0x800",393216},
 {"0106120F01","ADV 160 K0WW-ND2","SHINDENGEN","RH850B","auto","auto","0x800",393216},
 {"0106250F01","ADV 160 K0WW-NE2","SHINDENGEN","RH850B","auto","auto","0x800",393216},
 {"01058B0F01","BEAT 110 K1AL-N81-IN01","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"01058B0F11","BEAT 110 K1AL-N81-IN11","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"01058D0F01","BEAT 110 K1AL-NA1","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"01058C0F01","BEAT 110 K1AL-N91","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"01058E0F01","BEAT 110 K1AL-NB1","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"0101D40F01","BEAT 110 K25G-601","SHINDENGEN","V850","auto","auto","0x788",262144},
 {"0101D30F01","BEAT 110 K25G 611","SHINDENGEN","V850","auto","auto","0x788",262144},
 {"0102420F01","BEAT 110 K81A-N02","SHINDENGEN","V850","auto","auto","0x788",262144},
 {"0102410F11","BEAT 110 K81A-N11","SHINDENGEN","V850","auto","auto","0x788",262144},
 {"0102410F01","BEAT 110 K81A-N12","SHINDENGEN","V850","auto","auto","0x788",262144},
 {"0102E30F01","BEAT 110 K81H-N52","SHINDENGEN","V850","auto","auto","0x788",262144},
 {"0102E20F01","BEAT 110 K81H-N62","SHINDENGEN","V850","auto","auto","0x788",262144},
 {"01037A0F01","BEAT 110 K1AA-N01","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"01037A0F02","BEAT 110 K1AA-N02","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"01037A0F03","BEAT 110 K1AA-N03","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"0103790F01","BEAT 110 K1AA-N11","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"0103790F02","BEAT 110 K1AA-N12","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"0103790F03","BEAT 110 K1AA-N13","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"0104DC0D01","CLICK 125 K2VH-T11","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"0104DA1F01","CLICK 125 K2VJ-H31","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"01030B0F03","CLICK 125 K60S-M61","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"01030A0D01","CLICK 125 K60S-T73","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"01046D0D01","CLICK 160 K2SF-T01","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"0106431F01","CLICK 125 K2VN-HF1","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"0106421F01","CLICK 125 K2VN-HD1","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"01052A0D01","GIORNO 125 K3MF-T01","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"0104780D01","LEAD 125 K2TA-T02","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"0102C70F01","PCX 150 K97G-N01","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"0103470F01","PCX 150 K97G-N31","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"0101990D01","PCX 150 K36F-T01","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"0102180D01","PCX 150 K36S-T31","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"0102170A01","PCX 150 K36J-N11","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"0102990D01","PCX 150 K97F-T01","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"0104040F01","PCX 160 K1ZG-N21","SHINDENGEN","RH850B","auto","auto","0x800",393216},
 {"0104030F01","PCX 160 K1ZG-N31","SHINDENGEN","RH850B","auto","auto","0x800",393216},
 {"0105030F01","PCX 160 K1ZN-N41","SHINDENGEN","RH850B","auto","auto","0x800",393216},
 {"0105020F01","PCX 160 K1ZN-N51","SHINDENGEN","RH850B","auto","auto","0x800",393216},
 {"0105B80F01","PCX 160 K1ZV-NA1","SHINDENGEN","RH850B","auto","auto","0x800",393216},
 {"0105B80F02","PCX 160 K1ZV-NA2","SHINDENGEN","RH850B","auto","auto","0x800",393216},
 {"0105B70F01","PCX 160 K1ZV-NC1","SHINDENGEN","RH850B","auto","auto","0x800",393216},
 {"0105B60F01","PCX 160 K1ZV-NF1","SHINDENGEN","RH850B","auto","auto","0x800",393216},
 {"0105B90F01","PCX 160 K1ZV-NF1b","SHINDENGEN","RH850B","auto","auto","0x800",393216},
 {"0103D00D01","PCX 160 K1ZF-T01","SHINDENGEN","RH850B","auto","auto","0x800",393216},
 {"0103CF0D01","PCX 160 K1ZF-T11","SHINDENGEN","RH850B","auto","auto","0x800",393216},
 {"0105050D01","PCX 160 K1ZP-T51","SHINDENGEN","RH850B","auto","auto","0x800",393216},
 {"0105040D01","PCX 160 K1ZP-T71","SHINDENGEN","RH850B","auto","auto","0x800",393216},
 {"0101980101","PCX 125 K35A-T01","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"0101981101","PCX 125 K35A-V01","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"0102970701","PCX 150 K97A-U01","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"0105770F01","STYLO K3VA-NO1","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"0104D90F01","VARIO 125 K2VG-N32","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"0104D80F01","VARIO 125 K2VG-N42","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"0106400F01","VARIO 125 K2VM-N81","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"0106410F01","VARIO 125 K2VM-NA1","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"0106411111","VARIO 125 K2VM-V51","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"0101E20F01","VARIO 125 K60A-B01","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"0101C50F01","VARIO 125 K60A-B11","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"0102470F01","VARIO 125 K60K-B21","SHINDENGEN","V850","auto","auto","0x788",262144},
 {"0102460F01","VARIO 125 K60K-B31","SHINDENGEN","V850","auto","auto","0x788",262144},
 {"0103080F01","VARIO 125 K60R-B61","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"0103090F01","VARIO 125 K60R-B71","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"0101230F01","VARIO 125 KZRA-601","SHINDENGEN","V850 (fallback)","auto","auto","0x578",393216},
 {"0101730F01","VARIO 125 KZRA-651","SHINDENGEN","V850 (fallback)","auto","auto","0x578",393216},
 {"0101690F01","VARIO 125 KZRJ-B11","SHINDENGEN","V850 (fallback)","auto","auto","0x578",393216},
 {"0101BE0F01","VARIO 125 KZRM-B21","SHINDENGEN","V850 (fallback)","auto","auto","0x578",393216},
 {"0101AE0F01","VARIO 125 KZRM-B31","SHINDENGEN","V850 (fallback)","auto","auto","0x578",393216},
 {"0101D00D01","VARIO 125 K60F-T01","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"0101C40F01","VARIO 150 K59A-A11","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"0102450F01","VARIO 150 K59F-A01","SHINDENGEN","V850","auto","auto","0x788",262144},
 {"0103070D01","VARIO 150 K59K-T11","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"0103060F01","VARIO 150 K59J-A71-IN-01","SHINDENGEN","V850","auto","auto","0x788",393216},
 {"01046B0F01","VARIO 160 K2SA-N02","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"01065E0F01","VARIO 160 K2SM-N81","SHINDENGEN","RH850","auto","auto","0x800",262144},
 {"0101FF0D01","ZOOMER X K20J-T21","SHINDENGEN","V850","auto","auto","0x788",262144},
};
static const FPR4Honda* fpR4Honda(const String& id){for(const auto& p:FP_R4_HONDA)if(id.equalsIgnoreCase(p.id))return &p;return nullptr;}

static const char* fpMode(uint8_t m){switch(m){case 1:return "KEIHINOTHER";case 2:return "KEIHINH8C";case 3:return "KEIHINM32R";case 4:return "SHINDENGENV850";case 5:return "SHINDENGENRH850";case 6:return "SHINDENGENRH850B";default:return "UNSUPPORTED";}}
static bool fpLayout(const FPProfile& p){
 unsigned b=p.mode==2?64:128;
 if(!p.mode||p.mode>6||!p.size||p.size>1048576||p.size%b||p.base%16)return false;
 if(p.mode>=4)return (p.size==262144||p.size==393216)&&p.base==(p.mode==6?0xA000u:0x10000u)&&p.base<p.size;
 return uint64_t(p.base)+p.size<=0x100000ULL&&(p.mode!=2||(p.size==32768||p.size==57344))&&(p.mode!=3||p.size==262144);
}
struct FPReference {const char* id;const char* sha;};
static const FPReference FP_REFS[]={
 {"01018B0F01","937616C6AB58BD5472342BB8DCC8C312A1B3971150EE632520F9249F56EEF1BD"},
 {"0101DA0F01","6C02D11AED51BEE5B3501DF56F640445DE3157E917237DED899E36FD0236A68B"},
 {"0103130F01","9324F0EA53646AC991B12E4E4726A166A85629F933B4E3610519C065CB2228E6"},
 {"0101B10F01","7BFEEB2165E7BD22B445CB82B90E21C9C935F8B4BE9D9D78F1C46BB366D1039F"},
 {"0101B11100","ECB432313215B7160180AE2B03C44A010F4DEF0FBAAA80C900B571FAC289DAE7"},
 {"0102040F01","60D1294E2186E71D69A27C7CC0E38DFF96206EF6AC9F010D5F753AD3494B2C2B"},
 {"0104110F11","3B0D1C693695FF7A3E8B33F1FB689019B95116DC8834C33BF1077B6ED4AEA2C0"},
 {"0103250F01","B47E0E374AF89F03CE949E3358A0ADACB35A3DB9348C2ABC54F06BBA01D610C6"},
 {"0102320F01","10CD3B9EBAB750D01E18E527840303CB4B409994CCC70ABFD98A11B5D68F48E2"},
 {"0104AF0F11","868B08350C9A253F8F3C284BFEDEAB58A1A6F1801D5380B035DEFE13ED6550EC"},
 {"0104AF0F01","43605A0EEBC9B00CC50FBAD95DD2A33188C23EFBC853332D4E418774C9D1867C"},
 {"0101870F02","A4434254183F59DDDFECFA9EADC392713F971DB438CDDD848DD721E0A879F0B2"},
 {"0101C90F11","B95AD28DE7C238ADABE3C7B705319325981402B3EE9F99D113D188DA14C8F81D"},
 {"0101CA0F01","99A4BD23D0D33A71DF5AF513FA834D192560EF142CE0787DB91D5EF13C22C20F"},
 {"0103920F01","83B8F52C48A983EF00D37BECFAF409A8A1BD895FD0FE419948F02911D5AB9F73"},
 {"0101A10F01","41EE8745A7C31D14D12FB2F74A6E1B017C8926B48176B28FD1A61D32A6EB8809"},
 {"0101F30F01","1084DE4B40D1C0AD55946327163B9D8AF07EBFB92013B01A9DB7CB7840360331"},
 {"0101F30F11","AE725989C02B66AD83B6CBF09D18D256C242B19C858330B92CCDE71FCAFB0B39"},
 {"0102E70F01","B964FAC990778FBEB02C50F5A2ED050CAA0D9291ECAD5E0F7D8D87664C0A81A6"},
};

// Exact decrypted images from supplied APK folders. Hash association is not hardware validation.
struct FPAppMapAlias {const char* targetId;const char* imageId;const char* sha;uint8_t mode;};
static const FPAppMapAlias FP_APP_MAP_ALIASES[]={
 {"01037B0F01","","6987CF0A01DBE249E53D253EF80B8A02A17D6261E644940061595AA4EE03FCE6",4},
 {"01037B0F01","","7FFC7630F33324E6AB1B752BC6CCA0D3E8B23B560E52B2CA8B55F574A1097F3F",4},
 {"01037B0F01","","9D08E65AD359C9756A4D8E0D8CDED376316D3E2B8A890A9204221A4B64DB1602",4},
 {"01037B0F01","","039C77D1F0BE18F9E49A9BFBD28ADA99C0FECE6648F8806C6EB58DCAFBA7EC81",4},
 {"01037B0F01","","18C18D43F1DCDDD82FB24B5AB14C788BDF96A8615AD3611963A12370BF9B31FD",4},
 {"01037B0F01","","E2A6801775B82CF5E0FECD9DBAA3FD1FD9AAC9EFF73FAF297D991FB8B52CB88C",4},
 {"01037B0F01","","AC85CC58C2245801F0E9F4524A644ACA346166136576D75F387A63537A32F7AE",4},
 {"01037C0D01","","3D71E253633A75D4AC9F507BDF5638CEB2555AEDD6945BF175B22D9D65F09739",4},
 {"01048D0F11","","821B53AC69C6502CFCFF41FA7A9A8B0F9AB791F8D6187CE33805B528D04CC07F",6},
 {"0101D40F01","","B307AAA329297DC4A7713D3A7EF0FA1E244EBD92B964D57B43E71EFEF4CED406",4},
 {"0101D40F01","","16CE37A4A350B336DB11891AB8B7F258F54DB92FD90E82194A3DCA78C4F6EE7B",4},
 {"0101D40F01","","9F7C8B2D8DA4304323D6708918836CC76EC42E9537CF063DC8DF084B7E1DE3D8",4},
 {"0101D40F01","","77A09D6C1FC0FF6F193BAFCA3AD07D4E9336641AAFBC8EB816017E85283FB03F",4},
 {"0101340F01","0101340F01","C79272D2DE49071F4F47D0B5EB32F80C3ED14A503CDC4673BCAF1A8F616C6C9E",1},
 {"0101340F01","0101340F01","8E161E5B3A692A2FA5BD94AF2FFDB424CCC83013E8BA49BB7E741B94AD2358FF",1},
 {"0101340F01","0101340F01","7064937B3C594042B9E079298DFD3182ABA91F66CD02E586C802FB1F6504060D",1},
 {"0101340F01","0101340F01","8DEA13B3D6BBB1E81B1A8181B109C7876B72F412240BC5FD5FFF520B0B71BA1C",1},
 {"0101340F01","0101340F01","F202DD7B9902FDE4BDB15691BE845F13FD9993194E9EBAFF2E64FF82593C3E78",1},
 {"0101340F01","0101340F01","2C8BCE87E760323FB03062C15747F39BCF33BA4E50954FC1009281A519D9874B",1},
 {"01037A0F01","","8F0DFF3662FAEF4CA83DE5627975C6E7ECB8893D1525704410E8EFCC40482DF5",5},
 {"01037A0F01","","F0F0A86E732C481590709E129DE48E0DC7443F85F61DC4F2660D462232F48FF3",5},
 {"01037A0F01","","D9D088D11889F551467A83ECBE0A7BA6C882ABB3B152D1BFDDE53BC54598E80E",5},
 {"01037A0F02","","AF5B8A4B34B9177C6A6247E999D774D919D37716AA37E2100F83F341EB13DE13",5},
 {"01037A0F03","","AF5BF59BFC2FE67864F0093475EE7A8618ADB9EA57DC3AF0D997D0DF23427B21",5},
 {"01037A0F03","","D780A01E20C799C66CF84B1A52E7E7EBBF349449F945D29DA1ED1E985D8336E4",5},
 {"01037A0F03","","39F3117A5BABB95D56810BBDE136341AAF36E8B8CF1B59C846BA4FF0FBADB27A",5},
 {"01037A0F03","","47DAE56A8FA8A7527E30A3ED6CD4779A6F6558BFD5AEF203EDDD45C7666E61AA",5},
 {"0103790F01","","7F3211599B926402A9ACB9B359DDBFE7290C6777C556BEB65C2AE82F9EBDDABE",5},
 {"0103790F01","","FD169361771488B1D4F18BD458338BF9AC1A6F86E2F5E27603797AB33481C8B0",5},
 {"0103790F01","","8BC79882A7E8F45DD64F6BBC67438282C575AF415211EFE7F1AE3F526D239A3D",5},
 {"0103790F02","","8BC79882A7E8F45DD64F6BBC67438282C575AF415211EFE7F1AE3F526D239A3D",5},
 {"0103790F03","","377BE162A86DB5ABC2E8B38B997E7ED9AF491EE4113B0E41D17BE5CC0F04BCE3",5},
 {"0103790F03","","BD5DA57F8BF38BBBA1F89752332E7921B39A597DDF679623CF75C52E425C8D0B",5},
 {"0103790F03","","A14E2AA368A16303CB98127796A54FE8950A5A84FB0B5657B156BDC58A6501F9",5},
 {"0103790F03","","D0F56B6E444352A69E5EF57BF517F79947FCA4FC72B3A83E2F2717EE98E41E99",5},
 {"0103790F03","","6D2B21BC1EE81BC96269DA6FDB2E1F78846F4CDF3A36A948A6A35A98416E0766",5},
 {"0101D30F01","","C2CAA6819AB8A8E4086FC1B4C655EC8E47F93DD2E19B5CA79A7CC151604F92F4",4},
 {"0101D30F01","","099EEE7C1747F3B12B82E7A190AC5A5EB18F538F7E51EABF40313F7A79CD3C63",4},
 {"0101D30F01","","24FD26F5C1E2C405AD6B4DD77F9265D722E11D39BFDB613A1773DB96882A0EAA",4},
 {"0101D30F01","","EEC59337C6DD2EBD096BA00520B07858DA26665BDEA004999DC8D44AB41258D4",4},
 {"0102420F01","","3213C84E1EBF3972F2C1F118AB53140FBBFB49166DE2B6A61C89525904EA786B",4},
 {"0102420F01","","B407437FD6CA64B144998F809DFEA5C03ABB12A5923550BDCB3007C5197B824D",4},
 {"0102420F01","","DB5858A21BB07A26CC94F717480FB8B7F602E94E343E66660D111C80D6EFBD58",4},
 {"0102420F01","","634020100BDDA5E808DD02502B5F21E751C63318813A7415DE9570BD018EF2F1",4},
 {"0102410F01","","03403013FAC8EF0CC5A732CD70CDCD028769C18655F1D0C7B0D38833825A7CFC",4},
 {"0102410F01","","2ED6DB3616319C8FD07E19C013B153A6370A7A47C9D5380282B97CEB9F251D6E",4},
 {"0102410F01","","230FC2E49B9EECFE83142C5F8DE087A5C9B8A83BCB0487D40951B6EACF17B2E4",4},
 {"0102E30F01","","6C7C9E9C1A271F4ED0B876D44878DF9DE230E664BB62E02A1450C8E159551E1B",4},
 {"0102E30F01","","8685B36AE4AFAF096C6238F725062A864687040E7B20D501F8435AB2E4C6BB66",4},
 {"0102E30F01","","5517E6783108BE69FBEE28A87108D18398C359B9C0E5CA6B0B7ADA94C7DF01FD",4},
 {"0102E30F01","","709F838FC579D8CEFFE9E9F57AE683D75E905102CE256FFE4621271630D4FF68",4},
 {"0102E20F01","","DD662F1097EE5CABFA62847BA966739DB4EC2BA23602760C299E52F3EC5A4CE1",4},
 {"0102E20F01","","27E71930F7676BF21BC13D62FFC8809CCB48B398C60FD31948C8F2C9AAB7EB7D",4},
 {"0102E20F01","","440B5705ADE1B615965EA4079CC7E6C13FA2464095DBBEF447C751FD2B5AAC42",4},
 {"0102E20F01","","7F090FA434C113F7DC05F3D48998655F11B9E5BAC88E8620A528FC866B6802F4",4},
 {"0103130F01","0803130F01","10BA04EF19E7E2BF3DED38BBA6460C448C2533658F2A3516B9083F1093D10517",1},
 {"0103130F01","0803130F01","080446A5B9DE9A25A1C897E55E6EA6F5F5F178F4DC8A5103D0D0E8F3E37ED03B",1},
 {"0103130F01","0803130F01","678BA9BA423AB5B6D9E2AF1F5A11CB6772207D323B0BA51F733353C53409F605",1},
 {"0103130F01","0103130F01","9324F0EA53646AC991B12E4E4726A166A85629F933B4E3610519C065CB2228E6",1},
 {"01011B0F02","01011B0F02","88EBE5632642805F4CC6BDB6FFAA995541ACF0419271E9AE456CAAD03E4774D9",1},
 {"01011B0F02","01011B0F02","E76D52267886740AEBB990C8FDADC39DDD831F2E961AEC33CF28AB9D7C68F6FD",1},
 {"01011B0F02","01011B0F02","C49B1F58D1B7F85E1D13F857A8BAE6B2F2FD446066D3C760867EFC8A8A1832CE",1},
 {"01011B0F02","01011B0F02","78A6C84A47CA22F057A7A7A1E05D154A0FD21D2D6C65F4D873217B2A627E4487",1},
 {"0101DA0F01","0101DA0F01","C76ADC3A99BA7C2153590CBB267867391F87919BBE53EDB0D80E92E56D6FEDED",1},
 {"0101DA0F01","0101DA0F01","DA7D0C86AF1805F2F2BAE4B0448087B7B01DDA59F183C95F4649311DD52F104F",1},
 {"0101DA0F01","0101DA0F01","41A9AB9B8A3FA5628BCBD61026C904ABA4D8EBF91F005B4E6DC806F053F576D5",1},
 {"0101DA0F01","0101DA0F01","E58E382A277E7C9F731AB045E6338C8E18966D32639B729508FC20DA70B17707",1},
 {"0101DA0F01","0101DA0F01","58867B17C71951E7EDA29691754834439964692F041BD71CDAF650EFFE956F31",1},
 {"0101DA0F01","0101DA0F01","07AC4FCA83C75EC9CD8BAD858186DFFEB2ED894C5BF4003D7C533BCFE7521B9F",1},
 {"0101DA0F01","0101DA0F01","008B7BC659426012345D0B8DA5A60A7A985F7DB303F7CF28E774DB2DC4F88C5D",1},
 {"0101DA0F01","0101DA0F01","5624ACE19ABF305003FD0E68602C791BF4C4DCB4E64DD4886DA28D7C354702B4",1},
 {"0101DA0F01","0101DA0F01","36B0DAF2F1136E5DC9003474D851BD5422E0F779C2A132738D75DD64F290034D",1},
 {"0101DA0F01","0101DA0F01","3DCF521A9DC7C3AAB7137443846D3940A5807274CBD1603A83B0BED5CA3DADF7",1},
 {"0101DA0F01","0101DA0F01","6C02D11AED51BEE5B3501DF56F640445DE3157E917237DED899E36FD0236A68B",1},
 {"0104290F01","0104290F01","A6207F90B13AF8C6F60925CF1FD4400A89F3C66A79A06D80F205FEE80D6AB95D",1},
 {"0104290F01","0104290F01","878A89CDB9DD252936D351593659CC0D9FCBBC3277A04997EF3C5EAAF270BA86",1},
 {"0104290F01","0104290F01","FEE7FE38ACC3AD54A6A64837836B9513FF2D0FCC6F577800C8297E889BAB5F44",1},
 {"0104290F01","0104290F01","205DDD56BAF9CEF3B3587507F8CD4DD1AC622021346B17F8C3BBC37A8D73306F",1},
 {"0104290F01","0104290F01","304B2AC4BE77E0AB96B1CEC7E4AD7C4D3D3284D57B72B4FECC177966BB8A8F7B",1},
 {"0104290F01","0104290F01","2F854EA87670491487D17C43650A0A827FCC694924C112FE1F244A923299E465",1},
 {"0102040F01","0102040F01","6432EF73ACF437DE2033794B7BC0D6B690C0A66F1073FB21A08B6C0E51C9CAB8",1},
 {"0101B10F01","0101B11100","1B561A7285FDA410E0081DBA31CFB1A5C40269CD3AF251553602EF8428017C5F",1},
 {"0101B10F01","0101B11100","6A1C64126A594FF5AD79BABFA490301A154C0F45562A004115E3370C14E6B9D2",1},
 {"0101B10F01","0101B11100","199BEA23931B6E2FDAEE3BBF5F9ADF2A09B6CB2F4D19E3F97EB6029047FD0686",1},
 {"0101B10F01","0101B11100","6F3BEB2C2741FF685F7D5551BDE059FF967FB6198EEAA4BFEB7545B803BE2822",1},
 {"0101B10F01","0101B11100","D2E9E97BC20AE33596F0FBB851DD6499B8CB6AAE43B61BE05257DDDB8E64DC3E",1},
 {"0101110F01","0101110F01","623AB985A51CE03D1B8EB7E1AA9D1F21A126FB503576ECB289E05C1C1C4BE20D",2},
 {"0101110F01","0101110F01","3D8B4B761A04321778A6349BFAB9E9DCA5F058A621257F632FF5E9E60A2DE51E",2},
 {"0101110F01","0101110F01","E4525572C4AABF7EE8468F2A11EFD770286D353F0F8E7AA2957CE1EDA28BD2D3",2},
 {"0101110F01","0101110F01","D5F6015D61F05DCB9F5A6F5DF120F7CF55C3081E40E3534312B66849CACA9FF7",2},
 {"0101110F01","0101110F01","47BB237FC478EF4A02BE0A426E2ADA9BE5497C5DB77200768AB1793A5881E416",2},
 {"0101110F01","0101110F01","4BF55BDD251B16C36C269D6EEE6B29DE913737CCEA728801FC13735CA013F7A3",2},
 {"0101110F01","0101110F01","093FFD88372150F7E728C15BC60B64DF8F6623389F956690B0799F9BBD0DE889",2},
 {"0100FA1001","","9D022D55197A8DCB5CAEF2C6900003872C3B9A9F4F5B1FEE058A71CC8C622194",2},
 {"0100FA1001","","063D6BFCD125C0F7A90AEE3BC131C1D46A18A5935725422E8074619D6B9DF8CC",2},
 {"0100FA1001","","2BF03FB75293C846182405FB883E94A385958857D6B50CA75008E4138B49C0C2",2},
 {"0100FA1001","","20280472411BB73AD0ECCD31E5C58A99091E6C9D5587ECE0EE2FB0952031FB5F",2},
 {"0100FA1001","","6608C3BA2AF7CF8A82FE11799233D1C4D31C2DDEEA907F7F9EF9CE49B26DC3A7",2},
 {"0102320F01","0102320F01","5EF8DD6EAB63E2EB3F4CDAAAAF175C12D231E958D99979FA3F2DC85061ADA823",1},
 {"0102320F01","0102320F01","409452C0CECBF19342C9CC0666888E467F20AE05FBC16EBD378E061BC14B86FB",1},
 {"0102320F01","0102320F01","631EF5F89BBE579EF4633E209B46E1ECB419BB58C31CCFCCF7ADC9B1CE66BA5E",1},
 {"0102320F01","0102320F01","279D1FFEDF799086CDF7A4604BF772991462C44F08E7D579395444F807D12C62",1},
 {"0102320F01","0102320F01","A6AE69194D338C5925BA6884BF2F8434D9185E93E03906A89E27598943C7546E",1},
 {"0102320F01","0102320F01","CC22B285DFFEF3F8A14552B7A7ADB506FCEE35C857C7D342195777620C2B78F6",1},
 {"0102320F01","0102320F01","1BCFEF49577ACC66EB12FD8941B90D9CF76FFA38C362544CEA0984EB0FD66359",1},
 {"0102320F01","0102320F01","511108F210554F1A034B53040B0A6BFA19A95832971C13B79D6FF2B84DFF40AC",1},
 {"0101700F01","0101700F01","678D7D005DF3C5DA49F37AE376CE0166E8F24613CBC0D89C0400114747AE0D37",1},
 {"0101700F01","0101700F01","8AEDF34A1C4C5FB5AE03390963869B07CBD09A55BE66D5DF2721099B59A08035",1},
 {"0101700F01","0101700F01","62763CE2A2B0A7B66553B7653508E02A175BDA11C84E5549580A3F91EFD16B91",1},
 {"0102C70F01","","60552D87F104000F3B729A44E2D8E9C513FA8204B6A95002D9D5E7B9B0AB1619",4},
 {"0102C70F01","","A80C8247A95CBD5A7BBFC7DBC57CFBC60BF2FE77B8AE8AB177588D4E75F7383F",4},
 {"0102C70F01","","BF7A01EA3AE72DB5EB3C5CDE1BFACD11C6F5657BEAAE78516B4A59AE93CC4265",4},
 {"0102C70F01","","0C2C0CA4767E2DC6310EB4A7076161C844B56990A55273E3600DC90447DE68DE",4},
 {"0103470F01","","E34ECC513B1F9043D1BA1EE0903F5AE57DE8B9D8DF505A47DCE994FCBB105867",4},
 {"0103470F01","","869542ED98B9ADBD104D1676700F9552889686E20B32F61FB03E4E11627409B4",4},
 {"0104040F01","","79377BD2A79CF4091D9A52310818FFB4E2C9CF16FF6FC3B01D7F87CF70A72EE3",6},
 {"0104040F01","","D6D4CCA5CC9CAB43642A4E4A1FA40B44E778893603C5BE2AA821FE08B251343E",6},
 {"0104040F01","","BEA9E71CC7ED62F9ED2C11CD1B9D4302278FA45AC45707839ED112542EBF012C",6},
 {"0104040F01","","6612796284520354A3F848A258EDA901AABE4320712B6DEDDA3B79C3F08901E2",6},
 {"0104040F01","","A5F1D2597E47EF0EB17EBDDEE1218F4A0DCF5613C5E6310E7871B751BC5BB50E",6},
 {"0104040F01","","FD677AE2188F9D01579F772A7E19CC5C06789464A9F79DAC98A2785ABB9F2E29",6},
 {"0104040F01","","21C4C55238185E9765394C735180883073872E24E4C1EAD5541CB911C199EC7F",6},
 {"0105020F01","","506E32B0474301A65D3F677376E3EA7669777944AF6A01B4A50BC82545ACEC93",6},
 {"0105020F01","","19E6BB7581CA7DCBCD50A62C9B6013A026255904E8A0AD149453B435463E0CE6",6},
 {"0104030F01","","04C37B20B3B0E137293CF1222EE7ECFBA142ED301FDADB04A29A41FFD878D7D9",6},
 {"0104030F01","","E78FE9C0705EC8D5B6D8BAE110FA4BFAD15561C2EEEC83A132A40513658DC2B5",6},
 {"0104030F01","","F7ED3A45E46477222640AA75E8EA8BCA0949555C8DF6F111335F91B5D7073291",6},
 {"0102E40F01","0102E40F01","227C3D6DA190A64B880CC1DAC218E1AF4DAB6395F9C62F4341AF9CED30E04037",1},
 {"0101870F02","0101870F02","17112ACEE02E3408E27C03E95F29B77B7B05F39A3CBC1D7CCA1ECEB5138D683E",1},
 {"0101870F02","0101870F02","F33F9382F1131FAFA1A40B61963E388F8A8D53C1B9A65E0CB916DB72B43CD2D9",1},
 {"0101870F02","0101870F02","7254A230F004DE75B3FAC734BFEAC0D50123BB58938BF3968F150B9142AABB6E",1},
 {"0101870F02","0101870F02","158B1CA17E4AFE97470816D345A59F99A4AA1A5574A1CBB5B64C4C1DD62A81CC",1},
 {"0101870F02","0101870F02","299B7BC98CA7E0CB67D7E4FF29AF889BBC84F10D509DE21CD730319E1FF04F6F",1},
 {"0101A10F01","0101A10F01","4D36F7792B12C80547E2D3BAE043457AF2CEB7CB210B5F8DA81C95FAEDF0EA75",1},
 {"0101A10F01","0101A10F01","41EE8745A7C31D14D12FB2F74A6E1B017C8926B48176B28FD1A61D32A6EB8809",1},
 {"0101C90F01","0101C90F01","BD95D92C49ABD11CD648BC3B4E86CCF6B8E93C54F0FCFFFE390F57593E54F435",1},
 {"0101C90F01","0101C90F01","F13F2F31B4040CF2ED959D5C1649139405C8B41C192F372CA65FA414E52EDA8C",1},
 {"0101C90F01","0101C90F01","5401F5A78A33631DA0E7ABD10478EA888CE27C392D92AA1D637ECCC1103C66EE",1},
 {"0101C90F01","0101C90F01","A9A04E933E3B94141ED5983571AA3760C5D87FC0ED63D2A8DCF3868C6F6FEFD6",1},
 {"0101C90F01","0101C90F01","DEB3B1BFBF0A5C66328AC2AD77286986824A23B996BC7F9337866000982358D9",1},
 {"0101C90F01","0101C90F01","C6C4307DA38B23D0083823D4B3A2E92C055EB0A261A10867CFFBA82AEFE62B0D",1},
 {"0101C90F01","0101C90F01","59594C6A4C64AAC7CFEEDAC9FC8A05BB24F42724719A1540B22FC2C1C94422CE",1},
 {"0101C90F01","0101C90F01","818252124F30794925484ED4383ED71A4497D4CC47CA04A1359A04858792EFC6",1},
 {"0101C90F01","0101C90F01","5E52B5C272899992475004B89951B5AC21ED38E0705E0C6D9703647A52702E9E",1},
 {"0101C90F01","0101C90F01","FDEAE2197C4723A91E15EA3885EE058C6ACCBEBAD2A904F46D756E17B663AE3B",1},
 {"0101C90F01","0101C90F01","E628B5E4E656A9CAE1B6031861D80C38E03BA6452C067723CE766F3B0BF53152",1},
 {"0101C90F01","0101C90F01","1C6D77F4CCC001FC487CDF93B4CD6AACBA172DABDF867F9948C4D1C70328E863",1},
 {"0101C90F11","0101C90F11","3C99516EB8F817018C0E6D619D0D9F368275A29D3D106F80B9742CCD8E867796",1},
 {"0101C90F11","0101C90F11","732DB4E3C877F1E4C69DD84FB59D4E895484943C7D8B067E28A8E46CC03D4C9D",1},
 {"0101C90F11","0101C90F11","3609FFE91BA083E0A15FDFD9F2F0640CA73C5FF0C2A0599B607A121F14F329FD",1},
 {"0101C90F11","0101C90F11","87CB3823D95C241DC47C3E93AB99980910475E5ABF82613B8FB83406AD31FD8E",1},
 {"0101CD1801","0101CD1801","2DE9A3F860954755D1BBF1C167FC3033EFC3DCA119862581CB70DB75ABEE829A",1},
 {"01011E0F01","01011E0F01","9111412DE0E5A203F225794C1EBA62E85ADEBAF2BC6FD0C266EDB45B19D49081",1},
 {"01011E0F01","01011E0F01","3FD5ECCBBD2AA1D5D89DFE10E5D2DB2651A301B26622CB5573A8210AC917519A",1},
 {"01011E0F01","01011E0F01","1AD0BF4DB06341359A82F2ECCB7DB157500A42E4ED139A865A4747080608FDC6",1},
 {"01011E0F01","01011E0F01","7256122BDA80277349A78BB897B1CD247DFDFE5E6447B45A311EE0616CD01557",1},
 {"01011E0F01","01011E0F01","D7B3ED89E3F03E30D41D6D7175970CCE70266983CE099E6AEBCCD414BF8CA0F5",1},
 {"01011E0F01","01011E0F01","9A435B79344964FCEA72BD2AD8CAFB19FAD2F026C1407B4B11816E975348B686",1},
 {"01011E0F01","01011E0F01","1233F5017B03122BDC8F23C364ECDE5AAB5FC2D6AB140DE03AC32A16E230715F",1},
 {"01018B0F01","01018B0F01","F75E2FF654DCA28F585CB219FE5431319815E756DB133C44DCC80D4A5FC2CB04",1},
 {"01018B0F01","01018B0F01","DC00DDB66EBC2B44C386D8470320AC3D59387FD1E334B77C9419D57DF5CB0228",1},
 {"01018B0F01","01018B0F01","937616C6AB58BD5472342BB8DCC8C312A1B3971150EE632520F9249F56EEF1BD",1},
 {"0101CA0F01","0101CA0F01","0C27B1C948C3592718DDB1C151571AB21170B445AF934E5E517F970E09AD14E8",1},
 {"0101CA0F01","0101CA0F01","5BC99315864226B7590D0D2A122601F9CAF06E3CAE255FEE65925B6A6BD17B0E",1},
 {"0101CA0F01","0101CA0F01","D28F2D78F55149785DF8EB3F76D10FF26FDC02803B0A3F8971DA5C123ACE349A",1},
 {"0103920F01","0103920F01","BEE377AEF24D37CC32BD1FA7DD6058EEA4B5C6DFBCDAFE68452B54F7EF814271",1},
 {"0103920F01","0103920F01","2B39DCC1E80648E4D80B3C9661F7E60100E765E7D83552D79C1DC93AC5CA16E8",1},
 {"0104AF0F01","0104AF0F01","43605A0EEBC9B00CC50FBAD95DD2A33188C23EFBC853332D4E418774C9D1867C",1},
 {"0100E80F02","0100E80F02","E0141A831E81FCE15B5673750F5804948933A61BAFE0BE38BCADF8E698C21315",1},
 {"0100E80F02","0100E80F02","132A1FB13BBB12BE30705DA7C7E4C19BFAF1253C585CC1B0621CB8130292EE11",1},
 {"0100E80F02","0100E80F02","0B5F29226498F5C7396E40A0F099D11B5977AF7F16B9B95DAF605288A6647882",1},
 {"0100E80F02","0100E80F02","459429B69B5C9EA5BE3107AEB49B5D1D40600C5B781012CECB0BBA4C6F0DF382",1},
 {"0100E80F02","0100E80F02","2FCB11B3ABCC509189924477DD0784B822CA8AEA561CF6C1284892F366A3A287",1},
 {"0100E80F02","0100E80F02","265835B36D45D2838184B993C5B59A8C50A4C5AA121C0D012E575BB78AC8FCD5",1},
 {"0100E80F02","0100E80F02","EF2AD54E3373FCC39E24D1A296F2CD604A2237B07069B48D5636B35ACF1806EE",1},
 {"0101A10F01","0101A10F01","2285BB2CBB9889DC94793952FF6E08988DB037BF82917FE5DE077679B7653D08",1},
 {"0101A10F01","0101A10F01","9DC1AF9F126CC392A6536C4901F763DCB81BA0C2333E132C0039003866EA237D",1},
 {"0101A10F01","0101A10F01","86D08ABC56E80FBF3DC7D62F896A0561EE1CAB3E1693DC1FCFD3243E04564A33",1},
 {"0101A10F01","0101A10F01","27B9CEE2C1D6370654C9F49289D5BF454B535E3FFA6BFC55EBA158E47B38D6C8",1},
 {"0104D90F01","","4C549BBBCAACCF41C2E7DE33A5DD120C006876BA63BE765C17BD8ED483EB8804",5},
 {"0104D80F01","","5D2DB573E81EF1E49347122C08FAAF55C7B779376E71D1B671AA620A8D785A87",5},
 {"0104D80F01","","EBF7B295D6CAFD8EE815604BE58EA4588D96BDB0724F5E04B7DA2946CDEEEB61",5},
 {"0104D80F01","","C6844E0D34E9BFFBAD41E2965CE33C365655774126628919DBA316A3EC2E24F2",5},
 {"0101E20F01","","2D38D76B409E60228689D9E7994916F365E705B7668196FD2EF02E5A85BDCA2F",4},
 {"0101E20F01","","B0A5C19FF14D4718C2BFB4B5CCEE035F7FAB9A07E285A263F921C66E9D0CB2AD",4},
 {"0101E20F01","","2F4C7D34955FECB52FA53E87D94721B75BC37053F1D34CD005749254BF3365E7",4},
 {"0101C50F01","","0567BAD9851A81854D34B8615626260A61C81C39233B7324BD8D73AFD0F9E967",4},
 {"0101C50F01","","851B11989EA0DB2D4DA0C2D068A3BEF51907B716AC98CB03A8286AE5DE28D11D",4},
 {"0101C50F01","","1BD0A8706827B4891BAD428FCFA01025BCD2E4E769328C281E27B5A38E94E589",4},
 {"0102460F01","","BFB4B0B35B4FC59E59E4A9385B78CE834CF388604196855C9970B3EFA215DF96",4},
 {"0102460F01","","D2E77DDF37D064A9730732579B07C2007127F64E59A25350ECB9A9EF820FC425",4},
 {"0102460F01","","DD4BCCD94394CE7E092DED597DBBBE5A9C07826D040B37B2195AB15E4008230A",4},
 {"0102460F01","","3B8A1EDAE814804EC480E33719E927FDFF3CF5252C4FFAA1D04BADCC524EED46",4},
 {"0102460F01","","EBB5888F4F2FBD701803BCCA5530C1992FE5E8E7D80E207E6C10C72E7CEEA74D",4},
 {"0102460F01","","276E8DC412EB23A06B8C46C943FD12410C5D9D358BF62F0291A1EDC80C04490C",4},
 {"0102460F01","","5B4E315EA5E7BD0C224D978F4058F1FA6EBB693259733297509DF755710D5A18",4},
 {"0102460F01","","1E9AADDB993BD98289481CE4846A637467FDFF86F82C9E9DCFEEC517A03AB088",4},
 {"0102460F01","","9B6E6605FAE58F6F790065CEA89FCF043B64DE7B314BD10E144AD75980AEDA90",4},
 {"0103080F01","","77B8A989737E8EE4AF0A11797EE1DC01E6C233EB23025BD70C11B7EB9115DA95",4},
 {"0103080F01","","7EA74753A21F15CF6BBC034E5F19206BE6A4EED6DD921C700A2A19E1DF659DDF",4},
 {"0103080F01","","E317E9FDF86D9A0DFE1A49E7E30B159695F83D4A71F8ABB6BE46380B63CAA165",4},
 {"0103090F01","","EE8E0E50DA1E9DEBC43E841FABA20A7333CDE3BC5CAC7AE289E2CC766F23EF34",4},
 {"0103090F01","","A270E5C00B47E4F779BCFE5AC8A5B9987B6A9FB33860BD42DF2F333E2EDCE043",4},
 {"0103090F01","","4A23D97FBCB186F2BB95304B1B068C3D87C1CFDF42A48862F26DB9A8848561CD",4},
 {"0103090F01","","5D2D1C42BF2C931728730B99E02737FDB27A2E5DFE5EA4D5127209C5BF56F79A",4},
 {"0103090F01","","8BEEDE78B26EF2FB515EFE1736131657208CA5DBBEB31ED5495AC304CD35BAF1",4},
 {"0101230F01","","267B7A8BD63217B037E0D78D7107C190C334BE06D06543F7F8D91CA54C2CB74F",4},
 {"0101230F01","","3FC4F38B4C198ADFC51D23CE4C6A98846C07AB493A78B69E207D9DC54090FC0F",4},
 {"0101230F01","","32BDC6055C947562DBBD630027A8D20689E3654F258B25E3C79E926C0B55FA15",4},
 {"0101230F01","","917AD493CC09BA699F28E996179BF1B2600E24537E918846098647274963A4C5",4},
 {"0101230F01","","5B5D550C77100EA50762E9B462C2BACCBBC72BCA223C60C07151AF3B9F5F8E4C",4},
 {"0101230F01","","BED4F833B2BAEB24E6DA85FE754269E1E69E9CE974BB771CE801D83D6EA5C398",4},
 {"0101230F01","","B918BCD87D3091A7A242503EC118A424035812B2E8471EA7253B792D4CA8A40A",4},
 {"0101230F01","","3431258B6E66656B7226711D0EBF86FBD19F9CD5A8260EE0A6C35E97A5A50F32",4},
 {"0101730F01","","BD1AEF63FDA142C9ECFADBFE93C540B6460944D419038D2DBB24777247764E28",4},
 {"0101730F01","","1A7FE3733771193C16AE356CFF0B9B9E1E3DF1E85F50B2D2A4964604D8FCB8F2",4},
 {"0101730F01","","801B05EF7618FCA9221C73920E664B887A2CDF5AE3ADB8BFCD654900B2D5FE2C",4},
 {"0101730F01","","595B411B9B604D8EF733A448CD8CE54586CEF5FAEF477FA74FCF4DFA440E3492",4},
 {"0101690F01","","0AC55E33746FD0C14FD5CB2C01F8156515D6C754D64C929B32FFDF9977CD3AAA",4},
 {"0101690F01","","064C48B938FD3589322C17B9EDB3C1ED0382B88E5FAE34A636CA16F7991467D0",4},
 {"0101690F01","","9D854313F3FD94FAA1547A0DA95AC69C02E974B6C79D3021FF3973547B530B75",4},
 {"0101690F01","","40DBDD6574F01AB00F9BBDDD1EE42009C4B1ECAB5F3FAA17032CAF3E726AC470",4},
 {"0101690F01","","927C8016F7DACA84F7FF331DA08B379C25C4013D3DDAEDE4489969EA72DE7714",4},
 {"0101690F01","","59DD9405BB015EFBBB0C74C5FD517DB54730601F71BD45C4987D9841D631FC16",4},
 {"0101BE0F01","","067E5B5B094627F362604F059AB245C6EC2CB823BBA691B4745BFAB00884DCEF",4},
 {"0101BE0F01","","45EDF5EC572032FF6CF8F5E7980278494BDC91D11C53DF2076B0B1E30B91E677",4},
 {"0101BE0F01","","9D4C79A13833F1C8EB1DCC5DC43509A480628E8869EACCA7081F0F3E694EF6C0",4},
 {"0101BE0F01","","FF2884EB67630C817970514932B9C6E6367E5C83E1697E44863CDF8167BD27CB",4},
 {"0101BE0F01","","5D858B979C1AC42B16F1C1EE55F1B56E4744E8DE2F97D8F8CE3F8AEDEA646474",4},
 {"0101BE0F01","","954A92F266C5F2204802DA8DEB6E1B463231A3B5ECF09571C2B92047E1E2FA20",4},
 {"0101AE0F01","","59E48D11BB78B61A3A9C2D630D9F1C8EF12F1116416460721FE22C16F0ABE0A7",4},
 {"0101AE0F01","","F22F783F6E265E236383880C10202E86428A24EA48740FF628FC05BE05D7D2B7",4},
 {"0101AE0F01","","1ED04E43ED11ADA50790308EB01D0B1217ADF4AB85747448FD7E0F5E7BF7976A",4},
 {"0101AE0F01","","231A76D8292A94C8B331A5818D0699934EEC76EFDF12D6DA01B1A4F974887C03",4},
 {"0101AE0F01","","36E9C6ABA108999CA1EA4F7DC583F28144EF6ED4037B5B5DA4D3135EC62E1CEC",4},
 {"0101C40F01","","D07D1772CCB47B2CD69F8E8244D51482AF914BEECA53986FF29EC304C0412536",4},
 {"0101C40F01","","2E2471BF406E1275EFA6046C35D6DB627290602BEF3FCE596835CAA936563185",4},
 {"0101C40F01","","51D26FD30DFE9358E77E9D004D4862066C5CC561D71EF447A06A183BA692F4ED",4},
 {"0101C40F01","","F31C50C696D5C74472F93DF3493D64573E6420279FBDAC60B30122267C61779F",4},
 {"0102450F01","","55EE5E3A19EDE1ACEA57D65F710CBE6318AC6112D3853C79B69A48A4B9846323",4},
 {"0102450F01","","0EE913AF27345D3EBDF63E2888B8A528159DEB3228E3B0189A9E2A7922C10D3E",4},
 {"0102450F01","","65A0CF0FBB021C4AE92519AE3DB18B4DCBF19A6A816AAC8DFEFE2A87D33D56B3",4},
 {"0102450F01","","0E2E3C589BF1AF368397F71C65F82600D7B44708FA085E50230029F50ABA5ABA",4},
 {"0102450F01","","E3EF1BA09FCE2B14EB863702B007A87F391EDA80DD7C4298C8D3F50EE834C037",4},
 {"0103060F01","","A39938BF777AEA5E365B52DC91EA476C538E96E346BE47BE76CB97D9AB9CBE9C",4},
 {"0103060F01","","56956E9F6CE31BC3733A9DEE6EB283618BD1A53ECF1884189021CFF905A032ED",4},
 {"0103060F01","","83F0CFBE6AFF8A0B2F1736C61489E13233A8DA5FDE7863E9D4CFE679A3117084",4},
 {"0103060F01","","0B6D704A5DFE6EC5C0EA24532B93A80762071AED9F65F207757E1741F0314D5B",4},
 {"01046B0F01","","1FDACFB1E3B449115C508C0A618D11A3DC69514422831B8A3AF6BAD88B42B425",5},
 {"01046B0F01","","EEFE3B777CBB77BE9628ADC3D904D19212D70F6827A86B16913D0D377923476B",5},
 {"01046B0F01","","ADB10835B29FD998C8DE62C8783B89F0E3756AF745A3202BF212833918B3B6D4",5},
 {"01046B0F01","","D27190A5CCDACFDAA4540CCF153B9B346BD9036A7A2B11CCCB2BEF9E65CFE5A7",5},
 {"01046B0F01","","3C4CF53518A4114F4A6F1092B6A9318AAAAE367B7FE24EA9957D08E9EFE7382A",5},
 {"0101200F01","0101200F01","5B47C4C9FDD0EC54D95E52816905290805BDD0AB33BF2D54F87E9A4EFC0A05E5",1},
 {"0101200F01","0101200F01","C6493FA387705E4DC97A53C6FD7B66B2A46111D52BC0994E3DDD6D8A24F2E565",1},
 {"0101F30F01","0101F30F11","12A913EDA07359F3596936CED63696ADF13BC08232FBE06D7F8BBB331C003673",1},
 {"0101F30F01","0101F30F11","AE725989C02B66AD83B6CBF09D18D256C242B19C858330B92CCDE71FCAFB0B39",1},
 {"0102E70F01","0102E70F01","444086A5672D2560608B9A74B207E89A0A60A5EE9C1B5A3C518A0C14FFC8495A",1},
 {"0102E70F01","FFFFFFFFFF","AE725989C02B66AD83B6CBF09D18D256C242B19C858330B92CCDE71FCAFB0B39",1},
 {"01037B0F01","","9A2C93A55D7164D7FA0143B811DA2312C3D1667E0DA252012D32C157FE6F3FA9",4},
 {"01037B0F01","","1CE005996668B031FB5ADD067854C2A64A38ED704C21B0387587C3FE7E098770",4},
 {"0101340F01","0101340F01","A7CCABC8627F5B618F4808C3A70A3725EC10DE4049EEB7C2F9746D35FD2F6798",1},
 {"0101340F01","0101340F01","54C8BA6A72BE6FF88BD75B89463511FEA65CA1156A9A3C95B1EA9F994FF90929",1},
 {"0101340F01","0101340F01","B58FF9579D7F2E875D3FF93AAB5C5C04BF0014D21A73E932824650C92FECDFD2",1},
 {"0101340F01","0101340F01","55CACE6564949A961BA4B1F40B367EB0CC94D2CB6666E0375562C73998C6B47B",1},
 {"0101340F01","0101340F01","F868C17E90882F64AD6D39A5E2001C8E1D64612F7030C14D8A6079D1149554AC",1},
 {"0101340F01","0101340F01","631B118BE50C425F1287326A053FC180CB678361A11E8F39205EAF1C55190031",1},
 {"0101340F01","0101340F01","FA4A76AEFC44995375D0886D6B7EABB84A051DA0BCD34C32FAF09035F7A3E20D",1},
 {"0101340F01","0101340F01","693B0D3B1A383EC8AE530DF68BE1F7BE7A8C100B697200A87436B22865788F7A",1},
 {"01037A0F03","","43870F102BAD8F514D278274087B5498DEDE5C31EDF265ABAD43D989684EAD19",5},
 {"0103790F03","","AE386976298BB366DF410D15964E63F1E88F2BD625246CE4EE393AC92AD495AA",5},
 {"0102E30F01","","215A04CA6BEAC7A0ABDFCAB6E3D68DBBBCC2C05E7B0E637753EF00655F73F9CB",4},
 {"0102E30F01","","D6CFAA95D63CA0F856829B5CB55843F33C0B40972C50B7AC763FA9D4FFE7DA4E",4},
 {"0102320F01","0102320F01","64A361C8B3D97F0A8D5A9808DB34AF3B86DC7220DB53B1810A6FD849254A1E33",1},
 {"0102320F01","0102320F01","A058B9122D6C570FE1A6F8B0120B4BEF55D3BC8B022E43558BE160AE3F26508E",1},
 {"0102320F01","0102320F01","3CCE09E9CB57D407FA6EB16624C828083789DD90129A23A2AEBD80ACF29BB07C",1},
 {"0102320F01","0102320F01","3D455F5C93444EEBC0CA4BF1BD97B83DBEC7DCC94F980DE53F38EB48C3F740F8",1},
 {"0102320F01","0102320F01","55607468A037120BA0534138756DF23EC9B62FD040449820F676A9E85BAC63B3",1},
 {"0101870F02","0101870F02","A4434254183F59DDDFECFA9EADC392713F971DB438CDDD848DD721E0A879F0B2",1},
 {"0101870F02","01018B0F01","9685DB9C7AEBA4EE88F5F908F04F8C7B5162CFDF45B077F2A66465332A509C11",1},
 {"0101870F02","01018B0F01","FE238625D8F765BD68098C233CCC4F4FB0861DF08E9A007B268E3AC57C43FC64",1},
 {"0101A10F01","0101A10F01","2D241468A4303F61FD44432E8FA297A6D48D1097D2C27DDE1A32095B18C0091B",1},
 {"0101A10F01","0101A10F01","FF434335466FF06132AB2C536FD16AEB16B403DE583B89A00DBA054E64506722",1},
 {"0101A10F01","0101A10F01","5FBD0316C111F774ED4D6BACC1373437F3D67DAD3C0025F6792ADE59DD4586D8",1},
 {"0101A10F01","0101A10F01","E61424041AC75096BAEAFF988256F9BA9C6475B1AABB99BE7F7878E045B10BE6",1},
 {"0101C90F01","0101C90F01","EBBFF115AB5E5D2592404C27B6EF9C84476C82EE1D52678418D40C9C8A53E53A",1},
 {"0101C90F01","0101C90F01","7098FEB5C186AEA15B77D86F79CFB9460FF260362FD403AB160F05A57AD92335",1},
 {"0101C90F01","0101C90F01","375A2DD4629381585BBD91215912757A39D749094ED280A1F6DC9DA2ED76E64E",1},
 {"0101C90F01","0101C90F01","9E7305AEACB94300D22CAE288164D11406C4658FE6E698FAB186B02D953063B2",1},
 {"0101C90F01","0101C90F01","BAD9AB58D47FCC83E0EDF477914D8D7D0DDA10E12B810E235C1FCCD5F221D645",1},
 {"0101C90F11","0101C90F11","CB56978F4F4DD62FEEFA3C0F4C7FE467A93732531B893ACD53ED7A965B6CFE21",1},
 {"0101C90F11","0101C90F11","4144337610B498DB3EA60001C5A6FFA44C62B4F44B76ECBF6378560C87532A52",1},
 {"0101C90F11","0101C90F11","3707316F76FE37676CF0911504D3FB36D4F59C48CC8262BCF56452452A892733",1},
 {"0101C90F11","0101C90F11","EAAFCED2B0A22F507D706B298C13DBC0C7F8797DFABD769B60947E9D61D1CEF3",1},
 {"0101C90F11","0101C90F11","B95AD28DE7C238ADABE3C7B705319325981402B3EE9F99D113D188DA14C8F81D",1},
 {"0101C90F11","0101C90F11","3EC72F965500389BD6EB22FB48BED44A6744540B9DC97ADEE41BCD7FAC3DE047",1},
 {"0101C90F11","0101C90F11","49E4BE17B46CD84F0F3A22677FAE8B423A8FCB7C5986762741A617D3C033599A",1},
 {"0101C90F11","0101C90F11","CA2C2CB9026839713C75153E5BF8A44A3B754A7ED474353712D494AEA6B49F58",1},
 {"0101C90F11","0101C90F11","C08EEFABE2207E1123AE1C6AD4DF01008172CDC31FA367A7D89E6B63417866FD",1},
 {"0101C90F11","0101C90F11","BA2E1242BF25AE3883E6F9C065B8140C250C3BE5AC2D41E58BD0096AD48BD9B7",1},
 {"0101C90F11","0101C90F11","46CB449110CB5144B3FFC03815AF2A38BDC1D2637585172B75D67432DF72B654",1},
 {"0101C90F11","0101C90F11","7DF1084C915A9D84C5F7F00E77D88D3BB7E8D82AAC8E18D1D577D8B785F889E2",1},
 {"0101C90F11","0101C90F11","82CCCC8587D88CA434B6A1F7746675EEC620EF1F1338F57731316B81E2B10FB3",1},
 {"01018B0F01","01018B0F01","D6D38A441A562DF977651B19434A78D9A40E6609882199AABDFFFF7A4A0F50F1",1},
 {"01018B0F01","01018B0F01","871846FBE69FF19939492408CAD317552BD03137A7E239B7D6A9061C2A602E99",1},
 {"01018B0F01","01018B0F01","B903824202B82A378265B67F9FB59BD791085C0EBEAA2DEB6F66F11089CD3D25",1},
 {"01018B0F01","01018B0F01","9C82F43DA68A38F7444B32D54188A0E64156936895D3BBA8C21D78BA23CD2852",1},
 {"01018B0F01","01018B0F01","AC0DACDED8D1747A7B0A5A77F7C8DAC39F19ACA21EAF1F17EBBD2EA564DEC60E",1},
 {"0101CA0F01","0101CA0F01","E60403FC583736FD7A4954D580D338F6093E60731F526FBC8CD605345477BD5B",1},
 {"0101CA0F01","0101CA0F01","CF315D8A3B042483D920111CF8A1DEAC77A1E338602493D330064E5A695568A3",1},
 {"0101CA0F01","0101CA0F01","374ED4DDDEA8784902E35AFC1151B47FB4D7BB3D34C18C09BD45EFD22893E658",1},
 {"0101CA0F01","0101CA0F01","667AC1EE807E81F393A59719ED95B074E69EAB4BDE1931C9C2C0D8781749EE43",1},
 {"0101CA0F01","0101CA0F01","F834D377582CFA7760DB3728267AE2DDDDCEE8FC3170630FB8C71F26733F53C9",1},
 {"0101CA0F01","0101CA0F01","987096BA0CF2C16C2E5B95032A6EA4D083C1D3D772129E11DADDCCCF0450344A",1},
 {"0101CA0F01","0101CA0F01","800687185BB806F82A0F4427C2CCDC3E3C2CF1CF6843AA8E197C6E32C6E01816",1},
 {"0101CA0F01","0101CA0F01","0EDBD963A1E3E0FDB719A860BBD7F8A44A95BFC42AD45000BA924738BC92F050",1},
 {"0101CA0F01","0101CA0F01","552FEE8EA21CD74EAD98032C1247195F986C83457C9A1B98612149231F2E0B1D",1},
 {"0101CA0F01","0101CA0F01","99A4BD23D0D33A71DF5AF513FA834D192560EF142CE0787DB91D5EF13C22C20F",1},
 {"0103920F01","0103920F01","37099E1DFF557B3E4692786311FA591C6889818EB71AA15843E6DD9EA5833BEC",1},
 {"0101A10F01","0101A10F01","3D0281746D94094416D627130135293C9FD7F196474F80D06224B2FBF7DCAC22",1},
 {"0104D80F01","","55254CEDE948FEBCA795D7986F34D860F7C1198D2660D9694A4ABEB6FFD237D7",5},
 {"0101730F01","","C2A7D73A93B57048A4961B4D7839E1E558B610F828645FEDAA8A84F03A7E8B80",4},
 {"0101730F01","","46FAED62DF1D0ACBD8C65013D9A91026552B2457AD60AC58753C236BA59A9603",4},
 {"0101AE0F01","","F25D7D235D32724528A61CE7C5738AFDD2807727AB6DAF848A9FE98ED57DC83A",4},
 {"0101AE0F01","","08E47DC3A6F3AF5F10E692C2213C993C314749093A3A5F5334B55FF4C158ADDF",4},
 {"0101AE0F01","","3BFBF8EFDE61FD0EF86CFBB3973EE47D64566D6DE1F5176FF9A4CBAFB0DCC54B",4},
 {"0101AE0F01","","6D6A1ABCCB23E634CEE11810229C657D39F9869DB08219B5BFACD62E36DCEC24",4},
 {"0101AE0F01","","0C3C58CDF17019AB138309FA29BE1144F91FEC03AF0387A1D72D2C7B642B070F",4},
 {"0101C40F01","","261941C0DB08DB9B4328C43A5C5172DE39958CC05136FFB8D1B4D742EB9E7980",4},
 {"0101C40F01","","4FF8916B069E5F2B4A4FE877AF2F1D8A9631033865FAA471D119D028EBA97A31",4},
 {"0101C40F01","","43A5A334AF10B69FFAD59636E9C2BEE07ECCAAC215728DC9913ABB668270FEB2",4},
 {"0101C40F01","","E0DFF86BAC4521D6940F7ABDDC905C99002799C6048E3003D207E3569A1C59DA",4},
 {"0101C40F01","","CF3884E3D51EC15D4803C022FBB9B6E0FBA8F686A9F8A5CED794374780485A73",4},
 {"0101C40F01","","3B5E95485C447FB14CE0B2F83EC4E7374660341FF2453A17DFEA3D8F87A882CE",4},
 {"0101C40F01","","0D4C031AE37D08FCA9E7CA6FEDE40827AAF7BFBDFA115B55DF2B316B097E7184",4},
 {"0101C40F01","","70F23D8D492F70CA7D47FF060A0303F9F349D62487F6A8810F6B102A81F7324D",4},
 {"0101C40F01","","6BC1470AEB320142C14388C678E7DA8A9A339B6E8B0B3D10F842EEDF930DE0AB",4},
 {"0101C40F01","","D6DC2B56665D4193185515DDE3CE9B1A86B9F6FB80D2D49CEE268CADDD5DC933",4},
 {"0101C40F01","","E5F760A03B8DD0FED8B8CBE69CBCFA8EB75102B0DADDDA4C9383A80803CDA46F",4},
 {"0102450F01","","4A451284EDC0D27C810CE089B641AC543F97D35C3D53D0503FE60E02CC0E2349",4},
 {"0102450F01","","AC6EE727273B769B0DE4C9705847B65E3744D3CC090A3E206B448D45AED05B1B",4},
 {"0102450F01","","B9E85247360FC1A1D694C170B4C0F76CAE97E591D77EA75A72B2A8AE69A5E177",4},
 {"0102450F01","","27464414F313E40CDF1296C514D00BC2870F32DB9E28C31ECED43DE2BE9F884E",4},
 {"0102450F01","","865B0628B1759489008FCE91ECE634C6AE985297506C20C10AFA9C190AE340CA",4},
 {"0102450F01","","EC51DFBC29CF1918F1D1A5BD09510BA2EC8FEFDB595B87880BE59E5BFDEAB67E",4},
 {"0102450F01","","91F2AE4E8025AAD6A094179E2A25DC4EE32A5D43D31A369868D7AEF8FAAF202D",4},
 {"0102450F01","","864D445861E60032592AA2C773F1E0786014DCD85587AE8E22B79D6543FD08E0",4},
 {"0102450F01","","8E9B10146F01378DA48249C60E2082D62E06F906F2F25BB99F48EEBC6ECF281A",4},
 {"0102450F01","","84D57CCE4CDE8A5BABC8AE859AF0762EE9867AEB992019231FBB941ABAAA5D2A",4},
 {"0103060F01","","DFBE1381E543BDE106EA503895ECAE56F1ED6CC08DC2B89CEA605782E82365E0",4},
 {"01046B0F01","","23FA19941790E424B25FC4E9B68AA9C01D3926848E5E9ED9408BEF030C91462B",5},
 {"0101200F01","0101200F01","51F10A4A144C4C78C954C956D2DC9A1BF23589AD9022E0B7B2E2AABA44BB4B21",1},
 {"0101F30F01","0101F30F11","AA3A48B07B7B4C43E7442D61E96ECD9672EE24B49224E0372098F1E2C5AC77A1",1},
 {"0101F30F01","0101F30F11","045201C42E13EFA1B2C0F6555BF837A01CFE711C7E39CD0723AC81E5DDBF8FEB",1},
 {"0101F30F01","0101F30F11","9BC5379C38D23EC3BF111B89C72042731866C0401A33B03863E7E16EFDD157AC",1},
 {"0101F30F01","0101F30F11","F9F9DE06A82D16B74ADBF42AA54E13AB0A530187382268BF1102E71C826B26B1",1},
 {"0101F30F01","0101F30F11","33FB29136AC8C42C3474A4DAA1EC58F19665F9077F4FA95634F4F1319F353980",1},
 // V21: APK folders with uniquely matched part number; no ID in folder name.
 {"0104530F01","0104290F01","205DDD56BAF9CEF3B3587507F8CD4DD1AC622021346B17F8C3BBC37A8D73306F",1},
 {"0104530F01","0104290F01","6930C8A568468A12587454656D2E5E6AB49E35591CC291B10A3EC2B904855FF7",1},
 {"0100F30401","","C0FB37E60FBF38A8479166A5EF9CA0FDCC8B4F7C37DE97F9DADAAB1DB0DA0764",3},
 {"0100C50D02","0100C50D02","B5629A26870FD7F29084FFF7CD6140E1CB31016ADEEED8339367FA83C157A284",2},
 {"0100B80F01","0100B80F01","7B1C2B7E5FD91BC18DFB1A989E3E7672CEC47874D696773A60E788BCF11CC620",2},
 {"0100B80F01","0100B80F01","A62A68B985907D5DCE7D2F34137DB21A457D75B94FA509747F71B0C044565E0C",2},
 {"0100B80F01","0100B80F01","347C1AAFAC516D8419ABC9E81848C8A53BAB4568A4AF5FD0A207CE53394B5DDB",2},
 {"01011A0D01","01011A0D01","B8B22729FFD4975744648AB10BA615BC8C04C5D03AE099151C4D21A369052A33",1},
 {"0102DE0501","0102DE0501","33A0AB747586C873D4E126BD3491410C4A236DA589CDEB4B314E95680F565F58",1},
 {"0101CE0F01","","3E64B3C190E21F0279C63BD7AF98A0A158BBC6C113DE83F14AEF9DD2B0022AF3",4},
};
static const FPAppMapAlias* fpCatalog(const FPProfile& target,const String& sha){
 for(const auto& a:FP_APP_MAP_ALIASES)if(!strcmp(a.targetId,target.id)&&sha.equalsIgnoreCase(a.sha))return &a;
 return nullptr;
}
static bool fpCatalogMode(const FPProfile& p,uint8_t mode){return p.mode==mode||(p.mode==5&&mode==6);}
static bool fpPostFlashIdMatches(const String& observed,const String& original,const String& expectedImage) {
 return observed.length()>0 && (observed.equalsIgnoreCase(original) ||
    (expectedImage.length()>0 && observed.equalsIgnoreCase(expectedImage)));
}

const size_t HONDA_ECU_DB_COUNT = sizeof(HONDA_ECU_DB) / sizeof(HONDA_ECU_DB[0]);

bool lookupHondaEcu(const String& rawHexId, HondaEcuInfo& outInfo) {
    const FPProfile* p=fpProfile(rawHexId);
    if(p){outInfo={p->id,p->part,p->model,int(p->size/1024),strcmp(p->vendor,"Shindengen")==0?2:1};return true;}
    for (size_t i = 0; i < HONDA_ECU_DB_COUNT; i++) {
        if (rawHexId.equalsIgnoreCase(HONDA_ECU_DB[i].hexId)) {
            outInfo = HONDA_ECU_DB[i];
            return true;
        }
    }
    return false;
}

// ==========================================
// DESKRIPSI KODE DTC SENSOR HONDA FI
// ==========================================
String getHondaDtcDesc(uint8_t b1, uint8_t b2) {
    uint16_t code = (b1 << 8) | b2;
    switch (code) {
        case 0x0101: return "MAP Sensor - Tegangan Rendah";
        case 0x0102: return "MAP Sensor - Tegangan Tinggi";
        case 0x0701: return "ECT / EOT Sensor - Tegangan Rendah";
        case 0x0702: return "ECT / EOT Sensor - Tegangan Tinggi";
        case 0x0801: return "TPS Sensor - Tegangan Rendah";
        case 0x0802: return "TPS Sensor - Tegangan Tinggi";
        case 0x0901: return "IAT Sensor - Tegangan Rendah";
        case 0x0902: return "IAT Sensor - Tegangan Tinggi";
        case 0x0B01: return "VSS (Speed Sensor) - Tidak Ada Sinyal";
        case 0x0C01: return "Injector - Malfungsi Rangkaian";
        case 0x1501: return "O2 Sensor - Malfungsi";
        case 0x1D01: return "IACV - Malfungsi Rangkaian";
        case 0x2101: return "ECM EEPROM - Malfungsi";
        case 0x3401: return "CKP Sensor - Tidak Ada Sinyal";
        case 0x3601: return "Bank Angle Sensor - Tegangan Rendah";
        case 0x3602: return "Bank Angle Sensor - Tegangan Tinggi";
        default:     return "Sensor Error (" + String(b1) + "-" + String(b2) + ")";
    }
}

// ==========================================
// VARIABEL STATE & BUFFER GLOBAL
// ==========================================
String rxBuffer = "";
String deviceUniqueId;
static bool fpFactoryIdValid = false;
bool isDeviceBound = true;
bool isSimulationMode = false;

// ==========================================
// IDENTITAS ASLI ESP32: factory base MAC (eFuse), bukan MAC Bluetooth.
// NVS lama tidak dibaca atau dihapus. Tidak mengubah base MAC sistem.
// ==========================================
static bool fpFormatFactoryMac(const uint8_t mac[6], char (&id)[13]) {
    id[0] = '\0';
    bool any = false;
    for (unsigned i = 0; i < 6; ++i) any |= mac[i] != 0;
    if (!any || (mac[0] & 1u)) return false;
    static const char hex[] = "0123456789ABCDEF";
    for (unsigned i = 0; i < 6; ++i) {
        id[2*i] = hex[mac[i] >> 4];
        id[2*i+1] = hex[mac[i] & 15u];
    }
    id[12] = '\0';
    return true;
}
static void initFactoryChipId() {
    uint8_t mac[6] = {};
    char id[13];
    const esp_err_t rc = esp_efuse_mac_get_default(mac);
    fpFactoryIdValid = (rc == ESP_OK) && fpFormatFactoryMac(mac, id);
    deviceUniqueId = "";
    if (!fpFactoryIdValid) {
        Serial.printf("[CHIP ID ERROR] Factory eFuse MAC invalid; rc=%d\n", int(rc));
        return;
    }
    deviceUniqueId = String(id);
    Serial.println("[CHIP ID] Factory eFuse: " + deviceUniqueId);
}

// State Transfer File BIN & OTA
File uploadFile;
bool isUploading = false;
bool isOtaUpload = false;
String uploadFilename = "";
size_t uploadTotalSize = 0;
size_t uploadReceivedBytes = 0;
int uploadChunkSize = 256;
int uploadTotalChunks = 0;
int lastChunkSeq = -1;
unsigned long lastUploadActivityMs = 0;
// BIN is not ready until explicit upload_end and on-disk CRC validation.
bool binUploadVerified = false;
String detectedEcuId = "";
String verifiedBinEcuId = "";
String uploadBoundEcuId = "";
size_t verifiedBinSize = 0;
bool binHasExpectedCrc = false;
uint32_t binExpectedCrc = 0;
static bool fpWaitWrite = false;
static uint32_t fpWaitWriteSince = 0;

// R39: explicit, session-bound recovery profile. A damaged raw ID is not a hardware ID.
static bool fpR39Armed=false;
static uint32_t fpR39Epoch=0, fpR39LastInfoEpoch=0;
static bool fpR39FreshInfo=false, fpR39ConfirmedInfo=false;
static String fpR39Raw, fpR39Original, fpR39BackupSha;
static bool fpR39Hex(const String& v,size_t n){
 if(v.length()!=n)return false;
 for(size_t i=0;i<n;++i){char c=v[i];if(!((c>='0'&&c<='9')||(c>='A'&&c<='F')||(c>='a'&&c<='f')))return false;}
 return true;
}
static bool fpR39Session(){return fpR39Armed && SerialBT.hasClient() && fpR39Epoch==fpBtEpoch.load(std::memory_order_relaxed);}
static bool fpR39Eligible(const FPProfile& p){
 if(!fpLayout(p))return false;
 if(p.mode>=1 && p.mode<=3)return !strcmp(p.vendor,"Keihin") && p.idOffset>=0 && uint64_t(p.idOffset)+5<=p.size;
 return p.mode>=4 && p.mode<=6 && !strcmp(p.vendor,"Shindengen");
}
static const FPProfile* fpR39RecoveryProfile(const String& raw){
 if(!fpR39Session() || !raw.equalsIgnoreCase(fpR39Raw))return nullptr;
 const FPProfile* p=fpProfile(fpR39Original);
 return p && fpR39Eligible(*p)?p:nullptr;
}
// R41: exact byte count, never round, truncate, pad or infer size from a filename.
static bool fpR41SizeMatches(size_t actual,uint32_t expected,uint32_t knownRawSize){
 return expected!=0 && actual==expected && (!knownRawSize || knownRawSize==expected);
}
static bool fpR41Capacity(const String& raw,size_t actual,uint32_t& expected,uint32_t& knownRawSize){
 const FPProfile* live=fpProfile(raw);
 const FPProfile* recovery=fpR39RecoveryProfile(raw);
 const FPProfile* p=recovery?recovery:live;
 expected=p?p->size:0;
 knownRawSize=live?live->size:0;
 return raw.length()>0 && (!fpR39Armed || (recovery && fpR39ConfirmedInfo)) &&
        p && fpLayout(*p) && fpR41SizeMatches(actual,expected,knownRawSize);
}
static String fpR41CapacityError(size_t actual,uint32_t expected,uint32_t knownRawSize){
 String err="BIN/ECU capacity mismatch or unconfirmed profile; no erase; expected=";
 err+=String(expected);err+=" actual=";err+=String((unsigned long)actual);
 err+=" knownRaw=";err+=String(knownRawSize);
 Serial.println("[R41 CAPACITY BLOCK] "+err);return err;
}
// R44: exact recovery tuple registry. Raw recovery IDs are not unique hardware IDs.
// Default is the operator-selected Sonic bench profile that reached final ACK in R43.
// For another physical ECU, verify its label/backup before registering a tuple.
// No guessed prefix, geometry-only match, automatic erase, or automatic WRITE.
#ifndef FP_R40_RECOVERY_ORIGINAL
#define FP_R40_RECOVERY_ORIGINAL "0101C90F11"
#endif
#ifndef FP_R40_RECOVERY_RAW
#define FP_R40_RECOVERY_RAW "0103250000"
#endif
#ifndef FP_R40_RECOVERY_BACKUP_SHA
#define FP_R40_RECOVERY_BACKUP_SHA "B95AD28DE7C238ADABE3C7B705319325981402B3EE9F99D113D188DA14C8F81D"
#endif
#ifndef FP_R44_AUTO_DEFAULT
#define FP_R44_AUTO_DEFAULT 1
#endif
static bool fpR44AutoEnabled=FP_R44_AUTO_DEFAULT!=0;
static bool fpR44AutoSelected=false;
static bool fpR44RegistryReady=false;
struct FPR44Entry { String original, sha; };
enum class FPR44Lookup { None, Match, Conflict };
static bool fpR44EntryValid(const String& raw,const FPR44Entry& e){
 if(!fpR39Hex(raw,10)||!fpR39Hex(e.original,10)||!fpR39Hex(e.sha,64)||
    raw.equalsIgnoreCase(e.original)||raw.equalsIgnoreCase("0000000000")||raw.equalsIgnoreCase("FFFFFFFFFF"))return false;
 const FPProfile* p=fpProfile(e.original);
 if(!p||!fpR39Eligible(*p)||fpProfile(raw))return false; // never shadow a known normal ID
 for(const auto& r:FP_REFS)if(e.sha.equalsIgnoreCase(r.sha)&&strcmp(r.id,p->id))return false;
 return true;
}
static bool fpR44Same(const FPR44Entry& a,const FPR44Entry& b){
 return a.original.equalsIgnoreCase(b.original)&&a.sha.equalsIgnoreCase(b.sha);
}
static String fpR44Key(String raw){raw.toUpperCase();return raw;}
static FPR44Lookup fpR44Resolve(const String& raw,const String& stored,bool exists,FPR44Entry& out){
 out=FPR44Entry{};
 if(!fpR39Hex(raw,10)||fpProfile(raw)||raw.equalsIgnoreCase("0000000000")||raw.equalsIgnoreCase("FFFFFFFFFF"))return FPR44Lookup::None;
 const FPR44Entry builtin{String(FP_R40_RECOVERY_ORIGINAL),String(FP_R40_RECOVERY_BACKUP_SHA)};
 const bool hasBuiltin=raw.equalsIgnoreCase(FP_R40_RECOVERY_RAW) && builtin.sha.length()!=0;
 if(hasBuiltin&&!fpR44EntryValid(raw,builtin))return FPR44Lookup::Conflict;
 if(exists){
  if(stored.length()!=75||stored[10]!=':')return FPR44Lookup::Conflict;
  const FPR44Entry saved{stored.substring(0,10),stored.substring(11)};
  if(!fpR44EntryValid(raw,saved)||(hasBuiltin&&!fpR44Same(saved,builtin)))return FPR44Lookup::Conflict;
  out=saved;return FPR44Lookup::Match;
 }
 if(hasBuiltin){out=builtin;return FPR44Lookup::Match;}
 return FPR44Lookup::None;
}
static FPR44Lookup fpR44Lookup(const String& raw,FPR44Entry& out){
 if(!fpR39Hex(raw,10)||fpProfile(raw))return FPR44Lookup::None;
 if(!fpR44RegistryReady)return FPR44Lookup::Conflict;
 Preferences prefs;
 if(!prefs.begin("fp_recovery44",true))return FPR44Lookup::Conflict;
 const String key=fpR44Key(raw);const bool exists=prefs.isKey(key.c_str());
 const String saved=exists?prefs.getString(key.c_str(),""):String("");prefs.end();
 return fpR44Resolve(raw,saved,exists,out);
}
static bool fpR43CandidateMatch(const String& raw){
 return fpR39Hex(String(FP_R40_RECOVERY_ORIGINAL),10) && fpR39Hex(String(FP_R40_RECOVERY_RAW),10) &&
        raw.equalsIgnoreCase(FP_R40_RECOVERY_RAW) && !raw.equalsIgnoreCase(FP_R40_RECOVERY_ORIGINAL) &&
        !raw.equalsIgnoreCase("0000000000") && !raw.equalsIgnoreCase("FFFFFFFFFF");
}
static bool fpR42BinReady(String& err);
static void fpFinishWriteStorage(JsonDocument& res,bool activeTransfer,bool recovery);


// State Streaming Live Data
bool hondaLiveActive = false;
unsigned long hondaLiveInterval = 50;
unsigned long lastHondaLiveMs = 0;

bool hondaDiagSensorActive = false;
unsigned long hondaDiagInterval = 200;
unsigned long lastHondaDiagMs = 0;

bool ymhLiveActive = false;
unsigned long ymhLiveInterval = 50;
unsigned long lastYmhLiveMs = 0;

bool obd2LiveActive = false;
unsigned long obd2LiveInterval = 100;
unsigned long lastObd2LiveMs = 0;

// State AutoMap & Yamaha CO
bool autoMapActive = false;
String autoMapMode = "tps";
int currentYmhDCode = 1;
int currentYmhCoValue = 0;

// State SCU / Smartkey I2C EEPROM
uint8_t scuEepromBuffer[512];
size_t scuEepromSize = 0;
uint8_t scuI2cAddr = 0x50;

// V28: SSD1306 I2C 128x64, no external display library. All display traffic
// runs in a low-priority task. Share the bus safely with existing SCU EEPROM.
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
static SemaphoreHandle_t fpI2cMutex = nullptr;
struct FPOledBusGuard {
    FPOledBusGuard(){if(fpI2cMutex)xSemaphoreTake(fpI2cMutex,portMAX_DELAY);}
    ~FPOledBusGuard(){if(fpI2cMutex)xSemaphoreGive(fpI2cMutex);}
};
enum class FPOledPhase : uint8_t { Idle, Detect, Upload, Ota, Ready, Check, Prepare, Write, Finalize, FinalAck, Reconnected, Failed, Recovery, DtcRead, DtcFailed, DtcClear, DtcClearOk, DtcClearRemaining, DtcClearPartial, DtcClearFailed, EcuReset, EcuResetAck, EcuResetFailed };
struct FPOledState {
    FPOledPhase phase=FPOledPhase::Idle;
    bool bt=false, partial=false;
    uint8_t percent=0, count=0;
    uint8_t menu=0, selected=0; // R59: 0=status, 1=root, 2=Honda, 3/4=Yamaha, 5=info
    uint32_t resultSince=0;
    uint32_t waitSince=0, waitMs=0;
    uint8_t view=0; // diagnostic overlay, not a connection or verification claim
    char line1[22]={},line2[22]={},line3[22]={};
    char id[11]={}, part[22]={};
    char dtc[36][22]={};
};
static FPOledState fpOledState;
static portMUX_TYPE fpOledMux=portMUX_INITIALIZER_UNLOCKED;
static uint8_t fpOledAddress=0;
static std::atomic<bool> fpR59PanelReady{false};
// R60: local diagnostic ownership is independent of Bluetooth. 0=none,
// 1=FI DIAG, 2=OBD2 read, 3=OBD2 clear, 4=CO bench probe.
static uint8_t fpR60Owner=0;
static uint32_t fpR60OwnerEpoch=0,fpR60ConfirmAt=0;
static const char* fpR60FiLabel="YAMAHA OBD1";
static bool fpR60LocalLink(){return fpR60Owner && fpR59PanelReady.load() && !SerialBT.hasClient() && fpBtEpoch.load(std::memory_order_relaxed)==fpR60OwnerEpoch;}
static bool fpR60DiagLink(){return fpR60Owner ? fpR60LocalLink() : SerialBT.hasClient();}

static uint8_t fpOledPixels[1024];
static void fpR59MenuSet(uint8_t menu,uint8_t selected){
    portENTER_CRITICAL(&fpOledMux);
    fpOledState.menu=menu;fpOledState.selected=selected;
    portEXIT_CRITICAL(&fpOledMux);
}
static void fpR59MenuClose(){fpR59MenuSet(0,0);}
static void fpOledCopy(char* dest,size_t n,const char* src){if(!n)return;size_t i=0;if(src)for(;i+1<n&&src[i];++i)dest[i]=src[i];dest[i]=0;}
static void fpR60View(const char* a,const char* b="",const char* c="",uint32_t wait=0,uint8_t view=1){
    const uint32_t now=millis();portENTER_CRITICAL(&fpOledMux);
    // Programming recovery/final ACK warnings outrank all new diagnostic UI.
    if(fpOledState.phase!=FPOledPhase::Recovery&&fpOledState.phase!=FPOledPhase::FinalAck&&fpOledState.phase!=FPOledPhase::Reconnected&&
       fpOledState.phase!=FPOledPhase::Upload&&fpOledState.phase!=FPOledPhase::Ota&&fpOledState.phase!=FPOledPhase::Prepare&&fpOledState.phase!=FPOledPhase::Write&&fpOledState.phase!=FPOledPhase::Finalize){
      fpOledState.view=view;fpOledState.waitSince=wait?now:0;fpOledState.waitMs=wait;
      fpOledCopy(fpOledState.line1,sizeof(fpOledState.line1),a);
      fpOledCopy(fpOledState.line2,sizeof(fpOledState.line2),b);
      fpOledCopy(fpOledState.line3,sizeof(fpOledState.line3),c);
      fpOledState.menu=0;fpOledState.selected=0;fpOledState.phase=FPOledPhase::Idle;
    }
    portEXIT_CRITICAL(&fpOledMux);
}
static void fpR60ViewClear(){portENTER_CRITICAL(&fpOledMux);fpOledState.view=0;fpOledState.waitMs=0;portEXIT_CRITICAL(&fpOledMux);}
static void fpOledPhase(FPOledPhase p,unsigned pct=0){
    portENTER_CRITICAL(&fpOledMux);fpOledState.menu=0;fpOledState.selected=0;fpOledState.view=0;fpOledState.waitMs=0;fpOledState.phase=p;fpOledState.resultSince=0;fpOledState.percent=uint8_t(pct>100?100:pct);portEXIT_CRITICAL(&fpOledMux);
}
// V29: diagnostic result screen is temporary; cached DTCs remain separate.
static FPOledPhase fpClearResultPhase(bool ack,unsigned required,unsigned optional,int count){
    if(!ack)return FPOledPhase::DtcClearFailed;
    if(count>0)return FPOledPhase::DtcClearRemaining;
    return required==4&&optional==2?FPOledPhase::DtcClearOk:FPOledPhase::DtcClearPartial;
}
static bool fpOledResultPhase(FPOledPhase p){
    return p==FPOledPhase::DtcClearOk||p==FPOledPhase::DtcClearRemaining||p==FPOledPhase::DtcClearPartial||p==FPOledPhase::DtcClearFailed||p==FPOledPhase::EcuResetAck||p==FPOledPhase::EcuResetFailed;
}
static void fpOledDiagResult(FPOledPhase p){
    const uint32_t now=millis();
    portENTER_CRITICAL(&fpOledMux);fpOledState.view=0;fpOledState.waitMs=0;fpOledState.phase=p;fpOledState.percent=0;fpOledState.resultSince=now;portEXIT_CRITICAL(&fpOledMux);
}
static void fpOledLink(bool connected,bool recovery,bool pending){
    portENTER_CRITICAL(&fpOledMux);
    fpOledState.menu=0;fpOledState.selected=0;fpOledState.view=0;fpOledState.waitMs=0;fpOledState.bt=connected;fpOledState.id[0]=0;fpOledState.part[0]=0;fpOledState.count=0;fpOledState.partial=false;
    fpOledState.phase=recovery?FPOledPhase::Recovery:pending?FPOledPhase::FinalAck:FPOledPhase::Idle;
    fpOledState.percent=pending?100:0;
    portEXIT_CRITICAL(&fpOledMux);
}
static void fpOledEcu(bool ok,const char* id,const char* part,bool pending,bool reconnected){
    portENTER_CRITICAL(&fpOledMux);
    if(!ok||strcmp(fpOledState.id,id?id:"")!=0){fpOledState.count=0;fpOledState.partial=false;}
    fpOledCopy(fpOledState.id,sizeof(fpOledState.id),ok?id:"");fpOledCopy(fpOledState.part,sizeof(fpOledState.part),ok?part:"");
    fpOledState.phase=pending?FPOledPhase::FinalAck:reconnected?FPOledPhase::Reconnected:ok?FPOledPhase::Idle:FPOledPhase::Failed;
    fpOledState.percent=pending||reconnected?100:0;
    portEXIT_CRITICAL(&fpOledMux);
}
static void fpOledFaults(const char codes[][22],unsigned count,bool valid,bool partial){
    if(count>36)count=36;
    portENTER_CRITICAL(&fpOledMux);
    // A failed/partial empty scan cannot prove a previous DTC has disappeared.
    if(valid&&(!partial||count)){fpOledState.count=uint8_t(count);for(unsigned i=0;i<count;++i)memcpy(fpOledState.dtc[i],codes[i],22);fpOledState.partial=partial;}
    else if(!valid||partial){fpOledState.partial=true;}
    fpOledState.phase=valid?FPOledPhase::Idle:FPOledPhase::DtcFailed;
    fpOledState.percent=0;
    portEXIT_CRITICAL(&fpOledMux);
}
static void fpOledClearFaults(){portENTER_CRITICAL(&fpOledMux);fpOledState.count=0;fpOledState.partial=false;portEXIT_CRITICAL(&fpOledMux);}
static const char* fpOledDtcName(uint8_t a,uint8_t b){
    if((a==1||a==7||a==8||a==9||a==54)&&(b==1||b==2)){
        switch(a){case 1:return "MAP";case 7:return "ECT/EOT";case 8:return "TPS";case 9:return "IAT";case 54:return "BANK ANGLE";}
    }
    if(b==1)switch(a){case 11:return "VSS";case 12:return "INJECTOR";case 21:return "O2";case 29:return "IACV";case 33:return "ECM EEPROM";case 52:return "CKP";}
    return ""; // unknown code: show raw DTC only, no invented sensor diagnosis
}
// 5x7 glyphs, uppercase A-Z, digits 0-9, and the symbols used by the UI.
static const uint8_t fpOledGlyphs[36][5]={
 {0x7e,0x11,0x11,0x11,0x7e},{0x7f,0x49,0x49,0x49,0x36},{0x3e,0x41,0x41,0x41,0x22},{0x7f,0x41,0x41,0x22,0x1c},{0x7f,0x49,0x49,0x49,0x41},{0x7f,0x09,0x09,0x09,0x01},{0x3e,0x41,0x49,0x49,0x7a},{0x7f,0x08,0x08,0x08,0x7f},{0x00,0x41,0x7f,0x41,0x00},{0x20,0x40,0x41,0x3f,0x01},{0x7f,0x08,0x14,0x22,0x41},{0x7f,0x40,0x40,0x40,0x40},{0x7f,0x02,0x0c,0x02,0x7f},{0x7f,0x04,0x08,0x10,0x7f},{0x3e,0x41,0x41,0x41,0x3e},{0x7f,0x09,0x09,0x09,0x06},{0x3e,0x41,0x51,0x21,0x5e},{0x7f,0x09,0x19,0x29,0x46},{0x46,0x49,0x49,0x49,0x31},{0x01,0x01,0x7f,0x01,0x01},{0x3f,0x40,0x40,0x40,0x3f},{0x1f,0x20,0x40,0x20,0x1f},{0x3f,0x40,0x38,0x40,0x3f},{0x63,0x14,0x08,0x14,0x63},{0x07,0x08,0x70,0x08,0x07},{0x61,0x51,0x49,0x45,0x43},
 {0x3e,0x51,0x49,0x45,0x3e},{0x00,0x42,0x7f,0x40,0x00},{0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4b,0x31},{0x18,0x14,0x12,0x7f,0x10},{0x27,0x45,0x45,0x45,0x39},{0x3c,0x4a,0x49,0x49,0x30},{0x01,0x71,0x09,0x05,0x03},{0x36,0x49,0x49,0x49,0x36},{0x06,0x49,0x49,0x29,0x1e}};
static uint8_t fpOledGlyph(char c,unsigned col){
    if(c>='a'&&c<='z')c-=32;
    if(c>='A'&&c<='Z')return fpOledGlyphs[c-'A'][col];
    if(c>='0'&&c<='9')return fpOledGlyphs[26+c-'0'][col];
    static const uint8_t slash[]={0x20,0x10,0x08,0x04,0x02},percent[]={0x63,0x13,0x08,0x64,0x63};
    if(c=='(') { return col==1?0x1c:col==2?0x22:col==3?0x41:0; }
    if(c==')') { return col==1?0x41:col==2?0x22:col==3?0x1c:0; }
    if(c=='/') { return slash[col]; }
    if(c=='%') { return percent[col]; }
    if(c=='-') { return 0x08; }
    if(c==':') { return col==2?0x24:0; }
    if(c=='.') { return col==2?0x60:0; }
    if(c=='>') { static const uint8_t g[]={0x00,0x41,0x22,0x14,0x08};return g[col]; }
    if(c=='#') { static const uint8_t g[]={0x14,0x7f,0x14,0x7f,0x14};return g[col]; }
    if(c=='*') { static const uint8_t g[]={0x14,0x08,0x3e,0x08,0x14};return g[col]; }
    return 0;
}
static void fpOledPixel(int x,int y){if(x>=0&&x<128&&y>=0&&y<64)fpOledPixels[x+(y/8)*128]|=uint8_t(1u<<(y%8));}
static void fpOledText(int x,int y,const char* s,int scale=1){for(;*s&&x+5*scale<=128;++s,x+=6*scale){for(unsigned c=0;c<5;++c){uint8_t v=fpOledGlyph(*s,c);for(int r=0;r<7;++r)if(v&(1<<r))for(int dy=0;dy<scale;++dy)for(int dx=0;dx<scale;++dx)fpOledPixel(x+c*scale+dx,y+r*scale+dy);}}}
static void fpOledBar(unsigned pct){if(pct>100)pct=100;for(int x=2;x<126;++x){fpOledPixel(x,54);fpOledPixel(x,63);}for(int y=54;y<64;++y){fpOledPixel(2,y);fpOledPixel(125,y);}for(unsigned x=0;x<120*pct/100;++x)for(int y=56;y<62;++y)fpOledPixel(4+x,y);}
// R59: preserve original OLED status/progress renderer; local menu is an overlay.
static void fpR60Center(int y,const char* t,int scale=1){int x=(128-int(strlen(t))*6*scale)/2;fpOledText(x<0?0:x,y,t,scale);}
static void fpR59RenderMenu(const FPOledState& s){
    static const char* const root[]={"HONDA","YAMAHA OBD1","YAMAHA OBD2","IMMO ID"};
    static const char* const honda[]={"CONNECT ECM","READ DTC","CLEAR DTC (HOLD)","RESET ECM (HOLD)"};
    static const char* const fi[]={"DIAGNOSTIC","SETTING CO"};
    static const char* const obd[]={"READ DTC","CLEAR DTC (HOLD)"};
    static const char* const immo[]={"HONDA","YAMAHA","SUZUKI"};
    const char* const* rows=nullptr;unsigned n=0;
    switch(s.menu){case 1:rows=root;n=4;break;case 2:rows=honda;n=4;break;
      case 3:rows=fi;n=2;break;case 4:rows=obd;n=2;break;case 5:rows=immo;n=3;break;default:break;}
    if(rows){for(unsigned i=0;i<n;++i){if(i==s.selected)fpOledText(0,20+11*i,">");fpOledText(9,20+11*i,rows[i]);}}
    else if(s.menu==6){fpR60Center(20,"IMMO HONDA");fpR60Center(32,"USE APK / LOCKED");fpR60Center(44,"NO VERIFIED BACKEND");fpR60Center(55,"* BACK");}
    else if(s.menu==7||s.menu==8){fpR60Center(20,immo[s.menu-6]);fpR60Center(32,"SCU VIA APK");fpR60Center(44,"SHARED I2C 21/22");fpR60Center(55,"* BACK");}
}
static void fpOledRender(const FPOledState& s,unsigned page){
    memset(fpOledPixels,0,sizeof(fpOledPixels));fpOledText(16,0,"FLASHPRO",2);for(int x=0;x<128;++x)fpOledPixel(x,16);
    if(s.menu&&!s.bt&&s.phase!=FPOledPhase::Recovery){fpR59RenderMenu(s);return;}
    if(s.view && s.phase==FPOledPhase::Idle){
      fpOledText(0,20,s.line1);fpOledText(0,32,s.line2);fpOledText(0,44,s.line3);
      if(s.waitMs){uint32_t elapsed=millis()-s.waitSince;unsigned left=elapsed>=s.waitMs?0:unsigned((s.waitMs-elapsed+999)/1000);char t[22];snprintf(t,sizeof(t),"WAIT %uS  * BACK",left);fpOledText(0,55,t);}
      else if(s.view==2){unsigned pages=(s.count+2)/3;if(!pages)pages=1;page%=pages;memset(fpOledPixels+128*4,0,128*4);for(unsigned i=0;i<3&&page*3+i<s.count;++i)fpOledText(0,31+11*i,s.dtc[page*3+i]);}
      else fpOledText(0,55,s.bt?"APK CONTROL":"* BACK");return;
    }
    if(s.phase==FPOledPhase::Idle&&!s.count&&!s.id[0]){fpR60Center(23,"SYSTEM READY");fpR60Center(35,s.bt?"BT: CONNECTED":"BT: STAND BY");fpR60Center(50,"MENU PRESS #");return;}
    const char* status="READY";const char* hint="";bool bar=false;
    switch(s.phase){
      case FPOledPhase::Idle:status=s.bt?"BT CONNECTED":s.id[0]?"ECU CONNECTED":"WAIT BLUETOOTH";break;
      case FPOledPhase::Detect:status="DETECT ECU";break;
      case FPOledPhase::Upload:status="UPLOAD BIN";bar=true;break;
      case FPOledPhase::Ota:status="OTA FIRMWARE";bar=true;break;
      case FPOledPhase::Ready:status="BIN READY";hint="WAIT WRITE";break;
      case FPOledPhase::Check:status="CHECK BIN";break;
      case FPOledPhase::Prepare:status="PREPARE / ERASE";hint="WAIT ECU ACK";break;
      case FPOledPhase::Write:status="WRITE ECU";bar=true;break;
      case FPOledPhase::Finalize:status="FINALIZE";bar=true;break;
      case FPOledPhase::FinalAck:status="FINAL ACK 100%";hint="POWER CYCLE ECU";break;
      case FPOledPhase::Reconnected:status="ECU RECONNECTED";hint="NO READBACK";break;
      case FPOledPhase::Failed:status="OPERATION FAILED";hint="CHECK SERIAL LOG";break;
      case FPOledPhase::Recovery:status="RECOVERY REQUIRED";hint="DO NOT RETRY";break;
      case FPOledPhase::DtcRead:status="READ DTC";break;
      case FPOledPhase::DtcFailed:status="DTC READ FAILED";break;
      case FPOledPhase::DtcClear:status="CLEAR DTC";hint="WAIT ECU ACK";break;
      case FPOledPhase::DtcClearOk:status="CLEAR DTC OK";hint="NO DTC FOUND";break;
      case FPOledPhase::DtcClearRemaining:status="CLEAR DTC ACK";hint="DTC STILL PRESENT";break;
      case FPOledPhase::DtcClearPartial:status="CLEAR DTC ACK";hint="READBACK INCOMPLETE";break;
      case FPOledPhase::DtcClearFailed:status="CLEAR DTC FAILED";hint="NO VALID ACK";break;
      case FPOledPhase::EcuReset:status="RESET ECU";hint="WAIT ECU ACK";break;
      case FPOledPhase::EcuResetAck:status="RESET ECU OK (ACK)";hint="ADAPT NOT VERIFIED";break;
      case FPOledPhase::EcuResetFailed:status="RESET ECU FAILED";hint="NO VALID ACK";break;
    }
    if(s.count&&(s.phase==FPOledPhase::Idle||s.phase==FPOledPhase::DtcFailed)){
        unsigned pages=(s.count+2)/3;page%=pages;char line[48];
        snprintf(line,sizeof(line),"DTC %u/%u%s",page+1,pages,s.partial?" LAST/PARTIAL":"");
        fpOledText(0,20,line);for(unsigned i=0;i<3&&page*3+i<s.count;++i)fpOledText(0,31+11*i,s.dtc[page*3+i]);return;
    }
    fpOledText(0,20,status);
    if(bar){char b[12];snprintf(b,sizeof(b),"%u%%",unsigned(s.percent));fpOledText(0,34,b,2);fpOledBar(s.percent);}
    else if(s.phase==FPOledPhase::FinalAck){fpOledText(0,32,"NO READBACK");fpOledText(0,43,"POWER CYCLE ECU");fpOledBar(100);}
    else{fpOledText(0,32,s.part[0]?s.part:s.id);fpOledText(0,44,hint);}
}
static bool fpOledSend(uint8_t control,const uint8_t* data,size_t len){
    Wire.beginTransmission(fpOledAddress);size_t a=Wire.write(control),b=Wire.write(data,len);uint8_t rc=Wire.endTransmission();return a==1&&b==len&&rc==0;
}
static bool fpOledInitPanel(){
    static const uint8_t init[]={0xae,0xd5,0x80,0xa8,0x3f,0xd3,0x00,0x40,0x8d,0x14,0x20,0x00,0xa1,0xc8,0xda,0x12,0x81,0x7f,0xd9,0xf1,0xdb,0x40,0xa4,0xa6,0x2e,0xaf};
    return fpOledSend(0x00,init,sizeof(init));
}
static bool fpOledFlush(){
    const uint8_t range[]={0x21,0,127,0x22,0,7};if(!fpOledSend(0,range,sizeof(range)))return false;
    for(unsigned i=0;i<sizeof(fpOledPixels);i+=24){unsigned n=sizeof(fpOledPixels)-i;if(n>24)n=24;if(!fpOledSend(0x40,fpOledPixels+i,n))return false;}return true;
}
static void fpOledTask(void*){
    FPOledState last{};bool first=true;unsigned lastPage=0, drawnPage=0;uint32_t pageSince=millis();
    for(;;){FPOledState now;const uint32_t tick=millis();portENTER_CRITICAL(&fpOledMux);
        if(fpOledResultPhase(fpOledState.phase)&&int32_t(tick-fpOledState.resultSince)>=4000){fpOledState.phase=FPOledPhase::Idle;fpOledState.resultSince=0;}
        now=fpOledState;portEXIT_CRITICAL(&fpOledMux);
        bool changed=first||last.menu!=now.menu||last.selected!=now.selected||last.resultSince!=now.resultSince||last.phase!=now.phase||last.bt!=now.bt||last.partial!=now.partial||last.percent!=now.percent||last.count!=now.count||strcmp(last.id,now.id)||strcmp(last.part,now.part)||memcmp(last.dtc,now.dtc,sizeof(now.dtc))!=0;
        changed=changed||last.view!=now.view||last.waitSince!=now.waitSince||last.waitMs!=now.waitMs||strcmp(last.line1,now.line1)||strcmp(last.line2,now.line2)||strcmp(last.line3,now.line3);
        static uint32_t lastSecond=UINT32_MAX;uint32_t second=now.waitMs?((tick-now.waitSince>=now.waitMs?now.waitMs:tick-now.waitSince)/1000):UINT32_MAX;
        if(changed){lastPage=0;pageSince=millis();}
        if(second!=lastSecond){changed=true;lastSecond=second;}
        bool paginate=now.count>3&&(now.phase==FPOledPhase::Idle||now.phase==FPOledPhase::DtcFailed);
        if(paginate&&uint32_t(millis()-pageSince)>=2500){lastPage=(lastPage+1)%((now.count+2)/3);pageSince=millis();changed=true;}
        if((changed||drawnPage!=lastPage)&&xSemaphoreTake(fpI2cMutex,0)==pdTRUE){fpOledRender(now,lastPage);bool ok=fpOledFlush();xSemaphoreGive(fpI2cMutex);if(!ok){fpR59PanelReady.store(false);Serial.println("[OLED] I2C failed; display task stopped, ECU unchanged");vTaskDelete(nullptr);return;}last=now;drawnPage=lastPage;first=false;}
        vTaskDelay(pdMS_TO_TICKS(200));
    }
}
static void fpOledBegin(){
    for(uint8_t addr=0x3c;addr<=0x3d;++addr){Wire.beginTransmission(addr);if(Wire.endTransmission()==0){fpOledAddress=addr;break;}}
    if(!fpOledAddress){Serial.println("[OLED] SSD1306 not found; continue without display");return;}
    if(!fpOledInitPanel()){Serial.println("[OLED] initialization failed; continue without display");fpOledAddress=0;return;}
    fpI2cMutex=xSemaphoreCreateMutex();if(!fpI2cMutex){Serial.println("[OLED] no mutex; display disabled");fpOledAddress=0;return;}
    fpR59PanelReady.store(true);
    if(xTaskCreate(fpOledTask,"fp_oled",6144,nullptr,1,nullptr)!=pdPASS){fpR59PanelReady.store(false);vSemaphoreDelete(fpI2cMutex);fpI2cMutex=nullptr;Serial.println("[OLED] no task; display disabled");fpOledAddress=0;return;}
    Serial.printf("[OLED] SSD1306 128x64 address=0x%02X SDA=21 SCL=22\n",fpOledAddress);
}

// Only observe existing events; never send extra ECU/BT requests for OLED.
static void fpOledObserve(JsonDocument& d){
    if(!fpOledAddress)return;
    // A programming failure after possible erase has priority over all UI events.
    if(fpOledState.phase==FPOledPhase::Recovery)return;
    const char* type=d["type"] | "";
    if(!strcmp(type,"status")){
        const char* st=d["status"]|"";
        if(!strcmp(st,"ymh_key_off"))fpR60View(fpR60FiLabel,"NYALAKAN KONTAK","WAIT ECU",30000);
        else if(!strcmp(st,"ymh_key_on"))fpR60View(fpR60FiLabel,"MATIKAN KONTAK","POWER CYCLE",5000);
        else if(!strcmp(st,"ymh_connected"))fpR60View("YAMAHA OBD1","ECU ACK VALID","WAIT FEATURE");
        else if(!strcmp(st,"ymh_diag_entered"))fpR60View("YAMAHA OBD1","DIAG ACTIVE","WAIT DATA");
        else if(!strcmp(st,"ymh_diag_failed"))fpR60View("DIAGNOSTIC","CONNECT FAILED","CHECK ECU");
        else if(!strcmp(st,"ymh_connect_failed"))fpR60View("YAMAHA OBD1","CONNECT FAILED","NO VALID ACK");
        else if(!strcmp(st,"ymh_co_failed"))fpR60View("SETTING CO","NOT VERIFIED","NO CO WRITE");
        else if(!strcmp(st,"ymh_diag_stopped"))fpR60ViewClear();
        else if(!strcmp(st,"ymh_disconnected")){/* retain the preceding reason */}
    }else if(!strcmp(type,"ymh_diag_data")&&(d["ok"]|false)){
        char a[22],b[22],c[22];snprintf(a,sizeof(a),"DIAG D%02u",d["dcode"]|0u);snprintf(b,sizeof(b),"RAW: %u",d["rawValue"]|0u);
        const char* unit=d["unit"]|"raw";snprintf(c,sizeof(c),"REF %.1f %s",double(d["value"]|0.0f),unit);fpR60View(a,b,c);
    }else if(!strcmp(type,"obd2_connect_result")){
        fpR60View("YAMAHA OBD2",(d["ok"]|false)?"ECU CONNECTED":"CONNECT FAILED",(d["ok"]|false)?(String(d["transport"]|"")=="KLINE"?"K-LINE PID ACK":"CAN PID ACK"):"NO VALID RESPONSE");
    }else if(!strcmp(type,"obd2_dtc_result")&&(d["ok"]|false)){
        char codes[36][22]={};unsigned n=0;for(JsonVariantConst v:d["dtcs"].as<JsonArrayConst>()){if(n>=36)break;fpOledCopy(codes[n++],22,v.as<const char*>());}
        fpOledFaults(codes,n,true,false);fpR60View("OBD2 DTC",n?"CONFIRMED CODES":"NO DTC FOUND",n?"":"SELECTED ECU",0,n?2:1);
    }else if(!strcmp(type,"obd2_clear_result")){
        char detail[22];if((d["readbackVerified"]|false)&&!(d["ok"]|false))snprintf(detail,sizeof(detail),"DTC REMAIN: %u",d["remaining"]|0u);else fpOledCopy(detail,sizeof(detail),(d["ok"]|false)?"NO DTC FOUND":"CHECK CONDITIONS");
        fpR60View("OBD2 CLEAR DTC",(d["ok"]|false)?((d["attempted"]|false)?"CLEAR VERIFIED":"NO CLEAR NEEDED"):(d["ack"]|false)?"ACK / CHECK DTC":"CLEAR NOT VERIFIED",detail);
    }else if(!strcmp(type,"Immo_read_result")||!strcmp(type,"Immo_reset_result")){
        fpR60View("IMMO HONDA","NOT SUPPORTED","USE SERVICE TOOL");
    }else if(!strcmp(type,"ymsz_connect_result")){
        fpR60View("IMMO YAMAHA/SUZUKI",(d["ok"]|false)?"I2C DEVICE FOUND":"I2C NOT FOUND","ID NOT VERIFIED");
    }else if(!strcmp(type,"ymsz_yamaha_result")||!strcmp(type,"ymsz_suzuki_result")||!strcmp(type,"ymsz_copy_read_result")){
        fpR60View("IMMO SCU",(d["ok"]|false)?"EEPROM READ ACK":"READ FAILED","KEY ID NOT VERIFIED");
    }else if(!strcmp(type,"detect_result")){
        bool sim=isSimulationMode;
        fpOledEcu(!sim&&(d["success"] | false),d["rawId"] | "",d["part"] | "",d["postFlashPending"] | false,d["postFlashReconnected"] | false);
    }else if(!strcmp(type,"upload_ready")||!strcmp(type,"ota_ready")){
        if(d["powerCycleRequired"] | false)return;
        fpOledPhase((d["ok"] | false)?(!strcmp(type,"ota_ready")?FPOledPhase::Ota:FPOledPhase::Upload):FPOledPhase::Failed);
    }else if(!strcmp(type,"upload_ack")){
        if(uploadTotalSize)fpOledPhase(isOtaUpload?FPOledPhase::Ota:FPOledPhase::Upload,unsigned(uint64_t(uploadReceivedBytes)*100/uploadTotalSize));
    }else if(!strcmp(type,"upload_result")){
        fpOledPhase((d["ok"] | false)?(isOtaUpload?FPOledPhase::Ota:FPOledPhase::Check):FPOledPhase::Failed,100);
    }else if(!strcmp(type,"open_bin_result")){
        fpOledPhase((d["ok"] | false)?FPOledPhase::Ready:FPOledPhase::Failed);
    }else if(!strcmp(type,"progress")){
        const char* title=d["title"] | "";unsigned pct=d["percent"] | 0u;
        if(!strcmp(title,"Prepare")){fpOledClearFaults();fpOledPhase(FPOledPhase::Prepare);}
        else if(!strcmp(title,"Write"))fpOledPhase(FPOledPhase::Write,pct);
        else if(!strcmp(title,"Finalize"))fpOledPhase(pct==100?FPOledPhase::FinalAck:FPOledPhase::Finalize,pct);
    }else if(!strcmp(type,"write_result")){
        if(d["powerCycleRequired"] | false)fpOledPhase(FPOledPhase::FinalAck,100);
        else if(d["erasePossible"] | false)fpOledPhase(FPOledPhase::Recovery);
        else fpOledPhase(FPOledPhase::Failed);
    }else if(!strcmp(type,"flash_check_result")){
        fpOledPhase((d["ok"] | false)?FPOledPhase::Ready:FPOledPhase::Failed);
    }
}

// ==========================================
// FUNGSI UTILITAS JSON, HEX & BASE64
// ==========================================
void sendJson(JsonDocument& doc) {
    fpOledObserve(doc);
    String out;
    serializeJson(doc, out);
    if (fpR60Owner || !SerialBT.hasClient()) { Serial.println("[LOCAL/NO CLIENT] " + out); return; }
    const char* type = doc["type"] | "";
    if (strcmp(type, "upload_result") == 0 || strcmp(type, "open_bin_result") == 0) {
        String packet = out + "\r\n";
        size_t queued = SerialBT.write(reinterpret_cast<const uint8_t*>(packet.c_str()), packet.length());
        Serial.printf("[BT %s] queued=%u/%u client=%d\n",
                      strcmp(type, "upload_result") == 0 ? "UPLOAD_RESULT" : "OPEN_BIN_RESULT",
                      (unsigned)queued, (unsigned)packet.length(), (int)SerialBT.hasClient());
        if (queued) fpLedActivity();
        if (queued != packet.length()) Serial.println("[BT TX FAIL] BIN event not fully queued; reconnect and repeat upload");
    } else {
        if (SerialBT.println(out)) fpLedActivity();
    }
    Serial.println("[TX] " + out);
}

void sendLog(const String& msg, const String& level = "info") {
    JsonDocument doc;
    doc["type"] = "log";
    doc["level"] = level;
    doc["message"] = msg;
    sendJson(doc);
}

String getChipIdHex() {
    return deviceUniqueId;
}

size_t decodeBase64(const String& input, uint8_t* output, size_t maxOutLen) {
    size_t outLen = 0;
    int ret = mbedtls_base64_decode(
        output, maxOutLen, &outLen,
        (const unsigned char*)input.c_str(), input.length()
    );
    return (ret == 0) ? outLen : 0;
}

String encodeHex(const uint8_t* data, size_t len) {
    String hex = "";
    hex.reserve(len * 2);
    char buf[3];
    for (size_t i = 0; i < len; i++) {
        snprintf(buf, sizeof(buf), "%02X", data[i]);
        hex += buf;
    }
    return hex;
}

uint8_t calcHondaChecksum(const uint8_t* data, size_t len) {
    uint8_t sum = 0;
    for (size_t i = 0; i < len; i++) {
        sum += data[i];
    }
    return (uint8_t)(0x100 - sum);
}

// ==========================================
// FUNGSI KOMUNIKASI FISIK K-LINE HONDA
// ==========================================
size_t klineExchange(const uint8_t* txData, size_t txLen, uint8_t* rxOut, size_t maxRxLen, unsigned long timeoutMs) {
    while (KLineSerial.available()) {
        KLineSerial.read();
    }

    if (!txData || !txLen || !rxOut || !maxRxLen || !timeoutMs) return 0;
    if (fpLedKlineWrite(txData, txLen) != txLen) {
        Serial.println("[KLINE ERR] TX_SHORT");
        return 0;
    }
    KLineSerial.flush();

    size_t totalRead = 0;
    const unsigned long startMs = millis();
    unsigned long lastByteMs = startMs;
    // Preserve the original inter-byte timeout, but bound continuous noise.
    while (millis() - lastByteMs < timeoutMs &&
           millis() - startMs < 2UL * timeoutMs && totalRead < maxRxLen) {
        if (KLineSerial.available()) {
            int value = fpLedKlineRead();
            if (value >= 0) {
                rxOut[totalRead++] = static_cast<uint8_t>(value);
                lastByteMs = millis();
            }
        } else delay(1);
    }

    Serial.println("[KLINE RAW] Total=" + String(totalRead) + " Hex=" + encodeHex(rxOut, totalRead));

    // Strip only an exact TX echo. Existing response validators remain responsible for checksum.
    if (totalRead >= txLen && memcmp(rxOut, txData, txLen) == 0) {
        size_t payloadLen = totalRead - txLen;
        memmove(rxOut, rxOut + txLen, payloadLen);
        return payloadLen;
    } else if (totalRead == 0) {
        Serial.println("[KLINE ERR] Tidak ada data RX. Cek SS34, LV pull-up, interface K-Line dan common GND.");
    }
    return totalRead;
}

// Read-only Honda connection path. Ignore malformed echo and incomplete frames.
static bool findHondaConnectFrame(const uint8_t* buf, size_t n, bool ack,
                                  size_t& offset, size_t& length) {
    for (size_t i = 0; i + 4 <= n; ++i) {
        const uint8_t* f = buf + i;
        const size_t len = f[1];
        if (len < (ack ? 4u : 10u) || len > n - i) continue;
        if (ack) {
            if (f[0] != 0x0E || len != 4 || f[2] != 0x72) continue;
        } else {
            if (f[0] != 0x02 || f[2] != 0x71 || f[3] != 0x00) continue;
        }
        if (calcHondaChecksum(f, len - 1) != f[len - 1]) continue;
        offset = i;
        length = len;
        return true;
    }
    return false;
}

static bool hondaConnectExchange(const uint8_t* tx, size_t txLen, bool ack,
                                 String& id) {
    uint8_t raw[128];
    size_t n = 0, offset = 0, length = 0;
    // Drain stale bytes only before TX. Never purge immediately after TX.
    while (KLineSerial.available()) KLineSerial.read();
    Serial.println("[KLINE TX] " + encodeHex(tx, txLen));
    if (fpLedKlineWrite(tx, txLen) != txLen) {
        Serial.println("[KLINE CONNECT] TX_SHORT");
        return false;
    }
    KLineSerial.flush();
    const unsigned long start = millis();
    bool valid = false;
    while (millis() - start < 1000 && n < sizeof(raw)) {
        while (KLineSerial.available() && n < sizeof(raw)) {
            int v = fpLedKlineRead();
            if (v >= 0) raw[n++] = static_cast<uint8_t>(v);
        }
        if (findHondaConnectFrame(raw, n, ack, offset, length)) {
            valid = true;
            break; // Send next command promptly, not after a full RX timeout.
        }
        delay(1);
    }
    if (!ack && valid) id = encodeHex(raw + offset + 4, 5);
    Serial.println(String(ack ? "[KLINE WAKEUP]" : "[KLINE ECM_ID]") +
                   " Total=" + String(n) + " Hex=" + encodeHex(raw, n));
    if (valid) {
        Serial.println(String(ack ? "[KLINE WAKEUP OK]" : "[KLINE ECM_ID OK]") +
                       " Offset=" + String(offset) + " Frame=" + encodeHex(raw + offset, length));
    } else {
        Serial.println(ack ? "[KLINE WAKEUP FAIL] No valid ACK" :
                             "[KLINE ECM_ID FAIL] No valid ID frame");
    }
    return valid;
}

bool hondaKlineWakeup() {
    KLineSerial.end();
    fpKlineIdlePins(KLINE_TX_PIN, KLINE_RX_PIN);
    delay(300); // retain original Honda timing
    if (!fpKlineIdleOk(KLINE_RX_PIN, "HONDA WAKE")) return false;
    digitalWrite(KLINE_TX_PIN, LOW);
    delay(70);
    digitalWrite(KLINE_TX_PIN, HIGH);
    delay(120);
    fpKlineBegin(KLineSerial, KLINE_RX_PIN, KLINE_TX_PIN);
    delay(20);
    const uint8_t wakeupCmd[] = {0xFE, 0x04, 0x72, 0x8C};
    String unused;
    if (!hondaConnectExchange(wakeupCmd, sizeof(wakeupCmd), true, unused)) return false;
#if FP_SS34_HONDA_EXPLICIT_SESSION
    // Reference main.cpp: SESSION 72 05 00 F0 99; reply 02 04 00 FA.
    const uint8_t session[] = {0x72,0x05,0x00,0xF0,0x99};
    uint8_t raw[64];
    const size_t n = klineExchange(session, sizeof(session), raw, sizeof(raw), 500);
    for (size_t i = 0; i + 4 <= n; ++i) {
        const uint8_t* f = raw + i;
        if (f[0] == 0x02 && f[1] == 4 && f[2] == 0x00 &&
            calcHondaChecksum(f, 3) == f[3]) return true;
    }
    Serial.println("[HONDA SESSION] No valid response");
    return false;
#else
    return true;
#endif
}

bool hondaReadEcmId(String& outRawHexId) {
    const uint8_t req[] = {0x72, 0x05, 0x71, 0x00, 0x18};
    outRawHexId = "";
    return hondaConnectExchange(req, sizeof(req), false, outRawHexId);
}

// Locate a complete, checksum-valid response after distorted UART echo.
static bool findHondaDiagFrame(const uint8_t* raw, size_t n, uint8_t header,
                               uint8_t service, uint8_t page, size_t minLen,
                               size_t& offset, size_t& length) {
    for (size_t i = 0; i + 5 <= n; ++i) {
        const uint8_t* f = raw + i;
        size_t len = f[1];
        if (f[0] != header || len < minLen || len > n - i ||
            f[2] != service || f[3] != page) continue;
        if (calcHondaChecksum(f, len - 1) != f[len - 1]) continue;
        offset = i; length = len; return true;
    }
    return false;
}

// Counter envelopes differ by ECU family. Shindengen semantics are only
// corroborated for the captured BeAT V850 profile; require two matching reads.
static bool parseHondaFlashCount(const uint8_t* raw, size_t n, bool shindengen,
                                 int& count) {
    count = -1;
    size_t off = 0, len = 0;
    if (!findHondaDiagFrame(raw, n, shindengen ? 0x0B : 0x0D,
                            0x01, 0x01, 9, off, len) || len != 9) return false;
    const uint8_t* f = raw + off;
    if (shindengen && (f[4] != 0 || f[5] != 0 || f[6] != f[7])) return false;
    count = f[6];
    return true;
}

static bool hondaReadFlashCount(int vendor, int& count) {
    const uint8_t keihin[] = {0x7D, 0x06, 0x01, 0x01, 0x03, 0x78};
    const uint8_t shindengen[] = {0x7B, 0x06, 0x02, 0x01, 0x03, 0x79};
    bool sh = vendor == 2;
    const uint8_t* req = sh ? shindengen : keihin;
    count = -1;
    if (sh && !detectedEcuId.equalsIgnoreCase("0102E30F01")) {
        Serial.println("[KLINE FLASH_COUNT] Shindengen layout not confirmed for this ECM ID");
        return false;
    }
    int first = -1;
    for (unsigned attempt = 1; attempt <= 2; ++attempt) {
        uint8_t raw[96];
        Serial.println("[KLINE FLASH_COUNT TX] " + encodeHex(req, 6));
        size_t n = klineExchange(req, 6, raw, sizeof(raw), 200);
        Serial.println("[KLINE FLASH_COUNT RX] " + encodeHex(raw, n));
        int value = -1;
        if (parseHondaFlashCount(raw, n, sh, value)) {
            if (!sh || (attempt == 2 && value == first)) {
                count = value;
                Serial.println("[KLINE FLASH_COUNT OK] Value=" + String(count));
                return true;
            }
            first = value;
        }
        if (sh) { if (attempt == 1) delay(40); } // reuse active V850 session
        else if (attempt == 1 && !hondaKlineWakeup()) break;
    }
    Serial.println("[KLINE FLASH_COUNT FAIL] No matching validated response");
    return false;
}

bool hondaReadSensorTable11(uint8_t* tableOut, size_t& tableLen) {
    uint8_t req[] = {0x72, 0x05, 0x71, 0x11, 0x07};
    uint8_t rxBuf[64];
    size_t rxLen = klineExchange(req, sizeof(req), rxBuf, sizeof(rxBuf), 120);

    size_t offset = 0, length = 0;
    if (findHondaDiagFrame(rxBuf, rxLen, 0x02, 0x71, 0x11, 20, offset, length)) {
        memcpy(tableOut, rxBuf + offset, length);
        tableLen = length;
        return true;
    }
    return false;
}

// V16: Shindengen main table 17. Captured BeAT ID 0102E30F01:
// 02 18 71 17 00 00 16 00 95 43 FF FF FF FF 7D 00 00 58 84 00 00 00 00 1B.
// All indexes are full-frame offsets, NOT offsets into the stripped payload.
struct FPShLive {
    uint16_t rpm;
    uint8_t tpsRaw, tpsVoltRaw, tempRaw, battRaw, ignRaw;
    uint16_t injRaw;
};
static bool fpDecodeTable17(const uint8_t* f, size_t n, FPShLive& v) {
    if (n != 24 || f[0] != 0x02 || f[1] != n || f[2] != 0x71 ||
        f[3] != 0x17 || calcHondaChecksum(f, n-1) != f[n-1]) return false;
    v.rpm = (uint16_t(f[4]) << 8) | f[5];
    v.tpsVoltRaw = f[6]; v.tpsRaw = f[7]; v.tempRaw = f[9];
    v.battRaw = f[14]; v.injRaw = (uint16_t(f[15]) << 8) | f[16];
    v.ignRaw = f[17];
    return true;
}
static float fpTable17Tps(uint8_t raw) { return raw * 0.5f; }
static uint8_t fpShLiveTable = 0x17;
static unsigned fpShLiveFailures = 0;
static String fpShLiveId;
static bool fpReadMainTable(uint8_t table, uint8_t* out, size_t& length) {
    length = 0;
    if (table != 0x11 && table != 0x17) return false;
    uint8_t req[] = {0x72,0x05,0x71,table,0};
    req[4] = calcHondaChecksum(req,4);
    uint8_t raw[64]; size_t n=0,off=0,len=0;
    while (KLineSerial.available()) KLineSerial.read();
    fpLedKlineWrite(req,sizeof(req)); KLineSerial.flush();
    const unsigned long start=millis();
    while (millis()-start<120 && n<sizeof(raw)) {
        while (KLineSerial.available() && n<sizeof(raw)) {
            int v=fpLedKlineRead(); if(v>=0) raw[n++]=uint8_t(v);
        }
        if(findHondaDiagFrame(raw,n,0x02,0x71,table,5,off,len)) {
            const size_t expected=table==0x17?24:25;
            if(len==expected) { memcpy(out,raw+off,len); length=len; return true; }
            if(len==5) { Serial.printf("[LIVE EMPTY] TABLE=%02X\n",table); return false; }
        }
        delay(1);
    }
    Serial.println("[LIVE INVALID] TABLE="+String(table,HEX)+" RX="+encodeHex(raw,n));
    return false;
}
static bool fpIsShindengenLive() {
    HondaEcuInfo info;
    return lookupHondaEcu(detectedEcuId,info) && info.vendor==2;
}
static void fpResetShLive() {
    fpShLiveId=detectedEcuId; fpShLiveTable=0x17; fpShLiveFailures=0;
}
// Select a table once per session; do not repeatedly hammer an empty table.
static bool fpReadShLive(uint8_t* out,size_t& len) {
    if(!fpShLiveId.equalsIgnoreCase(detectedEcuId)) fpResetShLive();
    if(fpReadMainTable(fpShLiveTable,out,len)) {fpShLiveFailures=0;return true;}
    if(++fpShLiveFailures==1) {
        delay(20);
        uint8_t alternative=fpShLiveTable==0x17?0x11:0x17;
        if(fpReadMainTable(alternative,out,len)) {
            fpShLiveTable=alternative; fpShLiveFailures=0;
            Serial.printf("[LIVE TABLE SELECT] %02X\n",fpShLiveTable);return true;
        }
    }
    if(fpShLiveFailures>=3) {
        fpShLiveFailures=0;
        // Re-identify before resuming after loss of session; do not reuse old ECU data.
        String actual;
        if(!hondaReadEcmId(actual)) {if(!hondaKlineWakeup() || !hondaReadEcmId(actual)) return false;}
        if(!actual.equalsIgnoreCase(detectedEcuId)) {
            Serial.println("[LIVE STOP] ECM ID changed; run INFO again");
            hondaLiveActive=false; hondaDiagSensorActive=false; detectedEcuId="";
            return false;
        }
        fpResetShLive();
    }
    return false;
}

// ANALIST PRO capture: table 20 (8 bytes), D1 (11 bytes).
// Requests inferred from the existing read-only 71/table request pattern.
static bool hondaReadAuxTable(uint8_t table, uint8_t* out, size_t& length) {
    length = 0;
    if (table != 0x20 && table != 0xD1) return false;
    uint8_t req[] = {0x72, 0x05, 0x71, table, 0};
    req[4] = calcHondaChecksum(req, 4);
    uint8_t raw[64];
    size_t n = 0, off = 0, len = 0;
    const size_t expected = table == 0x20 ? 8 : 11;
    while (KLineSerial.available()) KLineSerial.read();
    fpLedKlineWrite(req, sizeof(req));
    KLineSerial.flush();
    const unsigned long start = millis();
    while (millis() - start < 100 && n < sizeof(raw)) {
        while (KLineSerial.available() && n < sizeof(raw)) {
            int v = fpLedKlineRead();
            if (v >= 0) raw[n++] = static_cast<uint8_t>(v);
        }
        if (findHondaDiagFrame(raw, n, 0x02, 0x71, table, expected, off, len)
            && len == expected) {
            memcpy(out, raw + off, len);
            length = len;
            Serial.println("[KLINE AUX OK] " + encodeHex(out, length));
            return true;
        }
        delay(1);
    }
    Serial.println("[KLINE AUX FAIL] Table=" + String(table, HEX) + " RX=" + encodeHex(raw, n));
    return false;
}

// ==========================================
// HANDLER UPLOAD BIN & OTA FIRMWARE
// ==========================================
// IEEE CRC-32 (same polynomial as java.util.zip.CRC32).
static uint32_t binCrc32Update(uint32_t state, const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        state ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            state = (state >> 1) ^ ((state & 1U) ? 0xEDB88320UL : 0U);
    }
    return state;
}

void abortUpload(const String& errMsg) {
    fpWaitWrite = false;
    if (isOtaUpload) Update.abort();
    if (uploadFile) uploadFile.close();
    if (isUploading && !isOtaUpload) {
        binUploadVerified = false;
        SPIFFS.remove("/ecu_map.bin");
    }
    isUploading = false;

    JsonDocument res;
    res["type"] = "upload_result";
    res["ok"] = false;
    res["path"] = "";
    res["error"] = errMsg;
    sendJson(res);
}

// FLASHPRO APK handles UploadResult in its transfer coroutine, but only
// OpenBinResult(ok=true) transitions RemapViewModel to BIN_READY.
// This reports file readiness only: no K-Line command or erase is sent here.
static bool fpBinReadyMetadata() {
    JsonDocument event;
    event["type"] = "open_bin_result";
    const FPProfile* recovery = fpR39RecoveryProfile(verifiedBinEcuId);
    const FPProfile* p = recovery ? recovery : fpProfile(verifiedBinEcuId);
    bool ready = (!fpR39Armed || (recovery && fpR39ConfirmedInfo)) && binUploadVerified && !isUploading && binHasExpectedCrc &&
        verifiedBinSize > 0 && verifiedBinEcuId.length() > 0 &&
        verifiedBinEcuId.equalsIgnoreCase(detectedEcuId) &&
        p && fpLayout(*p) && p->size == verifiedBinSize;
    String recoveryError;
    uint32_t expected=0,knownRawSize=0;
    if(!fpR41Capacity(verifiedBinEcuId,verifiedBinSize,expected,knownRawSize)){
        ready=false;recoveryError=fpR41CapacityError(verifiedBinSize,expected,knownRawSize);
        event["expectedBytes"]=expected;event["actualBytes"]=verifiedBinSize;
        event["knownRawBytes"]=knownRawSize;
    }
    if(ready)ready=fpR42BinReady(recoveryError);
    if(ready && recovery){event["recoveryMode"]=true;event["recoveryProfileId"]=recovery->id;event["rawId"]=verifiedBinEcuId;}
    event["ok"] = ready;
    event["path"] = ready ? "/ecu_map.bin" : "";
    event["size"] = ready ? verifiedBinSize : 0;
    event["vendor"] = p ? (strcmp(p->vendor, "Shindengen") == 0 ? 2 : 1) : 0;
    if (!ready) event["error"] = recoveryError.length()?recoveryError:String("BIN/ECU profile not ready for WRITE");
    if(!ready && binUploadVerified && !isUploading){
        fpFinishWriteStorage(event,false,false); // preflight only; retain separate recovery file
        Serial.println("[R39 BIN READY] rejected staging cleaned; no ECU write");
    }
    sendJson(event);
    Serial.println(ready ? "[APK BIN_READY] open_bin_result sent; tap WRITE" :
                           "[APK BIN_READY BLOCKED] BIN/ECU profile mismatch");
    return ready;
}

void finalizeUpload() {
    if (!isUploading) return;
    isUploading = false;

    JsonDocument res;
    res["type"] = "upload_result";

    if (isOtaUpload) {
        bool ok = (uploadReceivedBytes == uploadTotalSize) && Update.end(true);
        res["ok"] = ok;
        res["path"] = "/ota_update.bin";
        res["error"] = ok ? "" : ("Verifikasi OTA gagal: " + String(Update.errorString()));
        sendJson(res);
        if (ok) {
            delay(1000);
            ESP.restart();
        }
        return;
    }

    if (uploadFile) uploadFile.close();
    String error = "";
    uint32_t crc = 0;
    if (uploadReceivedBytes != uploadTotalSize || lastChunkSeq + 1 != uploadTotalChunks) {
        error = "Transfer BIN belum lengkap";
    } else {
        File check = SPIFFS.open("/ecu_map.bin", FILE_READ);
        if (!check || check.size() != uploadTotalSize) {
            error = "Ukuran BIN di SPIFFS tidak cocok";
        } else {
            uint8_t buf[512];
            uint32_t state = 0xFFFFFFFFUL;
            size_t total = 0;
            while (total < uploadTotalSize) {
                size_t remaining = uploadTotalSize - total;
                size_t want = remaining < sizeof(buf) ? remaining : sizeof(buf);
                size_t n = check.read(buf, want);
                if (n != want) { error = "Gagal membaca ulang BIN"; break; }
                state = binCrc32Update(state, buf, n);
                total += n;
                fpBackgroundCooperate();
            }
            crc = state ^ 0xFFFFFFFFUL;
            if (error.length() == 0 && binHasExpectedCrc && crc != binExpectedCrc)
                error = "CRC32 BIN tidak cocok";
            if (error.length() == 0 && !binHasExpectedCrc)
                error = "CRC32 BIN tidak dikirim aplikasi";
        }
        if (check) check.close();
    }
    if(!error.length()){
        uint32_t expected=0,knownRawSize=0;
        if(!fpR41Capacity(uploadBoundEcuId,uploadReceivedBytes,expected,knownRawSize))
            error=fpR41CapacityError(uploadReceivedBytes,expected,knownRawSize);
    }
    binUploadVerified = (error.length() == 0);
    verifiedBinEcuId = binUploadVerified ? uploadBoundEcuId : String("");
    verifiedBinSize = binUploadVerified ? uploadTotalSize : 0;
    if (!binUploadVerified) SPIFFS.remove("/ecu_map.bin");
    Serial.printf("[BIN VERIFY] bytes=%u crc32=%08lX expected=%08lX ok=%d\n",
                  (unsigned)uploadReceivedBytes, (unsigned long)crc,
                  (unsigned long)binExpectedCrc, (int)binUploadVerified);
    res["ok"] = binUploadVerified;
    res["path"] = binUploadVerified ? "/ecu_map.bin" : "";
    res["error"] = error;
    // Allow APK to finish its upload_end send and register its result listener.
    // This is a timing mitigation, not proof of delivery to Android.
    delay(250);
    sendJson(res);
    if (binUploadVerified) {
        // Two distinct events are required by the installed APK. Preserve the
        // upload_result ordering and advertise the validated BIN separately.
        fpWaitWrite = fpBinReadyMetadata();
        fpWaitWriteSince = millis();
        if (fpWaitWrite) Serial.println("[BIN READY] Waiting for explicit APK WRITE or serial WRITE BENCH");
    }
}

// V20: SPIFFS allocation is not equivalent to usable file payload.
// Leave approximately 25% of reported capacity free for filesystem overhead/GC.
static bool fpBinStorageFits(size_t requested, size_t total, size_t used) {
    if (!requested || requested > 1048576u || !total || used > total) return false;
    const size_t budget = total - (total / 4u + (total % 4u != 0));
    return used <= budget && requested <= budget - used;
}
static bool fpSpiffsMounted = false;
static void fpStorageLog(const char* phase) {
    const esp_partition_t* p = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, nullptr);
    const size_t total = fpSpiffsMounted ? SPIFFS.totalBytes() : 0;
    const size_t used = fpSpiffsMounted ? SPIFFS.usedBytes() : 0;
    Serial.printf("[SPIFFS %s] mounted=%d partition=%lu total=%lu used=%lu free=%lu\n",
        phase, (int)fpSpiffsMounted, (unsigned long)(p ? p->size : 0),
        (unsigned long)total, (unsigned long)used,
        (unsigned long)(used <= total ? total - used : 0));
}

// R35: clean staging after WRITE. On possible erase failure, preserve a separate recovery copy.
// Never format SPIFFS, remove references or overwrite an existing recovery image.
static void fpFinishWriteStorage(JsonDocument& res, bool activeTransfer, bool recovery) {
    if (activeTransfer) {
        res["stagingCleanup"] = "deferred_active_transfer";
        return;
    }
    if (uploadFile) uploadFile.close();
    fpWaitWrite = false; fpWaitWriteSince = 0;
    binUploadVerified = false; verifiedBinEcuId = ""; uploadBoundEcuId = "";
    verifiedBinSize = 0; binHasExpectedCrc = false; binExpectedCrc = 0;
    uploadFilename = ""; uploadTotalSize = 0; uploadReceivedBytes = 0;
    uploadTotalChunks = 0; lastChunkSeq = -1; lastUploadActivityMs = 0;
    if (!fpSpiffsMounted) {
        res["stagingCleanup"] = "storage_unavailable";
        return;
    }
    if (recovery) {
        const char* staging = "/ecu_map.bin";
        const char* recoveryPath = "/ecu_recovery.bin";
        if (SPIFFS.exists(staging) && !SPIFFS.exists(recoveryPath) &&
            SPIFFS.rename(staging, recoveryPath) && SPIFFS.exists(recoveryPath) && !SPIFFS.exists(staging)) {
            res["stagingCleanup"] = "moved_to_recovery";
            res["recoveryPath"] = recoveryPath;
            Serial.println("[BIN CLEANUP] RECOVERY REQUIRED: staging moved to /ecu_recovery.bin; no auto retry");
        } else {
            res["stagingCleanup"] = "retained_for_recovery";
            Serial.println("[BIN CLEANUP] RECOVERY REQUIRED: cannot move safely; no recovery file overwritten");
        }
    } else {
        const bool ok = !SPIFFS.exists("/ecu_map.bin") ||
            (SPIFFS.remove("/ecu_map.bin") && !SPIFFS.exists("/ecu_map.bin"));
        res["stagingCleanup"] = ok ? "removed_or_absent" : "remove_failed";
        Serial.println(ok ? "[BIN CLEANUP] staging removed; new upload required" :
                           "[BIN CLEANUP] removal failed; staging invalidated");
    }
    fpStorageLog("AFTER WRITE");
}

static void fpR42SpiffsList(){
 fpStorageLog("LIST");
 if(!fpSpiffsMounted){Serial.println("[SPIFFS LIST] not mounted");return;}
 File root=SPIFFS.open("/");
 if(!root||!root.isDirectory()){Serial.println("[SPIFFS LIST] open failed");return;}
 File item=root.openNextFile();
 while(item){Serial.printf("[SPIFFS FILE] %s bytes=%lu\n",item.name(),(unsigned long)item.size());item.close();item=root.openNextFile();fpBackgroundCooperate();}
 root.close();
}

void handleUploadStart(JsonDocument& doc, bool otaMode) {
    fpWaitWrite = false;
    if (isUploading) {
        if (isOtaUpload) Update.abort();
        if (uploadFile) uploadFile.close();
        if (!isOtaUpload) SPIFFS.remove("/ecu_map.bin");
        isUploading = false;
    }

    // Hentikan semua streaming telemetri selama transfer BIN/OTA agar buffer BT bersih
    hondaLiveActive = false;
    hondaDiagSensorActive = false;
    ymhLiveActive = false;
    obd2LiveActive = false;

    uploadFilename = doc["filename"] | (otaMode ? "firmware.bin" : "ecu_map.bin");
    uploadTotalSize = doc["size"] | 0;
    uploadChunkSize = doc["chunkSize"] | 256;
    if (uploadChunkSize <= 0 || uploadChunkSize > 256) uploadChunkSize = 256;
    uploadTotalChunks = (uploadTotalSize + uploadChunkSize - 1) / uploadChunkSize;

    String targetId = doc["target_id"] | "";
    uploadReceivedBytes = 0;
    lastChunkSeq = -1;
    isOtaUpload = otaMode;
    if (!otaMode) {
        binUploadVerified = false;
        verifiedBinEcuId = "";
        uploadBoundEcuId = detectedEcuId;
        verifiedBinSize = 0;
        binHasExpectedCrc = doc["crc32"].is<uint32_t>();
        binExpectedCrc = doc["crc32"] | (uint32_t)0;
    }

    Serial.printf("[OTA/BIN] Start mode=%d, size=%u, chunks=%d, target=%s\n",
                  otaMode, uploadTotalSize, uploadTotalChunks, targetId.c_str());

    if (!fpFactoryIdValid) {
        JsonDocument ready;
        ready["type"] = otaMode ? "ota_ready" : "upload_ready";
        ready["ok"] = false;
        ready["error"] = "Factory ESP32 ID unavailable";
        sendJson(ready);
        return;
    }
    if (targetId.length() > 0 && !targetId.equalsIgnoreCase(deviceUniqueId)) {
        JsonDocument ready;
        ready["type"] = otaMode ? "ota_ready" : "upload_ready";
        ready["ok"] = false;
        ready["error"] = "Target Device ID tidak cocok (ESP: " + deviceUniqueId + ")";
        sendJson(ready);
        return;
    }

    if (uploadTotalSize == 0) {
        JsonDocument ready;
        ready["type"] = otaMode ? "ota_ready" : "upload_ready";
        ready["ok"] = false;
        ready["error"] = "Ukuran file 0 byte";
        sendJson(ready);
        return;
    }

    if (otaMode) {
        if (!Update.begin(uploadTotalSize, U_FLASH)) {
            JsonDocument ready;
            ready["type"] = "ota_ready";
            ready["ok"] = false;
            ready["error"] = "Partisi OTA tidak cukup: " + String(Update.errorString());
            sendJson(ready);
            return;
        }
    } else {
        uint32_t expected=0,knownRawSize=0;
        if(!doc["size"].is<uint32_t>() || !fpR41Capacity(uploadBoundEcuId,uploadTotalSize,expected,knownRawSize)){
            JsonDocument ready;ready["type"]="upload_ready";ready["ok"]=false;
            ready["error"]=fpR41CapacityError(uploadTotalSize,expected,knownRawSize);
            ready["expectedBytes"]=expected;ready["actualBytes"]=uploadTotalSize;
            ready["knownRawBytes"]=knownRawSize;
            fpFinishWriteStorage(ready,false,false);
            sendJson(ready);return;
        }
        Serial.printf("[R41 CAPACITY OK] expected=%lu actual=%lu\n",(unsigned long)expected,(unsigned long)uploadTotalSize);
        String storageError;
        fpStorageLog("BEFORE");
        if (!fpSpiffsMounted) {
            storageError = "SPIFFS not mounted; check partition / uploadfs";
        } else if (uploadTotalSize > 1048576u) {
            storageError = "BIN exceeds firmware size limit";
        } else if (SPIFFS.exists("/ecu_map.bin") && !SPIFFS.remove("/ecu_map.bin")) {
            storageError = "Cannot remove old BIN staging file";
        }
        const size_t total = fpSpiffsMounted ? SPIFFS.totalBytes() : 0;
        const size_t used = fpSpiffsMounted ? SPIFFS.usedBytes() : 0;
        fpStorageLog("AFTER CLEANUP");
        if (!storageError.length() && !fpBinStorageFits(uploadTotalSize, total, used)) {
            storageError = "SPIFFS capacity insufficient; use partitions.csv (896 KiB) or clear staging storage";
        }
        if (storageError.length()) {
            JsonDocument ready;
            ready["type"] = "upload_ready";
            ready["ok"] = false;
            ready["error"] = storageError;
            ready["requiredBytes"] = uploadTotalSize;
            ready["totalBytes"] = total;
            ready["usedBytes"] = used;
            ready["freeBytes"] = used <= total ? total - used : 0;
            Serial.println("[BIN STORAGE FAIL] " + storageError);
            sendJson(ready);
            return;
        }
        Serial.printf("[BIN STORAGE OK] requested=%lu\n", (unsigned long)uploadTotalSize);
        uploadFile = SPIFFS.open("/ecu_map.bin", FILE_WRITE);
        if (!uploadFile) {
            JsonDocument ready;
            ready["type"] = "upload_ready";
            ready["ok"] = false;
            ready["error"] = "Gagal membuka SPIFFS";
            sendJson(ready);
            return;
        }
    }

    isUploading = true;
    lastUploadActivityMs = millis();

    JsonDocument ready;
    ready["type"] = otaMode ? "ota_ready" : "upload_ready";
    ready["ok"] = true;
    ready["chunkSize"] = uploadChunkSize;
    ready["totalChunks"] = uploadTotalChunks;
    ready["ackWindow"] = 1;
    ready["error"] = "";
    sendJson(ready);
}

void handleUploadChunk(JsonDocument& doc) {
    if (!isUploading) return;

    lastUploadActivityMs = millis();
    int seq = doc["seq"] | (doc["idx"] | (lastChunkSeq + 1));
    String b64Data = doc["data"] | "";

    if (seq == lastChunkSeq + 1) {
        size_t maxBufSize = b64Data.length() + 16;
        uint8_t* binBuf = (uint8_t*)malloc(maxBufSize);
        if (!binBuf) {
            abortUpload("Kehabisan memori RAM saat decode chunk");
            return;
        }

        size_t decodedLen = decodeBase64(b64Data, binBuf, maxBufSize);
        if (!isOtaUpload) {
            size_t remaining = uploadTotalSize - uploadReceivedBytes;
            size_t expected = remaining < (size_t)uploadChunkSize ? remaining : (size_t)uploadChunkSize;
            if (expected == 0 || decodedLen != expected || seq >= uploadTotalChunks) {
                free(binBuf);
                abortUpload("Panjang chunk BIN tidak valid pada seq " + String(seq));
                return;
            }
        }
        if (decodedLen > 0) {
            if (isOtaUpload) {
                size_t written = Update.write(binBuf, decodedLen);
                if (written != decodedLen) {
                    free(binBuf);
                    abortUpload("Gagal menulis flash OTA pada seq " + String(seq));
                    return;
                }
            } else {
                if (!uploadFile || uploadFile.write(binBuf, decodedLen) != decodedLen) {
                    free(binBuf);
                    abortUpload("Gagal menulis BIN pada seq " + String(seq));
                    return;
                }
            }
            uploadReceivedBytes += decodedLen;
            lastChunkSeq = seq;
        }
        free(binBuf);
    }

    JsonDocument ack;
    ack["type"] = "upload_ack";
    ack["seq"] = lastChunkSeq;
    ack["received"] = uploadReceivedBytes;
    sendJson(ack);

    if (uploadReceivedBytes >= uploadTotalSize) {
        if (isOtaUpload) {
            finalizeUpload(); // Existing OTA behavior retained.
        } else {
            Serial.println("[BIN] Semua chunk diterima; menunggu upload_end");
        }
    }
}

// ==========================================
// HANDLER I2C EEPROM (YAMAHA / SUZUKI SCU)
// ==========================================
bool scanScuEeprom() {
    FPOledBusGuard fpBusGuard;
    for (uint8_t addr = 0x50; addr <= 0x57; addr++) {
        Wire.beginTransmission(addr);
        if (Wire.endTransmission() == 0) {
            scuI2cAddr = addr;
            scuEepromSize = 256;
            return true;
        }
    }
    return false;
}

bool readScuEepromBytes(uint8_t* dest, size_t len) {
    FPOledBusGuard fpBusGuard;
    for (size_t i = 0; i < len; i++) {
        Wire.beginTransmission(scuI2cAddr);
        Wire.write((uint8_t)(i & 0xFF));
        if (Wire.endTransmission(false) != 0) return false;
        Wire.requestFrom(scuI2cAddr, (uint8_t)1);
        if (Wire.available()) {
            dest[i] = Wire.read();
        } else {
            return false;
        }
    }
    return true;
}

bool writeScuEepromBytes(const uint8_t* src, size_t len) {
    FPOledBusGuard fpBusGuard;
    for (size_t i = 0; i < len; i++) {
        Wire.beginTransmission(scuI2cAddr);
        Wire.write((uint8_t)(i & 0xFF));
        Wire.write(src[i]);
        if (Wire.endTransmission() != 0) return false;
        delay(5);
    }
    return true;
}

// V5: APK parseAndEmit recognizes diag_dtc_end; its ViewModel closes
// the DTC loading state on this event, independently of clear result.
static void sendHondaDtcEnd() {
    JsonDocument endDoc;
    endDoc["type"] = "diag_dtc_end";
    sendJson(endDoc);
}

// Validated response layout: header, length, service, page, lead byte,
// three or more code/subcode pairs, checksum. Duplicates across tables removed.
static bool appendHondaDtcPairs(const uint8_t* frame, size_t len,
                                 uint8_t (&pairs)[32][2], int& count) {
    if (len < 6 || (len - 6) % 2 != 0) return false;
    for (size_t i = 5; i + 1 < len - 1; i += 2) {
        const uint8_t b1 = frame[i], b2 = frame[i + 1];
        if (b1 == 0 || (b1 == 0xFF && b2 == 0xFF)) continue;
        bool exists = false;
        for (int k = 0; k < count; ++k) {
            if (pairs[k][0] == b1 && pairs[k][1] == b2) { exists = true; break; }
        }
        if (!exists && count < 32) {
            pairs[count][0] = b1;
            pairs[count][1] = b2;
            ++count;
        }
    }
    return true;
}

// Read both DTC services. Pages 1/2 are present in the ANALIST logs;
// page 3 is an optional read (74/03 empty frame also observed after reset).
struct HondaDtcScan {
    uint8_t pairs[32][2] = {};
    int count = 0;
    unsigned requiredValid = 0;
    unsigned optionalValid = 0;
};

// V17: read-only Shindengen DTC exchange. Return on the first complete
// checksum-valid response instead of waiting for an idle timeout after RX.
static bool fpShReadDtcPage(uint8_t service, uint8_t page, uint8_t* out, size_t& len) {
    len = 0;
    uint8_t req[] = {0x72,0x05,service,page,0};
    req[4] = calcHondaChecksum(req,4);
    uint8_t raw[64]; size_t n=0,off=0,frameLen=0;
    while(KLineSerial.available()) KLineSerial.read();
    Serial.println("[KLINE DTC TX] " + encodeHex(req,sizeof(req)));
    if(fpLedKlineWrite(req,sizeof(req)) != sizeof(req)) return false;
    KLineSerial.flush();
    const unsigned long start=millis();
    while(millis()-start<180 && n<sizeof(raw)) {
        while(KLineSerial.available() && n<sizeof(raw)) {
            int v=fpLedKlineRead(); if(v>=0) raw[n++]=uint8_t(v);
        }
        if(findHondaDiagFrame(raw,n,0x02,service,page,6,off,frameLen) &&
           (frameLen-6)%2==0) {
            memcpy(out,raw+off,frameLen); len=frameLen; return true;
        }
        delay(1);
    }
    Serial.println("[KLINE DTC INVALID] RX="+encodeHex(raw,n));
    return false;
}

static HondaDtcScan fpScanHondaDtcPages(bool shindengen) {
    HondaDtcScan result;
    const uint8_t services[] = {0x74, 0x73};
    for (uint8_t service : services) {
        for (uint8_t page = 1; page <= 3; ++page) {
            uint8_t req[] = {0x72, 0x05, service, page, 0};
            req[4] = calcHondaChecksum(req, 4);
            uint8_t raw[64]; size_t off=0,len=0;
            bool valid=false;
            if(shindengen) {
                valid=fpShReadDtcPage(service,page,raw,len);
            } else {
                Serial.println("[KLINE DTC TX] " + encodeHex(req, sizeof(req)));
                size_t n = klineExchange(req, sizeof(req), raw, sizeof(raw), 150);
                valid=findHondaDiagFrame(raw,n,0x02,service,page,6,off,len);
            }
            if (!valid || !appendHondaDtcPairs(raw + off, len, result.pairs, result.count)) {
                Serial.println("[KLINE DTC FAIL] Service=" + String(service, HEX) + " Page=" + String(page));
                continue;
            }
            if (page <= 2) ++result.requiredValid; else ++result.optionalValid;
            Serial.println("[KLINE DTC OK] " + encodeHex(raw + off, len));
            if(shindengen) delay(10);
        }
    }
    return result;
}

// Reinitialize only after a failed read-only probe. Never use a failed wakeup
// as evidence that a clear/reset command should be sent or repeated.
static bool fpShRecoverDiagSession() {
    const String expected=detectedEcuId;
    if(expected.length()!=10) return false;
    String actual;
    if(!hondaKlineWakeup() || !hondaReadEcmId(actual)) return false;
    if(!actual.equalsIgnoreCase(expected)) {
        Serial.println("[DTC SESSION] ECM ID changed; run INFO again");
        detectedEcuId=""; hondaLiveActive=false; hondaDiagSensorActive=false;
        return false;
    }
    return true;
}

static HondaDtcScan hondaScanDtc(bool sessionReady = false) {
    HondaDtcScan result;
    if(isSimulationMode) return result;
    const bool sh=fpIsShindengenLive();
    if(!sh) {
        if(!(sessionReady || hondaKlineWakeup())) return result;
        return fpScanHondaDtcPages(false);
    }
    Serial.println("[DTC SESSION] SHINDENGEN direct read; no forced wakeup");
    result=fpScanHondaDtcPages(true);
    if(result.requiredValid+result.optionalValid != 0) return result;
    Serial.println("[DTC SESSION] No valid pages; recover once");
    if(fpShRecoverDiagSession()) return fpScanHondaDtcPages(true);
    return result;
}

// For state-changing diagnostics, establish a live session using a read-only
// probe. A valid empty DTC page is sufficient; do not clear/reset on no ACK.
static bool fpPrepareHondaService60() {
    if(!fpIsShindengenLive()) return hondaKlineWakeup();
    uint8_t frame[64]; size_t len=0;
    if(fpShReadDtcPage(0x74,1,frame,len) || fpShReadDtcPage(0x73,1,frame,len)) {
        Serial.println("[SERVICE60 SESSION] SHINDENGEN active session reused");
        return true;
    }
    if(!fpShRecoverDiagSession()) return false;
    return fpShReadDtcPage(0x74,1,frame,len) || fpShReadDtcPage(0x73,1,frame,len);
}

static void emitHondaDtcScan(const HondaDtcScan& scan, bool preserveOnFailure = false) {
    const unsigned valid = scan.requiredValid + scan.optionalValid;
    if(fpOledAddress&&!isSimulationMode){
        char codes[32][22]={};unsigned count=0;
        for(int i=0;i<scan.count&&i<32;++i){uint8_t a=scan.pairs[i][0],b=scan.pairs[i][1];if(!a&&!b)continue;snprintf(codes[count++],22,"%u-%u %s",unsigned(a),unsigned(b),fpOledDtcName(a,b));}
        fpOledFaults(codes,count,valid>0,scan.requiredValid!=4||scan.optionalValid!=2);
        if(!count&&valid)fpR60View("HONDA DTC",scan.requiredValid==4&&scan.optionalValid==2?"NO DTC FOUND":"SCAN PARTIAL","* BACK");
    }
    if (!valid && preserveOnFailure) { sendHondaDtcEnd(); return; }
    JsonDocument start;
    start["type"] = "diag_dtc_start";
    start["ok"] = valid > 0;
    start["vendor"] = "HONDA";
    start["partial"] = scan.requiredValid != 4;
    start["pagesValid"] = valid;
    start["count"] = scan.count;
    if (!valid) start["error"] = "Tidak ada respons DTC valid";
    sendJson(start);
    delay(15);
    for (int idx = 0; idx < scan.count; ++idx) {
        const uint8_t b1 = scan.pairs[idx][0], b2 = scan.pairs[idx][1];
        JsonDocument item;
        item["type"] = "diag_dtc_item";
        item["index"] = idx;
        item["b1"] = b1; item["b2"] = b2;
        item["code"] = String(b1) + "-" + String(b2);
        item["desc"] = getHondaDtcDesc(b1, b2);
        sendJson(item);
        delay(15);
    }
    sendHondaDtcEnd();
}

static void hondaReadDtcAndEmit(bool sessionReady = false, bool preserveOnFailure = false) {
    emitHondaDtcScan(hondaScanDtc(sessionReady), preserveOnFailure);
}

// Service 60 response: exact five-byte frame, valid checksum and status.
// 00 and 01 are both observed on the user's ECU. 01 is also documented
// as a successful DTC-clear acknowledgement on some Honda ECUs.
static bool parseHondaService60Ack(const uint8_t* raw, size_t n,
                                    size_t& off, uint8_t& status) {
    status = 0xFF;
    off = 0;
    for (size_t i = 0; i + 5 <= n; ++i) {
        const uint8_t* f = raw + i;
        if (f[0] != 0x02 || f[1] != 0x05 || f[2] != 0x60) continue;
        if (calcHondaChecksum(f, 4) != f[4]) continue;
        if (f[3] != 0x00 && f[3] != 0x01) continue;
        off = i;
        status = f[3];
        return true;
    }
    return false;
}

// Explicitly separate the documented clear (60/01) and ECM reset (60/03)
// requests. No automatic fallback or retries of a state-changing request.
static bool hondaService60(const char* operation, uint8_t subcommand,
                           uint8_t& status, bool freshLocalId = false) {
    status = 0xFF;
    if (isSimulationMode || (subcommand != 0x01 && subcommand != 0x03)) return false;
    if (!(freshLocalId && !fpIsShindengenLive()) && !fpPrepareHondaService60()) {
        Serial.println(String("[KLINE ") + operation + " FAIL] Session unavailable");
        return false;
    }
    uint8_t req[] = {0x72, 0x05, 0x60, subcommand, 0};
    req[4] = calcHondaChecksum(req, 4);
    uint8_t raw[96];
    Serial.println(String("[KLINE ") + operation + " TX] " + encodeHex(req, sizeof(req)));
    const size_t n = klineExchange(req, sizeof(req), raw, sizeof(raw), 350);
    size_t off = 0;
    const bool ack = parseHondaService60Ack(raw, n, off, status);
    if (ack) {
        Serial.println(String("[KLINE ") + operation + " ACK] Offset=" + String(off) +
            " Frame=" + encodeHex(raw + off, 5) + " Status=" + String(status));
    } else {
        Serial.println(String("[KLINE ") + operation + " FAIL] No validated service 60 ACK");
    }
    return ack;
}

static void markHondaDiagnosticFinished() {
    // Commands execute synchronously in loop(); defer telemetry until the
    // completion messages are queued. Do not change streaming enable flags.
    lastHondaLiveMs = millis();
    lastHondaDiagMs = lastHondaLiveMs;
}

// ==========================================
// ROUTER PERINTAH JSON DARI ANDROID
// ==========================================
// Physical flashing for supported Keihin profiles, after explicit WRITE and image preflight.
// No automatic write on upload; ACK is not readback. Use on spare ECU at bench.
static bool r68WriteLatched=false;
static bool fpRecoveryRequired=false;
static String fpR43FailedProfile,fpR43FailedRaw,fpR43FailedImage,fpR43FailedSha;
static unsigned fpR43FailedBlocks=0,fpR43FailedBytes=0;
// Post-programming state: final ACK is not a verified ECU restart or readback.
static bool fpAwaitReconnect=false;
static uint32_t fpFinalAckMs=0;
static String fpProgrammedId;
static String fpProgrammedImageId;
static constexpr uint32_t FP_POST_ACK_GUARD_MS=1500;
static bool fpPostGuardActive(uint32_t now,uint32_t finalAckMs) {
 return uint32_t(now-finalAckMs)<FP_POST_ACK_GUARD_MS;
}
enum class FP68Rule : uint8_t { Envelope, Zero, Write, Final };
struct FP68Step { uint8_t tx[11]; uint8_t len; uint16_t wait, after; FP68Rule rule; };
static const FP68Step FP68_PREP[] = {
 {{0x7D,8,1,2,0x50,0x47,0x4D,0x94},8,0,0,FP68Rule::Envelope},
 {{0x7D,8,1,3,0x2D,0x46,0x49,0xBB},8,0,200,FP68Rule::Envelope},
 {{0x7E,6,1,1,0,0x7A},6,0,10500,FP68Rule::Envelope},
 {{0x7E,5,1,2,0x7A},5,250,0,FP68Rule::Envelope},
 {{0x7E,7,1,3,0,0,0x77},7,0,0,FP68Rule::Envelope},
 {{0x7E,6,1,1,0,0x7A},6,0,0,FP68Rule::Envelope},
 {{0x7E,11,1,11,0,0,0,255,255,255,0x6E},11,0,0,FP68Rule::Envelope},
 {{0x7E,6,1,1,0,0x7A},6,0,0,FP68Rule::Envelope},
 {{0x7E,7,1,14,1,0x90,0xDB},7,0,0,FP68Rule::Envelope},
 {{0x7E,6,1,4,255,0x78},6,0,2000,FP68Rule::Zero},
 {{0x7E,5,1,5,0x77},5,250,0,FP68Rule::Zero},
 {{0x7E,6,1,1,0,0x7A},6,0,0,FP68Rule::Envelope}
};
static const FP68Step FP68_FINAL[] = {
 {{0x7E,5,1,8,0x74},5,0,1000,FP68Rule::Envelope},
 {{0x7E,6,1,1,0,0x7A},6,0,0,FP68Rule::Envelope},
 {{0x7E,5,1,9,0x73},5,0,1000,FP68Rule::Envelope},
 {{0x7E,6,1,1,0,0x7A},6,0,0,FP68Rule::Envelope},
 {{0x7E,5,1,10,0x72},5,0,1000,FP68Rule::Envelope},
 {{0x7E,6,1,1,0,0x7A},6,0,0,FP68Rule::Envelope},
 {{0x7E,5,1,12,0x70},5,0,1000,FP68Rule::Envelope},
 {{0x7E,6,1,1,0,0x7A},6,0,0,FP68Rule::Final},
 {{0x7E,5,1,13,0x6F},5,0,0,FP68Rule::Final}
};
static uint8_t fp68Sum(const uint8_t* p, size_t n) { uint8_t s=0; while(n--) s+=*p++; return s; }
static bool fp68AllFF(const uint8_t* p,unsigned n){for(unsigned i=0;i<n;i++)if(p[i]!=255)return false;return true;}

// V21: exact APK asset provenance; checksum corrections are an in-memory overlay.
// Raw uploaded BIN and transport CRC remain unchanged. External correction requires profile identity and known offset.
struct FPChecksumPatch {
 const char* targetId; const char* rawSha; const char* correctedSha;
 uint32_t offset, before, after; uint8_t width, mode;
};
static const FPChecksumPatch FP_CHECKSUM_PATCHES[]={
 {"01037B0F01","9A2C93A55D7164D7FA0143B811DA2312C3D1667E0DA252012D32C157FE6F3FA9","6F54FBB38B604090B2771B9102D3DC97B31623FD7C52FEC951A3B1786802C31F",0x1C450u,0x0F3A9357u,0x3021B419u,4,4},
 {"01037B0F01","1CE005996668B031FB5ADD067854C2A64A38ED704C21B0387587C3FE7E098770","E2A6801775B82CF5E0FECD9DBAA3FD1FD9AAC9EFF73FAF297D991FB8B52CB88C",0x1C450u,0x0F3A9357u,0x5911E761u,4,4},
 {"0101340F01","A7CCABC8627F5B618F4808C3A70A3725EC10DE4049EEB7C2F9746D35FD2F6798","D8C9B4E13C99323DCF1BD26853C378C181E383FDBA18D5336F1156E8E81E0868",0x7600u,0x00000042u,0x000000E4u,1,1},
 {"0101340F01","54C8BA6A72BE6FF88BD75B89463511FEA65CA1156A9A3C95B1EA9F994FF90929","5EE9688E033CB87D362D513B151C187FB10D1F5F320A8D4BF4D3A172A4F3AE2C",0x7600u,0x00000042u,0x000000C3u,1,1},
 {"0101340F01","B58FF9579D7F2E875D3FF93AAB5C5C04BF0014D21A73E932824650C92FECDFD2","3EAF2A474659A5E7E19FC91E9078508499F53CD8F248389409D61A9DF5901B09",0x7600u,0x000000BDu,0x00000078u,1,1},
 {"0101340F01","55CACE6564949A961BA4B1F40B367EB0CC94D2CB6666E0375562C73998C6B47B","4160977B71D03E239A4E463A9CB53F22280EB51EAC6935B84584AAB310BA9A1A",0x7600u,0x000000BDu,0x00000070u,1,1},
 {"0101340F01","F868C17E90882F64AD6D39A5E2001C8E1D64612F7030C14D8A6079D1149554AC","72CF639953D541839D376624667B26F4D018EC2CCB8469CFAC3CBDAA01778153",0x7600u,0x00000042u,0x000000BDu,1,1},
 {"0101340F01","631B118BE50C425F1287326A053FC180CB678361A11E8F39205EAF1C55190031","8182A91F90729DEED3F3CFBDCB8EEB21E88F6D476814ADBC225CA6F86EC2194C",0x7600u,0x000000BDu,0x000000A5u,1,1},
 {"0101340F01","FA4A76AEFC44995375D0886D6B7EABB84A051DA0BCD34C32FAF09035F7A3E20D","BCCDBBC3EC21C8AF23FFECD68B14D4F2BE3688D4ABDD1555D4D9B18D4FC80A7E",0x7600u,0x00000042u,0x0000003Au,1,1},
 {"0101340F01","693B0D3B1A383EC8AE530DF68BE1F7BE7A8C100B697200A87436B22865788F7A","7B101C7869ACFE66EB787CF137BEDD64B01DD16E9D6423552A0485992A3C7FA7",0x7600u,0x0000003Au,0x00000048u,1,1},
 {"01037A0F03","43870F102BAD8F514D278274087B5498DEDE5C31EDF265ABAD43D989684EAD19","3A34EA6ADD08E662A047FD97BE3DE56AFDA39F82EC4872F180CCBBD89980BF1B",0x3BF1Cu,0x35EA6DEEu,0x5D489B18u,4,5},
 {"0103790F03","AE386976298BB366DF410D15964E63F1E88F2BD625246CE4EE393AC92AD495AA","221775F007D544F2CF7A5CB1188A522972CE6BEBC2EE7982B2CE5380858D8600",0x3BF1Cu,0x3390B4F6u,0x19149ADDu,4,5},
 {"0102E30F01","215A04CA6BEAC7A0ABDFCAB6E3D68DBBBCC2C05E7B0E637753EF00655F73F9CB","ADE3C27C02542E6221102FFE5E710A046559EF46FE3A7E0A3525D3BCB0E32E0E",0x1B8FCu,0x0B603403u,0x296940CDu,4,4},
 {"0102E30F01","D6CFAA95D63CA0F856829B5CB55843F33C0B40972C50B7AC763FA9D4FFE7DA4E","8D00C01E03F381448DD5925C2104FA6FE869B10BD721A3A3DDBF75742FEEB36A",0x1B8FCu,0x0B603403u,0xF876D245u,4,4},
 {"0102320F01","64A361C8B3D97F0A8D5A9808DB34AF3B86DC7220DB53B1810A6FD849254A1E33","BCAAD4295A3EC91045524437C2EEB8A71C9AB39495D4D3760E46D1BBD7FCE31C",0x0u,0x00000076u,0x00000033u,1,1},
 {"0102320F01","A058B9122D6C570FE1A6F8B0120B4BEF55D3BC8B022E43558BE160AE3F26508E","12D7BCFC7E1A8DC368C0F3D468571E052AF4B2C5EFD257B2B631428B4BFC501E",0x0u,0x000000F4u,0x000000BEu,1,1},
 {"0102320F01","3CCE09E9CB57D407FA6EB16624C828083789DD90129A23A2AEBD80ACF29BB07C","A61FA88D4E772060E2F64AF7FEE47239E03A0DBC2DBA2EDC20CF074C9AFDA4A4",0x0u,0x00000040u,0x0000004Cu,1,1},
 {"0102320F01","3D455F5C93444EEBC0CA4BF1BD97B83DBEC7DCC94F980DE53F38EB48C3F740F8","090EB694087F368712F661B6CD7FE4DCE104D86B6337809EA14D85BB67B52B3C",0x0u,0x000000C3u,0x000000A1u,1,1},
 {"0102320F01","55607468A037120BA0534138756DF23EC9B62FD040449820F676A9E85BAC63B3","1FAD75B7300E3A02AF540FC25B106131AF0A6187DF459CBAB033D7F850EA0776",0x0u,0x000000C3u,0x000000B6u,1,1},
 {"0101870F02","A4434254183F59DDDFECFA9EADC392713F971DB438CDDD848DD721E0A879F0B2","19FE719949B4B2E0CFA98480164ACE3CA7C111075BF32F38C7CE364395B26358",0x0u,0x00000092u,0x00000095u,1,1},
 {"0101A10F01","2D241468A4303F61FD44432E8FA297A6D48D1097D2C27DDE1A32095B18C0091B","23356392FF2784570465C7769722AEF489AD9D0D7614299A442E676883A31E35",0x0u,0x000000F3u,0x00000019u,1,1},
 {"0101A10F01","FF434335466FF06132AB2C536FD16AEB16B403DE583B89A00DBA054E64506722","13BD1CD0CB19EDCB52B0F1578B23BCB6B7E69C72AD434D4C55F95DF3A99BD509",0x0u,0x000000F3u,0x00000080u,1,1},
 {"0101A10F01","5FBD0316C111F774ED4D6BACC1373437F3D67DAD3C0025F6792ADE59DD4586D8","F03B80900DE0FABA4AED27BA4C305093B60D400A7FC532C37060A89580E33F6F",0x0u,0x000000F3u,0x00000084u,1,1},
 {"0101A10F01","E61424041AC75096BAEAFF988256F9BA9C6475B1AABB99BE7F7878E045B10BE6","0004F1562C10981DFFC2F40CCB9A7680CB66AA3E0624D058E598535C784FDBB1",0x0u,0x000000F3u,0x00000049u,1,1},
 {"0101C90F01","EBBFF115AB5E5D2592404C27B6EF9C84476C82EE1D52678418D40C9C8A53E53A","78896B4054B0AAE368D00333DDC0D920387FAE1928195E10AA81A1182E86BA10",0x0u,0x00000094u,0x000000A4u,1,1},
 {"0101C90F01","7098FEB5C186AEA15B77D86F79CFB9460FF260362FD403AB160F05A57AD92335","AC16B3EC15343BAE9EBE04865AC1E03941053283C5B5158D31C84F376C4B9346",0x0u,0x000000A1u,0x000000E6u,1,1},
 {"0101C90F01","375A2DD4629381585BBD91215912757A39D749094ED280A1F6DC9DA2ED76E64E","A21692E102D8ADA36B64044F6D9C9662446316BED614CF41A8F970A7DDF54797",0x0u,0x000000A1u,0x000000E6u,1,1},
 {"0101C90F01","9E7305AEACB94300D22CAE288164D11406C4658FE6E698FAB186B02D953063B2","C1FBD68FD65AC3856FB57FAC833A99C7EF8241E3C39094335633E8E2096D04C0",0x0u,0x000000A1u,0x0000006Bu,1,1},
 {"0101C90F01","BAD9AB58D47FCC83E0EDF477914D8D7D0DDA10E12B810E235C1FCCD5F221D645","2DA819DFD1618B0A8349D0B7403EC8A0FA7BBAD1F818C74D39A51300FD258FCF",0x0u,0x000000A1u,0x00000009u,1,1},
 {"0101C90F11","CB56978F4F4DD62FEEFA3C0F4C7FE467A93732531B893ACD53ED7A965B6CFE21","AFBF3602F8A59F5A23A410EADA3225DDEE09E64B28D1EBB6EAFA840DFF42402F",0x0u,0x000000A1u,0x00000041u,1,1},
 {"0101C90F11","4144337610B498DB3EA60001C5A6FFA44C62B4F44B76ECBF6378560C87532A52","F1C02B003F12A22D57F65A06FEAD831952C704278BF50A075903B2738CB7E521",0x0u,0x000000A1u,0x00000025u,1,1},
 {"0101C90F11","3707316F76FE37676CF0911504D3FB36D4F59C48CC8262BCF56452452A892733","DF716E9A08A2E9A6874C0E19B817C2B5F8C0BA261F7CBBD6FD2BF87DFBC4CB97",0x0u,0x000000A1u,0x0000009Fu,1,1},
 {"0101C90F11","EAAFCED2B0A22F507D706B298C13DBC0C7F8797DFABD769B60947E9D61D1CEF3","5A1179D6517995894F2CEA86B07D335663572050E6DB54FD39FDA3A12C18A549",0x0u,0x000000A1u,0x00000095u,1,1},
 {"0101C90F11","B95AD28DE7C238ADABE3C7B705319325981402B3EE9F99D113D188DA14C8F81D","B9197CEF7B29C747FDFB2F5D2EC3D0FD529829099D35DAA4B5306F99EAF839D0",0x0u,0x000000A1u,0x000000D6u,1,1},
 {"0101C90F11","3EC72F965500389BD6EB22FB48BED44A6744540B9DC97ADEE41BCD7FAC3DE047","E33ED0E671C87D0487CD5288CE85E2A51FB1D959B68A72196AEC25EDB444BBB7",0x0u,0x000000A1u,0x000000D6u,1,1},
 {"0101C90F11","49E4BE17B46CD84F0F3A22677FAE8B423A8FCB7C5986762741A617D3C033599A","4BEF5C299EA6998AE823973110A31F2CDBD1A1A6F721968D73818D52F1C4F4DE",0x0u,0x000000A1u,0x0000005Eu,1,1},
 {"0101C90F11","CA2C2CB9026839713C75153E5BF8A44A3B754A7ED474353712D494AEA6B49F58","C6829171716D134CE712E199B2A43163A1ECC53A074B585F0377625E4F636D4D",0x0u,0x000000A1u,0x00000064u,1,1},
 {"0101C90F11","C08EEFABE2207E1123AE1C6AD4DF01008172CDC31FA367A7D89E6B63417866FD","12D03AB792885C65800D7C24A66F4B9511505D1F57F68C5A2CD993ADB1122E81",0x0u,0x000000A1u,0x0000005Bu,1,1},
 {"0101C90F11","BA2E1242BF25AE3883E6F9C065B8140C250C3BE5AC2D41E58BD0096AD48BD9B7","4F8FF075DACC95DFC3DAA8F1D8A271D6DFF04498768BB6874D3E43D160459D87",0x0u,0x000000A1u,0x000000D6u,1,1},
 {"0101C90F11","46CB449110CB5144B3FFC03815AF2A38BDC1D2637585172B75D67432DF72B654","11970F103291720B6E97DB8E0A4E851EF88B1A96949FC86752B8D80C3FE19362",0x0u,0x000000A1u,0x000000DCu,1,1},
 {"0101C90F11","7DF1084C915A9D84C5F7F00E77D88D3BB7E8D82AAC8E18D1D577D8B785F889E2","9DB56A90B17BDC90FDA7CA33598BE57EAC7AFFCA88699AC46750E67B443B9B8D",0x0u,0x000000A1u,0x00000055u,1,1},
 {"0101C90F11","82CCCC8587D88CA434B6A1F7746675EEC620EF1F1338F57731316B81E2B10FB3","5FC551211FD8D8D96CE6251EC6E7826392D07A846B3CF67DB4D4B17ACE36502F",0x0u,0x000000A1u,0x000000F9u,1,1},
 {"01018B0F01","D6D38A441A562DF977651B19434A78D9A40E6609882199AABDFFFF7A4A0F50F1","670B2387FC7C9FD5A45519DE278DBF4F96510E2F54AFD9503C81E06C865B2354",0x0u,0x00000092u,0x00000033u,1,1},
 {"01018B0F01","871846FBE69FF19939492408CAD317552BD03137A7E239B7D6A9061C2A602E99","F55A6F4D0E1D3D41AA042A9BFBE074CD221A2E53209674BB8DF660BA47D1A8DD",0x0u,0x00000092u,0x0000000Au,1,1},
 {"01018B0F01","B903824202B82A378265B67F9FB59BD791085C0EBEAA2DEB6F66F11089CD3D25","9EEE16D68401B4835436DDB7FCF3A950BA331156C4C169987F240AF70AD77F0E",0x0u,0x00000092u,0x00000016u,1,1},
 {"01018B0F01","9C82F43DA68A38F7444B32D54188A0E64156936895D3BBA8C21D78BA23CD2852","EDFBC573F1D5C94E979249927DBC472C07E618138AB1E0200B1481B26CCA6E66",0x0u,0x00000092u,0x0000005Cu,1,1},
 {"01018B0F01","AC0DACDED8D1747A7B0A5A77F7C8DAC39F19ACA21EAF1F17EBBD2EA564DEC60E","7AFAA497867DD58AEF2C342E57FE7DD323C64D07BFDE4C13A99354AB2DE961A6",0x0u,0x00000092u,0x0000003Fu,1,1},
 {"0101CA0F01","E60403FC583736FD7A4954D580D338F6093E60731F526FBC8CD605345477BD5B","70F5835A836989262BD468A5FBF116A8A52BDD8707BB05D2FE19A7F51589CF56",0x0u,0x00000033u,0x0000003Au,1,1},
 {"0101CA0F01","CF315D8A3B042483D920111CF8A1DEAC77A1E338602493D330064E5A695568A3","14433B6332DCB0ACAF9E5520BFBA753A64B18BAA5994AA364304D973020C4B4F",0x0u,0x00000033u,0x00000086u,1,1},
 {"0101CA0F01","374ED4DDDEA8784902E35AFC1151B47FB4D7BB3D34C18C09BD45EFD22893E658","79344014AB7CB04307AA47D7AF4C2684D8289990630C037A1FA173AB9F60C981",0x0u,0x00000033u,0x0000007Eu,1,1},
 {"0101CA0F01","667AC1EE807E81F393A59719ED95B074E69EAB4BDE1931C9C2C0D8781749EE43","AD02095B041F2E2C26BDB7941A1A85926F2C5BE4A6653E258C61A6B98F97F2EB",0x0u,0x00000033u,0x0000008Eu,1,1},
 {"0101CA0F01","F834D377582CFA7760DB3728267AE2DDDDCEE8FC3170630FB8C71F26733F53C9","5AC5E32713F8AF8B7309AC689483A6B42863F4E7216CD0C9FFA356C22D29CE78",0x0u,0x00000033u,0x00000036u,1,1},
 {"0101CA0F01","987096BA0CF2C16C2E5B95032A6EA4D083C1D3D772129E11DADDCCCF0450344A","B27F78232E97827743C8B5E5F4E3D20F44984F32FF708C1DBC670E68E6D35AEC",0x0u,0x00000033u,0x00000092u,1,1},
 {"0101CA0F01","800687185BB806F82A0F4427C2CCDC3E3C2CF1CF6843AA8E197C6E32C6E01816","DE5FEABBACD0DA80BEA89089236A1B4B6A5CDB1D734810BB86C024F1FE4661F9",0x0u,0x00000033u,0x000000E2u,1,1},
 {"0101CA0F01","0EDBD963A1E3E0FDB719A860BBD7F8A44A95BFC42AD45000BA924738BC92F050","EA76406E73F8ED17F2D9F1708780D47EEE85D1A220AF23DA20F2C2651A85A09C",0x0u,0x00000033u,0x000000E3u,1,1},
 {"0101CA0F01","552FEE8EA21CD74EAD98032C1247195F986C83457C9A1B98612149231F2E0B1D","9B956F07E917E1ECCC92B4EDD008DC3BC75DDAAD1DD29E07AC4F9CB180E5C60C",0x0u,0x00000033u,0x000000C2u,1,1},
 {"0101CA0F01","99A4BD23D0D33A71DF5AF513FA834D192560EF142CE0787DB91D5EF13C22C20F","9EB4B2B9BF83098FCE101F8534E72C3E825E87AD5665A15386E9B21B34DB4236",0x0u,0x00000033u,0x00000037u,1,1},
 {"0103920F01","37099E1DFF557B3E4692786311FA591C6889818EB71AA15843E6DD9EA5833BEC","89FCFE8DD228EB05B833C1F1B2D87B6DDC7A531839426563F7E3A3BF4B5AE67B",0x0u,0x000000ECu,0x00000088u,1,1},
 {"0101A10F01","3D0281746D94094416D627130135293C9FD7F196474F80D06224B2FBF7DCAC22","1FF2A654D3612A04D5240036060E55D5CA0AF1BAE3902B4A2566F02214C58DF5",0x0u,0x000000F3u,0x0000007Du,1,1},
 {"0104D80F01","55254CEDE948FEBCA795D7986F34D860F7C1198D2660D9694A4ABEB6FFD237D7","EBF7B295D6CAFD8EE815604BE58EA4588D96BDB0724F5E04B7DA2946CDEEEB61",0x3DAD4u,0x155527E3u,0xD857EE6Cu,4,5},
 {"0101730F01","C2A7D73A93B57048A4961B4D7839E1E558B610F828645FEDAA8A84F03A7E8B80","2332753E006187B26FCCD1CED40E8ED480769F473F78DF144FA37D1550056D69",0x1AFE0u,0x01D2AA27u,0x01D2A7BAu,4,4},
 {"0101730F01","46FAED62DF1D0ACBD8C65013D9A91026552B2457AD60AC58753C236BA59A9603","ABA2C373B208E4490D58E52B998308372841EB8F0F7146D0F2E0CACFEA4DD299",0x1AFE0u,0x0BA2C20Du,0x29ACF717u,4,4},
 {"0101AE0F01","F25D7D235D32724528A61CE7C5738AFDD2807727AB6DAF848A9FE98ED57DC83A","C6075EB4AED5F361F6AF6FC76D566EE95323A869573D3AB21B399983C7E1841B",0x1AFE8u,0x76904FF8u,0xA6F37C22u,4,4},
 {"0101AE0F01","08E47DC3A6F3AF5F10E692C2213C993C314749093A3A5F5334B55FF4C158ADDF","9BA0A92521079109C25F2670EB78C47880C5C0B664630A2336B735E115444714",0x1AFE8u,0x76904FF8u,0x41D423A2u,4,4},
 {"0101AE0F01","3BFBF8EFDE61FD0EF86CFBB3973EE47D64566D6DE1F5176FF9A4CBAFB0DCC54B","45C4632F920A204ACBE0E09EB13C6C62A1B16C221C7B42B6A0CC0B8CBFE14188",0x1AFE8u,0x76904FF8u,0x96296FAFu,4,4},
 {"0101AE0F01","6D6A1ABCCB23E634CEE11810229C657D39F9869DB08219B5BFACD62E36DCEC24","802415ADF2B468E3AC0FCA12C58E1C4E7821F833808D76945641E3195F724923",0x1AFE8u,0x76904FF8u,0x52312FDBu,4,4},
 {"0101AE0F01","0C3C58CDF17019AB138309FA29BE1144F91FEC03AF0387A1D72D2C7B642B070F","09FB53B3F405AF10B8BB51A21A2105AF450A92B679D0EA9074AE5D19408970B8",0x1AFE8u,0x76904FF8u,0x68334171u,4,4},
 {"0101C40F01","261941C0DB08DB9B4328C43A5C5172DE39958CC05136FFB8D1B4D742EB9E7980","8E88E87ED2D441B25D0C07A565D9632FB92274C25101D265BA69514C94463DCA",0x1B610u,0xFEB80C24u,0x826C90C6u,4,4},
 {"0101C40F01","4FF8916B069E5F2B4A4FE877AF2F1D8A9631033865FAA471D119D028EBA97A31","96226AD96AD9E308E8CE89DBB983D2A2F517A10C21D4919F258612623C118892",0x1B610u,0xFEB80C24u,0x4DE94016u,4,4},
 {"0101C40F01","43A5A334AF10B69FFAD59636E9C2BEE07ECCAAC215728DC9913ABB668270FEB2","CE322756DAA051812437340F94BC054AF3EBEA026583382B90FABA72690330C6",0x1B610u,0xFEB80C24u,0xD9DACB7Au,4,4},
 {"0101C40F01","E0DFF86BAC4521D6940F7ABDDC905C99002799C6048E3003D207E3569A1C59DA","E19FC5438A70532DFC531776E4419FF134569B1DCF17646CDF3B3CC04BCE6729",0x1B610u,0xFEB80C24u,0x8B326924u,4,4},
 {"0101C40F01","CF3884E3D51EC15D4803C022FBB9B6E0FBA8F686A9F8A5CED794374780485A73","ED7F6093A81A34DB962EB45815C43CD7B4533AB2F7F2D66948AE61426811FE85",0x1B610u,0xFEB80C24u,0xEB77D5B6u,4,4},
 {"0101C40F01","3B5E95485C447FB14CE0B2F83EC4E7374660341FF2453A17DFEA3D8F87A882CE","7E365E23BC44A47FB2BCA7A09B968184FEE440E81548A08C8871731D69C00560",0x1B610u,0xFEB80C24u,0x25380F88u,4,4},
 {"0101C40F01","0D4C031AE37D08FCA9E7CA6FEDE40827AAF7BFBDFA115B55DF2B316B097E7184","4E9CDD27C0BBFB16CBA74E31D496BEC762A609D3C7984808D668C3C4A0E7475E",0x1B610u,0xFEB80C24u,0xFCA6E6ECu,4,4},
 {"0101C40F01","70F23D8D492F70CA7D47FF060A0303F9F349D62487F6A8810F6B102A81F7324D","22AA108BECB811ECE824F4FA8F5F6B0392419BD0F2314AB22DE6B33360A7E331",0x1B610u,0xFEB80C24u,0x7FBF6A14u,4,4},
 {"0101C40F01","6BC1470AEB320142C14388C678E7DA8A9A339B6E8B0B3D10F842EEDF930DE0AB","3A34382A38FB5B21A75B39B87776988ACA0511D51184A85EA2F2B47915E5B4C7",0x1B610u,0xFEB80C24u,0x5EF9494Au,4,4},
 {"0101C40F01","D6DC2B56665D4193185515DDE3CE9B1A86B9F6FB80D2D49CEE268CADDD5DC933","8BC7C2A434D3A684E2E5883F48944C394DB5062DABE0B2810C9BE2FA10EAF872",0x1B610u,0xFEB80C24u,0x98BA830Cu,4,4},
 {"0101C40F01","E5F760A03B8DD0FED8B8CBE69CBCFA8EB75102B0DADDDA4C9383A80803CDA46F","A26FE8A1B311F4A4393FA0249FC00837B329E1B2F3BC832DF08D94183424DA47",0x1B610u,0xFEB80C24u,0xB629A07Cu,4,4},
 {"0102450F01","4A451284EDC0D27C810CE089B641AC543F97D35C3D53D0503FE60E02CC0E2349","C0DC04FA9D4E0EFFF04D074F6D763D609BCBA6453BE187693D94FA0EED95A852",0x1B678u,0x8E66F001u,0x313EACA8u,4,4},
 {"0102450F01","AC6EE727273B769B0DE4C9705847B65E3744D3CC090A3E206B448D45AED05B1B","26244F850A3CDD7E83DA3161A9A893610F9958F509C62440F02E3F2AB54D1A32",0x1B678u,0x8E66F001u,0x8290CB91u,4,4},
 {"0102450F01","B9E85247360FC1A1D694C170B4C0F76CAE97E591D77EA75A72B2A8AE69A5E177","8A67A75E0EA8569D7144E56DFC9ADE7DC91ADEFD2E411CCE8F11949C85C2889B",0x1B678u,0x8E66F001u,0x6D96D2B5u,4,4},
 {"0102450F01","27464414F313E40CDF1296C514D00BC2870F32DB9E28C31ECED43DE2BE9F884E","D60A51F56B06845697C975EC990D67869A226FE79D844D1E5D509A40436213BE",0x1B678u,0x8E66F001u,0xB347E8D1u,4,4},
 {"0102450F01","865B0628B1759489008FCE91ECE634C6AE985297506C20C10AFA9C190AE340CA","B9004664C18BFD04E1821286466ACCAB3E742E91BF479E4EB3AD4749969DEBE9",0x1B678u,0x8E66F001u,0xCB82FDD2u,4,4},
 {"0102450F01","EC51DFBC29CF1918F1D1A5BD09510BA2EC8FEFDB595B87880BE59E5BFDEAB67E","53BCD7284B27E8EC84AD4C12B06C289DF338FFA72A13596490E462B37730FA79",0x1B678u,0x8E66F001u,0x3BD6A2B7u,4,4},
 {"0102450F01","91F2AE4E8025AAD6A094179E2A25DC4EE32A5D43D31A369868D7AEF8FAAF202D","77346CC841CC6ED4D91E0A497F81F23A8FFC8E3A4D40147BF689816751997666",0x1B678u,0x8E66F001u,0x01394486u,4,4},
 {"0102450F01","864D445861E60032592AA2C773F1E0786014DCD85587AE8E22B79D6543FD08E0","5441F7811C1D6051634D3B7C21C8140F28BBD133732ED9C59974378BEAF66D7B",0x1B678u,0xA2D90FB3u,0xCF114B96u,4,4},
 {"0102450F01","8E9B10146F01378DA48249C60E2082D62E06F906F2F25BB99F48EEBC6ECF281A","7E5FC8653DD2205E90BA66B4CEEFD84CA45ECD4C2250B77C6E44402BD7B4FCBC",0x1B678u,0x1D9073DBu,0x13DE6B89u,4,4},
 {"0102450F01","84D57CCE4CDE8A5BABC8AE859AF0762EE9867AEB992019231FBB941ABAAA5D2A","34E9333E2A557335908D2CC924373BE5247C9455B07D1F6CAB48AAF2C2FBFD16",0x1B678u,0x8E66F001u,0x5F0499F8u,4,4},
 {"0103060F01","DFBE1381E543BDE106EA503895ECAE56F1ED6CC08DC2B89CEA605782E82365E0","EEE3232D80E506241D58E3E4FA42692EF3D3F807B8FBD2C3DFACFF196DC12913",0x1BF70u,0x0895E6AEu,0x0400CDB8u,4,4},
 {"01046B0F01","23FA19941790E424B25FC4E9B68AA9C01D3926848E5E9ED9408BEF030C91462B","6A2DB9276B29AF20AF621E6769F3647D444E4B2A9E42515EC8A096E5086EB6D8",0x3DA60u,0x60FDB95Bu,0x3A939C61u,4,5},
 {"0101200F01","51F10A4A144C4C78C954C956D2DC9A1BF23589AD9022E0B7B2E2AABA44BB4B21","F5B1BAB83C29F0390FABAE329D80D3BD00133CE4C98802BF5559173149B551A1",0x7600u,0x00000094u,0x00000093u,1,1},
 {"0101F30F01","AA3A48B07B7B4C43E7442D61E96ECD9672EE24B49224E0372098F1E2C5AC77A1","564FCB8EAC148561F0FA8BB5693B6772A0295316128635F8D1206C4F47701D7B",0x0u,0x0000005Eu,0x00000096u,1,1},
 {"0101F30F01","045201C42E13EFA1B2C0F6555BF837A01CFE711C7E39CD0723AC81E5DDBF8FEB","EDDE160D3CABEEC31AF60435961D71A74B2EFD43CB0301D7240FA9859A505DC4",0x0u,0x0000005Eu,0x00000060u,1,1},
 {"0101F30F01","9BC5379C38D23EC3BF111B89C72042731866C0401A33B03863E7E16EFDD157AC","BB29659AD60FA730688A7AF69018D12A3B7DF33713CDF0284AED6C8201979F8D",0x0u,0x0000005Eu,0x00000033u,1,1},
 {"0101F30F01","F9F9DE06A82D16B74ADBF42AA54E13AB0A530187382268BF1102E71C826B26B1","5EED4AC1CF58CE37F7F2EAED94EB54DADDB01E8B66D69B8A0FAEA29A790DF956",0x0u,0x0000005Eu,0x00000021u,1,1},
 {"0101F30F01","33FB29136AC8C42C3474A4DAA1EC58F19665F9077F4FA95634F4F1319F353980","087F3589E9C67ABFA974B6CC92057313D570D0849A75B32410FD89DB65EBC97C",0x0u,0x0000005Eu,0x000000BDu,1,1},
 };
// V23: external BIN support based on source profile metadata, never filename.
struct FPExternalK {const char* id;uint32_t offset;uint8_t mode;};
static const FPExternalK FP_EXTERNAL_K[]={
 {"01002D0F01",0x7FEFu,1},
 {"0100330103",0x3FFF8u,3},
 {"0100330302",0x3FFF8u,3},
 {"01005F0F01",0x7FEFu,2},
 {"0100B80502",0xDFEFu,2},
 {"0100B80D01",0xDFEFu,2},
 {"0100B80F01",0xDFEFu,2},
 {"0100C50D02",0xDFEFu,2},
 {"0100CE0D02",0x7600u,1},
 {"0100CF0F01",0x7FEFu,1},
 {"0100DB0D01",0x7FEFu,2},
 {"0100DF0D02",0x7600u,1},
 {"0100E80F01",0x7600u,1},
 {"0100E80F02",0x7600u,1},
 {"0100FB0101",0x7600u,1},
 {"0101010D02",0x7600u,1},
 {"0101021101",0x7600u,1},
 {"0101050D02",0x7600u,1},
 {"01010E0D01",0x7600u,1},
 {"0101110F01",0xDFEFu,2},
 {"01011A0101",0xB000u,1},
 {"01011A0102",0xB000u,1},
 {"01011A0D01",0xB000u,1},
 {"01011A0D02",0xB000u,1},
 {"01011B0F02",0x7600u,1},
 {"01011E0F01",0x7600u,1},
 {"0101200F01",0x7600u,1},
 {"0101270D01",0x7600u,1},
 {"0101310802",0xB000u,1},
 {"0101340F01",0x7600u,1},
 {"0101340F11",0x7600u,1},
 {"0101350101",0x7600u,1},
 {"0101350501",0x7600u,1},
 {"0101350601",0x7600u,1},
 {"0101350D01",0x7600u,1},
 {"01015B0D01",0xB000u,1},
 {"01015F1101",0x7600u,1},
 {"0101610D01",0x7600u,1},
 {"0101700F01",0x7600u,1},
 {"0101740D02",0xB000u,1},
 {"0101790F02",0xB000u,1},
 {"0101830401",0x3FFF8u,3},
 {"0101850D01",0x7600u,1},
 {"0101870F02",0x0u,1},
 {"0101880D01",0x0u,1},
 {"01018B0F01",0x0u,1},
 {"0101A10F01",0x0u,1},
 {"0101B00D01",0x0u,1},
 {"0101B10F01",0x0u,1},
 {"0101B11100",0x0u,1},
 {"0101B30D01",0x0u,1},
 {"0101BA0D01",0x0u,1},
 {"0101C60D01",0x0u,1},
 {"0101C90F01",0x0u,1},
 {"0101C90F11",0x0u,1},
 {"0101CA0F01",0x0u,1},
 {"0101CB1101",0x0u,1},
 {"0101CD1801",0x0u,1},
 {"0101DA0F01",0x0u,1},
 {"0101EF1801",0x0u,1},
 {"0101F30F01",0x0u,1},
 {"0101F30F11",0x0u,1},
 {"0102040F01",0x0u,1},
 {"01020E1801",0x0u,1},
 {"0102130101",0x0u,1},
 {"0102130501",0x0u,1},
 {"0102130D01",0x0u,1},
 {"0102141801",0x0u,1},
 {"0102320F01",0x0u,1},
 {"0102360101",0x0u,1},
 {"0102360D01",0x0u,1},
 {"0102360F01",0x0u,1},
 {"0102360F11",0x0u,1},
 {"0102570501",0x0u,1},
 {"0102570601",0x0u,1},
 {"0102580D01",0x0u,1},
 {"0102671101",0x0u,1},
 {"0102681101",0x0u,1},
 {"01029B1F01",0x0u,1},
 {"01029E1801",0x0u,1},
 {"01029F1801",0x0u,1},
 {"0102A00D01",0x0u,1},
 {"0102A22101",0x0u,1},
 {"0102AD1801",0x0u,1},
 {"0102B50D01",0x0u,1},
 {"0102B70D02",0x0u,1},
 {"0102B90D01",0x0u,1},
 {"0102CA0101",0x0u,1},
 {"0102CA0501",0x0u,1},
 {"0102CA0D01",0x0u,1},
 {"0102D71F01",0x0u,1},
 {"0102DE0501",0x0u,1},
 {"0102E40F01",0x0u,1},
 {"0102E70F01",0x0u,1},
 {"01030E0D01",0x0u,1},
 {"0103130F01",0x0u,1},
 {"0103130F11",0x0u,1},
 {"0103141101",0x0u,1},
 {"0103250F01",0x0u,1},
 {"0103261801",0x0u,1},
 {"0103261811",0x0u,1},
 {"01033E0D01",0x0u,1},
 {"01034C0D01",0x0u,1},
 {"01034C0D11",0x0u,1},
 {"01034F1801",0x0u,1},
 {"0103591101",0x0u,1},
 {"01038D1101",0x0u,1},
 {"0103920F01",0x0u,1},
 {"0103931801",0x0u,1},
 {"01039A1F01",0x0u,1},
 {"0103EB0D01",0x0u,1},
 {"0103ED1101",0x0u,1},
 {"0103F90D01",0x0u,1},
 {"0104070501",0x0u,1},
 {"0104070D01",0x0u,1},
 {"0104070F01",0x0u,1},
 {"0104071F01",0x0u,1},
 {"01040F0D01",0x0u,1},
 {"0104110D01",0x0u,1},
 {"0104110F01",0x0u,1},
 {"0104110F11",0x0u,1},
 {"01041A1F01",0x0u,1},
 {"01041F0D01",0x0u,1},
 {"0104220D01",0x0u,1},
 {"0104281801",0x0u,1},
 {"0104290F01",0x0u,1},
 {"0104421F01",0x0u,1},
 {"0104431801",0x0u,1},
 {"0104530F01",0x0u,1},
 {"0104540D01",0x0u,1},
 {"01045B1801",0x0u,1},
 {"01047B0D01",0x0u,1},
 {"01047E0D01",0x0u,1},
 {"0104881101",0x0u,1},
 {"0104960F11",0x0u,1},
 {"0104971801",0x0u,1},
 {"0104AF0F01",0x0u,1},
 {"0104AF0F11",0x0u,1},
 {"0104C60D01",0x0u,1},
};
struct FPExternalSh {const char* id;uint8_t mode;uint32_t offset,id1,id2;const char* prefixSha;const char* contextHex;};
static const FPExternalSh FP_EXTERNAL_SH[]={
 {"0101230F01",4,0x1AFE0u,0x578u,0x1AFECu,"1CDC67BA839E26BAF1D7AEFD481DBE45E665649386D045FDBCA35BF329525BDE","1314151517001600D0079370EE0B71990F01EEFF"},
 {"0101690F01",4,0x1AFE8u,0x578u,0x1AFF4u,"677B2F3E6E20DEB2FBC7A58BCF19372ACC5F5D160AD27ED12132B3001BC56DE3","1515170016000000D007493EC91A17D90F01EEFF"},
 {"0101730F01",4,0x1AFE0u,0x578u,0x1AFECu,"7C19B51C90C96225F785D4C505E59B587D5FD8BC51BC2D8BA97AA1610EEA90ED","1314151517001600D0070098E76E330F0F01EEFF"},
 {"0101AE0F01",4,0x1AFE8u,0x578u,0x1AFF4u,"6DB059A2D9276174DDC10E770017D0835C5FB3FADD9D17817E1EB5C157C049B4","1515170016000000D0070310070040580F01EEFF"},
 {"0101BE0F01",4,0x1AFE0u,0x578u,0x1AFECu,"6FE7C0016C0B229442A398E22D93E30B54E295160D3C93FA4E47713D0D3D0E43","1314151517001600D0070012010129420F01EEFF"},
 {"0101C40F01",4,0x1B610u,0x788u,0x1B61Cu,"ED0DE4809B4AAEF52CA43F1B8554EA71B4ED23E64C2E3272B2CE5AD434FADD3B","1402100216000000D007F3BC9D72DD000F01EE00"},
 {"0101C50F01",4,0x1B610u,0x788u,0x1B61Cu,"9C381C30A85EB1739CE52B04E847A7CC75C482723EACFFB08EA1AEEEBC838CB2","1402100216000000D007C99DB2B514950F01EE00"},
 {"0101D30F01",4,0x1B648u,0x788u,0x1B654u,"22911862B776DD00B1D6E461EDC7D36FD8B5539D2483D2CBA1EF495FFC943197","1402100216000000D0079B993128FF220F01EE00"},
 {"0101D40F01",4,0x1B648u,0x788u,0x1B654u,"F8E93FA9428356EDA4C0E50BB6124450083F85F4B39D5651DE40F8DA48263BD4","1402100216000000D0079BB0932563C80F01EE00"},
 {"0101E20F01",4,0x1B610u,0x788u,0x1B61Cu,"B89700A83F4067B4D6FEC0FAF1FC563E581912F2E69EFCC4B9A812D3A3071610","1402100216000000D0079BB0932563C80F01EE00"},
 {"0102410F01",4,0x1B8D8u,0x788u,0x1B8E4u,"728B2D46F81A696E8CBE9CB355EC8A4401E8D44FF57673BDB7360136FF407A60","1700140210021600D007477AC18FB3650F01EE00"},
 {"0102420F01",4,0x1B8D8u,0x788u,0x1B8E4u,"478657756581FBE132FB1E97524006E86BCFB076AE34C4E993EACACC3A9A01A8","1700140210021600D00762E6140317DA0F01EE00"},
 {"0102450F01",4,0x1B678u,0x788u,0x1B684u,"342C6051862F5C4FF23064EC58DA3E6B07D7F15B3BD796275A736AA17FF12C2F","1402100216000000D0070D53A59FE7310F01EE00"},
 {"0102460F01",4,0x1B678u,0x788u,0x1B684u,"C7197550988DAFC175F7F1D29B7F9DB7413630AC30FEA93D436EEEB4BCA086F0","1402100216000000D0072C709BF197450F01EE00"},
 {"0102C70F01",4,0x1C33Cu,0x788u,0x1C354u,"09C9A64B0EFEBE6B51CD049376A030D102A0D010E4DB6869DD572442D459BC70","1314151517000000D0079600E204C409084C0100"},
 {"0102E20F01",4,0x1B8FCu,0x788u,0x1B908u,"6D039437CFF32693E4F8756596277F62753F2A6C50C221D2D2300FC25D9C5DF4","1700140210021600D0072E52F2C8BB2D0F01EE00"},
 {"0102E30F01",4,0x1B8FCu,0x788u,0x1B908u,"073BD2B366192B61EFCEEB87AEADB1762E5BBA6BC89EFA5F3CABD6316DD67FA6","1700140210021600D0074CB2197D705A0F01EE00"},
 {"0103060F01",4,0x1BF70u,0x788u,0x1BF88u,"EDFB394305E3E30EDF577068EEBC651B472413119BBF6A54ABF45772E4DF37AE","1515170016000000D0079600E204C409084C0100"},
 {"0103080F01",4,0x1BF70u,0x788u,0x1BF88u,"33D50402D500BB8BF9FBBE1CE72F8FBC2C13628E0675A9506265BBA0878ED05D","1515170016000000D0079600E204C409084C0100"},
 {"0103090F01",4,0x1BF70u,0x788u,0x1BF88u,"40A03FC0C269B9376EA23699C0D81A1F4FEB0A53FDCDC6C14E1EB92B4D40676C","1515170016000000D0079600E204C409084C0100"},
 {"0103470F01",4,0x1C354u,0x788u,0x1C36Cu,"E72C931C0223CA6891FFF98884D22BEAAC5F329B2C72E506ECDBA8D30F902EBA","1314151517000000D0079600E204C409084C0100"},
 {"0103790F01",5,0x3BF1Cu,0x800u,0x3BF34u,"8A74B435224B686103A6D15182424CC8425B685E7C973F8304253C220191539E","E500E10016000000D0077D0012042408B2140100"},
 {"0103790F03",5,0x3BF1Cu,0x800u,0x3BF34u,"13D868FE58B3372336987DAB6EA5C18802568FA5260EFB18B2E4026B6FCEBE7E","E500E10016000000D0077D0012042408B2140100"},
 {"01037A0F01",5,0x3BF1Cu,0x800u,0x3BF34u,"BCF67AD1BADEAD3BD81DBDC30667C479FA6E7120B31ACC5D6915EA4257121A73","E500E10016000000D0077D0012042408B2140100"},
 {"01037A0F02",5,0x3BF1Cu,0x800u,0x3BF34u,"BCF67AD1BADEAD3BD81DBDC30667C479FA6E7120B31ACC5D6915EA4257121A73","E500E10016000000D0077D0012042408B2140100"},
 {"01037A0F03",5,0x3BF1Cu,0x800u,0x3BF34u,"D4C5158ADAF9805B78126DE34959FDDDC2944C2C5831AB61B719C01293BDC836","E500E10016000000D0077D0012042408B2140100"},
 {"01037B0F01",4,0x1C450u,0x788u,0x1C468u,"F836640F8B3B040D43F0EE60FD4BABF19AB42A2239C3D22F98DCE2C7812D3B4A","1314151517000000D0079600E204C409084C0100"},
 {"01037C0D01",4,0x1C450u,0x788u,0x1C468u,"4939FDA948F5E560764A32E06D96D3D03FEF01111979500FAFA17DE2E3694EDA","1314151517000000D0079600E204C409084C0100"},
 {"0104030F01",6,0x40B38u,0x800u,0x40B58u,"76D0A8DB0FCCDAD228E58E50990F501DB453EAB37F51CA35E69BF5C6D8C70515","131415151700FA7D140210021700D00764327D00"},
 {"0104040F01",6,0x40B38u,0x800u,0x40B58u,"90899895EE3CEDAC4590794DC5FDDE590B9685E1212B87B1FBAA9C234B947E32","131415151700FA7D140210021700D00764327D00"},
 {"0104040F01",6,0x40B38u,0x800u,0x40B58u,"90899895EE3CEDAC4590794DC5FDDE590B9685E1212B87B1FBAA9C234B947E32","131415151700FA7D1402A8F86B49D00764327D00"},
 {"01046B0F01",5,0x3DA60u,0x800u,0x3DA7Cu,"0A7D30A28EB72E9E19AA2685738381B4D96C65F2D8181E93C03914C34E6DF82D","E500E10016000000D00764327D00120424080000"},
 {"01048D0F11",6,0x40DE0u,0x800u,0x40E00u,"D1809B47A6CC41D6B93D98F70D05DDF9958AF0B029B1B5383EBA809261B90EFD","131415151700FA7D140210021700D00764327D00"},
 {"0104D80F01",5,0x3DAD4u,0x800u,0x3DAF0u,"23E93D10A533DA7599295480B4D34DD737E5D97DB363263C2B6FA70CD079FD37","E500E10016000000D00764327D00120424080000"},
 {"0104D90F01",5,0x3DAD4u,0x800u,0x3DAF0u,"74D3D4E6C9544BDC514B261B527AE149E2CE7C8FC1055D5626C15B4428DF484D","E500E10016000000D00764327D00120424080000"},
 {"0105020F01",6,0x40DE0u,0x800u,0x40E00u,"5FE492709F41F6B8E482DF80D85E94C9DF8B3B1DE46E46646790859729480089","131415151700FA7D140210021700D00764327D00"},
};
// Lifetime is one synchronous preflight/write operation. No async writer uses this slot.
static char fpExternalRawSha[65],fpExternalProgramSha[65];
static FPChecksumPatch fpExternalPatch{};
static bool fpExternalHashPrefix(File& f,uint32_t length,String& sha) {
 uint8_t data[512],digest[32];FPSha256 ctx;fpShaInit(&ctx);
 bool ok=fpShaStart(&ctx)==0;
 if(!f.seek(0))ok=false;
 for(uint32_t at=0;ok&&at<length;){size_t n=length-at;if(n>sizeof(data))n=sizeof(data);ok=f.read(data,n)==n;if(!ok)break;
 ok=fpShaUpdate(&ctx,data,n)==0;
 at+=n;fpBackgroundCooperate();}
 if(ok){
 ok=fpShaFinish(&ctx,digest)==0;
 }fpShaFree(&ctx);if(ok)sha=encodeHex(digest,32);return ok;
}
static bool fpExternalKOffset(const FPProfile& p,uint32_t& off){
 for(const auto& v:FP_EXTERNAL_K)if(v.mode==p.mode&&!strcmp(v.id,p.id)){off=v.offset;return off<p.size&&p.idOffset>=0&&!(off>=uint32_t(p.idOffset)&&off<uint32_t(p.idOffset)+5);}
 return false;
}
static const FPChecksumPatch* fpMakeExternalPatch(File& f,const FPProfile& p,const String& sha,uint32_t off,uint32_t sum){
 const unsigned w=p.mode>=4?4:1;uint8_t data[4];
 if(!sum||sha.length()!=64||off%w||uint64_t(off)+w>p.size||(w==4&&off<p.base)||!f.seek(off)||f.read(data,w)!=w)return nullptr;
 uint32_t old=0;for(unsigned j=0;j<w;j++)old|=uint32_t(data[j])<<(8*j);
 const uint32_t value=w==1?uint32_t(uint8_t(old-sum)):old-sum;
 memcpy(fpExternalRawSha,sha.c_str(),65);fpExternalProgramSha[0]=0;
 fpExternalPatch={p.id,fpExternalRawSha,fpExternalProgramSha,off,old,value,uint8_t(w),p.mode};
 return &fpExternalPatch;
}
static const FPChecksumPatch* fpFindPatch(const FPProfile& p,const String& rawSha,uint8_t mode) {
 for(const auto& a:FP_CHECKSUM_PATCHES)
  if(a.mode==mode&&!strcmp(a.targetId,p.id)&&rawSha.equalsIgnoreCase(a.rawSha))return &a;
 return nullptr;
}
// Read original file and overlay only the authorized checksum slot. Check each original
// byte in an overlapping read, including reads used for FF skip and frame construction.
static bool fpImageRead(File& f,uint32_t at,uint8_t* data,size_t n,const FPChecksumPatch* patch) {
 if(!f.seek(at)||f.read(data,n)!=n)return false;
 if(!patch)return true;
 if(patch->width!=1&&patch->width!=4)return false;
 for(unsigned j=0;j<patch->width;j++) {
  uint32_t pos=patch->offset+j;
  if(pos>=at&&uint64_t(pos)-at<n) {
   size_t i=pos-at;
   if(data[i]!=uint8_t(patch->before>>(8*j)))return false;
   data[i]=uint8_t(patch->after>>(8*j));
  }
 }
 return true;
}
static bool fpVerifyPatchedImage(File& f,const FPProfile& p,const FPChecksumPatch* patch,unsigned& blocks) {
 if(!patch||patch->mode!=p.mode||strcmp(patch->targetId,p.id)||
    patch->width!=(p.mode>=4?4:1)||patch->offset%patch->width||
    uint64_t(patch->offset)+patch->width>p.size||
    (p.mode>=4&&patch->offset<p.base))return false;
 unsigned block=p.mode==2?64:128;uint8_t d[128],digest[32];uint8_t s8=0;uint32_t s32=0;
 blocks=0;FPSha256 ctx;fpShaInit(&ctx);
 bool ok=fpShaStart(&ctx)==0;
 for(uint32_t i=0;ok&&i<p.size;i+=block) {
  ok=fpImageRead(f,i,d,block,patch);if(!ok)break;
  ok=fpShaUpdate(&ctx,d,block)==0;
  for(unsigned j=0;j<block;j++)s8+=d[j];
  for(unsigned j=0;j<block;j+=4)s32+=uint32_t(d[j])|(uint32_t(d[j+1])<<8)|(uint32_t(d[j+2])<<16)|(uint32_t(d[j+3])<<24);
  if(p.mode<4&&(i==0||p.mode!=1||!fp68AllFF(d,block)))++blocks;
  fpBackgroundCooperate();
 }
 if(ok){
  ok=fpShaFinish(&ctx,digest)==0;
 }
 fpShaFree(&ctx);
 if(!ok||(p.mode>=4?s32!=0:s8!=0))return false;
 const String calculated=encodeHex(digest,32);
 if(patch==&fpExternalPatch&&fpExternalProgramSha[0]==0){
  if(calculated.length()!=64) { return false; }
  memcpy(fpExternalProgramSha,calculated.c_str(),65);
 }else if(!calculated.equalsIgnoreCase(patch->correctedSha))return false;
 Serial.printf("[AUTO CHECKSUM%u] target=%s offset=0x%lX old=%08lX new=%08lX VERIFIED; original BIN unchanged\n",unsigned(patch->width)*8,p.id,(unsigned long)patch->offset,(unsigned long)patch->before,(unsigned long)patch->after);
 Serial.println("[PROGRAM SHA256] "+String(patch->correctedSha));return true;
}
static size_t fp68Frame(uint32_t addr,uint32_t next,const uint8_t* data,unsigned block,uint8_t* out){
 if(!data||!out||(block!=64&&block!=128)||addr%16||next%16||addr/16>65535||next/16>65535||(next&&next<=addr))return 0;
 unsigned n=block+11;out[0]=0x7E;out[1]=n;out[2]=1;out[3]=6;out[4]=uint8_t(addr/16>>8);out[5]=uint8_t(addr/16);
 memcpy(out+6,data,block);out[block+6]=uint8_t(next/16>>8);out[block+7]=uint8_t(next/16);
 unsigned sum=0;for(unsigned i=4;i<block+8;i++)sum+=out[i];
 out[block+8]=uint8_t(0u-((sum+255)/256));out[block+9]=uint8_t(0u-sum);out[block+10]=uint8_t(0u-fp68Sum(out,n-1));return n;
}
// ACK only at offset zero or TX length as in R68; supports distorted echo of same length.
// Never scan arbitrary data for a programming ACK; rejects ambiguous/trailing frames.
static bool fp68Ack(const uint8_t* tx,size_t tn,const uint8_t* rx,size_t rn,FP68Rule rule) {
 if(!tx||!rx||tn<4||rn<4) return false;
 unsigned hits=0;size_t off=0,len=0;
 for(size_t j=0;j+4<=rn;j++) {
  if(j!=0&&j!=tn)continue;
  size_t k=rx[j+1];
  if(rx[j]!=uint8_t(tx[0]-0x70)||k<4||k>rn-j||fp68Sum(rx+j,k))continue;
  ++hits;off=j;len=k;
 }
 if(hits!=1||off+len!=rn)return false;
 const uint8_t* p=rx+off;
 if(rule==FP68Rule::Envelope)return len==4||(len>=5&&p[3]!=0xFA); // source behavior; not independent ECU verification
 if(rule==FP68Rule::Zero)return len==5&&p[3]==0;
 if(rule==FP68Rule::Final)return len==5&&p[2]==tx[3]&&p[3]==15;
 return len==5&&p[2]==6&&(p[3]==0||p[3]==2);
}
static void fp68Progress(const char* title,unsigned percent,const char* status) {
 JsonDocument d;d["type"]="progress";d["title"]=title;d["percent"]=percent;d["status"]=status;sendJson(d);
}
static bool fp68Pause(unsigned ms) {
 uint32_t start=millis();while(millis()-start<ms){if(KLineSerial.available())return false;delay(1);}return true;
}
// R43: bounded receive-only extension for Keihin OTHER write frames. No second TX.
static uint32_t fpR43LastAckMs=0,fpR43MaxAckMs=0;
static unsigned fpR43LateAckCount=0;
static const char* fpR43RxClass(const uint8_t* tx,size_t tn,const uint8_t* rx,size_t rn){
 if(!rn)return "no_rx";
 if(rn==tn && !memcmp(tx,rx,tn))return "echo_only";
 return "unexpected_or_incomplete";
}
static bool fp68Exchange(const uint8_t* tx,size_t tn,unsigned wait,FP68Rule rule,bool observeLateWrite=false) {
 if(tn<4||tn>139||tx[1]!=tn||fp68Sum(tx,tn)||KLineSerial.available()){
  Serial.println("[R43 ACK] invalid TX or RX pending; no TX");return false;
 }
 Serial.println("[R68 TX] "+encodeHex(tx,tn));
 if(fpLedKlineWrite(tx,tn)!=tn){Serial.println("[R43 ACK] short TX; no retry");return false;}
 KLineSerial.flush();
 uint8_t rx[512];size_t n=0;uint32_t start=millis(),last=start;
 const bool extended=observeLateWrite && rule==FP68Rule::Write && wait==0;
 const uint32_t budget=extended?2000u:uint32_t(wait)+700u;
 while(uint32_t(millis()-start)<budget){
  while(KLineSerial.available()&&uint32_t(millis()-start)<budget){
   if(n==sizeof(rx)){Serial.println("[R43 ACK] RX overflow; no retry");return false;}
   int c=fpLedKlineRead();if(c>=0){rx[n++]=uint8_t(c);last=millis();}
  }
  if(n&&uint32_t(millis()-last)>=20&&uint32_t(millis()-start)>=wait&&fp68Ack(tx,tn,rx,n,rule)){
   if(extended){
    fpR43LastAckMs=uint32_t(last-start); // last byte arrival after UART flush, not exact ECU write duration
    if(fpR43LastAckMs>fpR43MaxAckMs)fpR43MaxAckMs=fpR43LastAckMs;
    if(uint32_t(millis()-start)>=700u){++fpR43LateAckCount;Serial.printf("[R43 LATE ACK] elapsed=%lu ms rx=%u; no retransmit\n",(unsigned long)(millis()-start),unsigned(n));}
   }
   Serial.println("[R68 RX OK] "+encodeHex(rx,n));return true;
  }
  delay(1);
 }
 Serial.printf("[R43 ACK TIMEOUT] elapsed=%lu ms tx=%u rx=%u class=%s; no retransmit\n",(unsigned long)(millis()-start),unsigned(tn),unsigned(n),fpR43RxClass(tx,tn,rx,n));
 Serial.println("[R68 RX FAIL] "+encodeHex(rx,n));return false;
}
// SHA-256 streaming uses the local V26 implementation.
// V24: inspect identity conflicts without changing programming authorization.
// A candidate at its documented offset is evidence, not proof of compatibility.
static void fpReportKeihinIdentity(File& f,const FPProfile& target,const String& observed,const String& sha){
 uint8_t d[16];unsigned hits=0;
 Serial.printf("[BIN ID CHECK] target=%s part=%s size=%lu expectedOffset=0x%lX observed=%s\n",target.id,target.part,(unsigned long)target.size,(unsigned long)target.idOffset,observed.c_str());
 Serial.println("[BIN RAW SHA256] "+sha);
 if(f.seek(0)&&f.read(d,sizeof(d))==sizeof(d))Serial.println("[BIN HEADER16] "+encodeHex(d,sizeof(d)));
 for(const auto& p:FP_PROFILES){
  if(!p.mode||p.mode>=4||p.size!=target.size||p.idOffset<0||uint64_t(p.idOffset)+5>p.size)continue;
  if(!f.seek(p.idOffset)||f.read(d,5)!=5)continue;
  if(!encodeHex(d,5).equalsIgnoreCase(p.id))continue;
  ++hits;
  Serial.printf("[BIN ID CANDIDATE] id=%s part=%s mcu=%s offset=0x%lX targetMatch=%u\n",p.id,p.part,p.mcu,(unsigned long)p.idOffset,unsigned(!strcmp(p.id,target.id)));
  fpBackgroundCooperate();
 }
 Serial.printf("[BIN ID CHECK] candidates=%u; no compatibility inferred, no erase\n",hits);
}
// Explicit WRITE still required; no write on upload. BENCH ONLY: cross-ROM hardware compatibility not verified.
#ifndef FP_K56_MULTIROM_BENCH
#define FP_K56_MULTIROM_BENCH 0 // legacy experimental override retired
#endif
#if FP_K56_MULTIROM_BENCH
#error "R42: use verified MultiROM pair registry, not legacy K56 override"
#endif
// R35: explicit Keihin R8C 150cc bench group, not a verified OEM family.
// Keep an explicit allowlist; matching layout is not proof of hardware compatibility.
static bool fpK56BenchMember(const FPProfile& p) {
 struct Entry {const char* id; int32_t offset;};
 static const Entry allowed[]={
  {"0101C90F01",0x31BA},{"0101C90F11",0x31BA}, // Sonic K56-N01
  {"0101B10F01",0x2E4E},{"0101B11100",0x2E4E}, // CBR K45-N01/N11
  {"0103130F01",0x35FF},                       // CB150R K15-601
  {"0101CA0F01",0x31BA},{"0103920F01",0x35FF}, // Supra GTR K56-N11/NJ1
  {"0101CB1101",0x31BA},{"0103591101",0x35FF}, // Winner K56-V01/V51
  {"0101CD1801",0x31BA},{"0103931801",0x35FF}  // RS150R K56-M01/M91
 };
 if(p.mode!=1 || strcmp(p.vendor,"Keihin") || strcmp(p.mcu,"R8C") ||
    p.size!=65536u || p.base!=0x8000u || !fpLayout(p))return false;
 for(const auto& a:allowed)if(!strcmp(p.id,a.id)&&p.idOffset==a.offset)return true;
 return false;
}
static bool fpK56Pair(const FPProfile& target,const FPProfile& image) {
 return fpK56BenchMember(target)&&fpK56BenchMember(image)&&strcmp(target.id,image.id)!=0;
}
// Search every known 64KB Keihin profile at its OWN offset, including profiles
// outside the allowlist, so a competing identity never silently passes.
static const FPProfile* fpK56BenchImage(File& f,const FPProfile& target,String& err) {
 if(!fpK56BenchMember(target)){err="K56 bench: target not in explicit R35 allowlist; no erase";return nullptr;}
 const FPProfile* found=nullptr;
 uint8_t d[5];
 for(const auto& p:FP_PROFILES){
  if(p.size!=target.size||p.mode<1||p.mode>3||p.idOffset<0||uint64_t(p.idOffset)+5>p.size)continue;
  if(!f.seek(p.idOffset)||f.read(d,sizeof(d))!=sizeof(d)){
   err="K56 bench: identity scan read failed; no erase";return nullptr;
  }
  if(!encodeHex(d,sizeof(d)).equalsIgnoreCase(p.id))continue;
  if(found && strcmp(found->id,p.id)!=0){err="K56 bench: multiple embedded identities; no erase";return nullptr;}
  found=&p;
 }
 if(!found){err="K56 bench: no known embedded identity; no erase";return nullptr;}
 if(!fpK56Pair(target,*found)){err="K56 bench: image not in cross-variant allowlist (use normal WRITE for exact ID); no erase";return nullptr;}
 return found;
}
static bool fp68Plan(File& f,const FPProfile& p,unsigned& count,String& sha,String& err,String& imageId,String& identityMode,const FPChecksumPatch*& patch){
 patch=nullptr;count=0;sha="";imageId="";identityMode="";if(!fpLayout(p)||!f||f.size()!=p.size||!f.seek(0)){err="Unsupported ECU profile or BIN size mismatch";return false;}
 unsigned block=p.mode==2?64:128;
 FPSha256 ctx;fpShaInit(&ctx);
 bool ok=fpShaStart(&ctx)==0;
 uint8_t d[128],digest[32],sum=0;bool nonzero=false,nonff=false;
 for(uint32_t i=0;ok&&i<p.size;i+=block){
  ok=f.read(d,block)==block;if(!ok)break;
  ok=fpShaUpdate(&ctx,d,block)==0;
  if(i==0||p.mode!=1||!fp68AllFF(d,block))++count;
  sum+=fp68Sum(d,block);for(unsigned j=0;j<block;j++){nonzero|=d[j]!=0;nonff|=d[j]!=255;}fpBackgroundCooperate();
 }
 if(ok){
  ok=fpShaFinish(&ctx,digest)==0;
 }
 fpShaFree(&ctx);
 if(!ok){err="SHA256/file read failed";return false;}sha=encodeHex(digest,sizeof(digest));
 if(!nonzero||!nonff||!count){err="Keihin image uniform";return false;}
 // Read identity before considering an external checksum correction.
 if(p.idOffset>=0 && uint64_t(p.idOffset)+5<=p.size && f.seek(p.idOffset) && f.read(d,5)==5) imageId=encodeHex(d,5);
 // Do not change the embedded ID or correct a cross-variant checksum.
 if(FP_K56_MULTIROM_BENCH && fpK56BenchMember(p) && !imageId.equalsIgnoreCase(p.id) && !fpCatalog(p,sha)) {
  const FPProfile* imageProfile=fpK56BenchImage(f,p,err);
  if(!imageProfile){fpReportKeihinIdentity(f,p,imageId,sha);return false;}
  imageId=imageProfile->id;
  if(sum!=0){err="K56 bench: cross-variant BIN must already pass checksum8; no erase";return false;}
  // Require a known source-variant hash (including a previously corrected image).
  // Catalog association is not proof of cross-variant hardware compatibility.
  bool recognized=false;
  for(const auto& r:FP_REFS) if(sha.equalsIgnoreCase(r.sha)){
   if(strcmp(r.id,imageProfile->id)){err="K56 bench: conflicting reference identity; no erase";return false;}
   recognized=true;
  }
  for(const auto& a:FP_APP_MAP_ALIASES) if(sha.equalsIgnoreCase(a.sha)){
   if(strcmp(a.targetId,imageProfile->id)||strcmp(a.imageId,imageProfile->id)||a.mode!=1){
    err="K56 bench: conflicting catalog identity; no erase";return false;
   }
   recognized=true;
  }
  for(const auto& a:FP_CHECKSUM_PATCHES) if(sha.equalsIgnoreCase(a.correctedSha)){
   if(strcmp(a.targetId,imageProfile->id)||a.mode!=1){err="K56 bench: conflicting corrected image identity; no erase";return false;}
   recognized=true;
  }
  if(!recognized){err="K56 bench: image hash not in source variant registry; no erase";return false;}
  identityMode="keihin150_bench_override";
  Serial.printf("[K56 BENCH OVERRIDE] target=%s image=%s targetOffset=0x%lX imageOffset=0x%lX checksum8=OK; compatibility NOT VERIFIED\n",p.id,imageProfile->id,(unsigned long)p.idOffset,(unsigned long)imageProfile->idOffset);
  return true;
 }
 if(sum!=0){
  patch=fpFindPatch(p,sha,p.mode);
  if(!patch){
   uint32_t off=0;
   if(fpCatalog(p,sha)||!imageId.equalsIgnoreCase(p.id)||!fpExternalKOffset(p,off)){
    fpReportKeihinIdentity(f,p,imageId,sha);
    err="Keihin external checksum: exact ECM ID and known checksum offset required; target="+String(p.id)+" image="+imageId;return false;
   }
   patch=fpMakeExternalPatch(f,p,sha,off,sum);
  }else if(!fpCatalog(p,sha)){err="Catalog checksum identity mismatch";return false;}
  if(!patch||!fpVerifyPatchedImage(f,p,patch,count)||!count){err="Keihin checksum8 correction verification failed; no erase";return false;}
 }
 // Keep stock references and exact APK aliases unchanged.
 if(const auto* a=fpCatalog(p,sha)){
  if(!fpCatalogMode(p,a->mode)||!imageId.equalsIgnoreCase(a->imageId)){err="APK catalog profile mismatch";return false;}
  identityMode="apk_catalog_alias";
  // No offset means no independently known embedded ID; require original ID on reconnect.
  if(!fpProfile(imageId))imageId="";
  Serial.printf("[BIN CUSTOM APK] target=%s imageId=%s SHA256=%s; catalog match, hardware compatibility NOT proven\n",p.id,imageId.c_str(),sha.c_str());return true;
 }
 for(const auto& r:FP_REFS){if(sha.equalsIgnoreCase(r.sha)){if(strcmp(r.id,p.id)==0){imageId=p.id;identityMode="reference_sha256";return true;}err="Reference BIN belongs to a different ECU";return false;}}
 if(!imageId.equalsIgnoreCase(p.id)){fpReportKeihinIdentity(f,p,imageId,sha);err="BIN identity not confirmed for live ECU; target="+String(p.id)+" image="+imageId;return false;}
 identityMode=patch==&fpExternalPatch?"external_embedded_id_checksum8":"embedded_id";
 if(patch==&fpExternalPatch)Serial.println("[BIN EXTERNAL] exact embedded ECM ID; checksum8 corrected");
 return true;
}
static bool fp68Run(File& f,const FPProfile& p,unsigned count,unsigned& writes,unsigned& bytes,bool& erasePossible,String& err,const FPChecksumPatch* patch){
 if(!f || !fpLayout(p) || !fpR41SizeMatches(f.size(),p.size,0)){writes=bytes=0;erasePossible=false;err=fpR41CapacityError(f?f.size():0,p.size,0);return false;}
 if(r68WriteLatched){err="Programming attempt latched; inspect ECU before reboot/retry";return false;}
 r68WriteLatched=true;writes=0;bytes=0;erasePossible=false;
 fpR43LastAckMs=fpR43MaxAckMs=0;fpR43LateAckCount=0;
 if(fpR39Session())Serial.println("[R43 RECOVERY INIT] existing Keihin preparation; dedicated recovery handshake NOT verified");
 fp68Progress("Prepare",0,"Starting programming session");
 for(unsigned i=0;i<sizeof(FP68_PREP)/sizeof(FP68_PREP[0]);i++){
  const auto& s=FP68_PREP[i];if(i>=3)erasePossible=true;
  if(!fp68Exchange(s.tx,s.len,s.wait,s.rule)||(s.after&&!fp68Pause(s.after))){err="Prepare/erase ACK failed at step "+String(i+1);return false;}
 }
 const uint8_t poll[]={0x7E,5,1,7,0x75};
 uint8_t data[128],probe[128],frame[139];unsigned prev=0;unsigned block=p.mode==2?64:128;
 fp68Progress("Write",0,"Erase ACK received");
 for(uint32_t i=0;i<p.size;){
  if(!fpImageRead(f,i,data,block,patch)){err="File read failure or checksum overlay mismatch";return false;}
  uint32_t next=i+block;
  while(p.mode==1&&next<p.size){if(!fpImageRead(f,next,probe,block,patch)){err="Lookahead failed";return false;}if(!fp68AllFF(probe,block))break;next+=block;}
  size_t n=fp68Frame(p.base+i,next==p.size?0:p.base+next,data,block,frame);
  if(!n||!fp68Exchange(frame,n,0,FP68Rule::Write,p.mode==1)){
   Serial.printf("[R43 WRITE FAIL] offset=0x%lX addr=0x%lX ackedBlocks=%u ackedBytes=%u maxAckMs=%lu lateAck=%u\n",(unsigned long)i,(unsigned long)(p.base+i),writes,bytes,(unsigned long)fpR43MaxAckMs,fpR43LateAckCount);
   err="Write ACK failure at offset "+String(i);return false;
  }
  ++writes;bytes+=block;unsigned pct=writes*99/count;
  if(p.mode==2&&((i/block+1)%2==0)&&(!fp68Exchange(poll,sizeof(poll),0,FP68Rule::Envelope)||!fp68Pause(100))){err="H8C poll failed";return false;}
  if(pct!=prev){prev=pct;fp68Progress("Write",pct,"Writing ECU (ACK)");}i=next;
 }
 if(writes!=count){err="Write count mismatch";return false;}
 fp68Progress("Finalize",99,"Waiting for final ECU ACK");
 if(p.mode==2&&(!fp68Exchange(poll,sizeof(poll),0,FP68Rule::Envelope)||!fp68Pause(100))){err="Final H8C poll failed";return false;}
 for(unsigned i=0;i<sizeof(FP68_FINAL)/sizeof(FP68_FINAL[0]);i++){
  const auto& s=FP68_FINAL[i];if(!fp68Exchange(s.tx,s.len,s.wait,s.rule)||(s.after&&!fp68Pause(s.after))){err="Finalize ACK failed at step "+String(i+1);return false;}
 }
 Serial.printf("[R43 ACK SUMMARY] ackedBlocks=%u ackedBytes=%u maxAckMs=%lu lateAck=%u\n",writes,bytes,(unsigned long)fpR43MaxAckMs,fpR43LateAckCount);
 fp68Progress("Finalize",100,"Final ACK received; no readback");return true;
}

// V19: Reuse a working Shindengen diagnostic session before programming.
// A valid different ECU ID is a hard failure; only lack of response permits wakeup.
static bool fpShVerifyLiveId(const String& expected, String& actual) {
 if(expected.length()!=10) return false;
 if(hondaReadEcmId(actual)) {
  if(!actual.equalsIgnoreCase(expected)) {Serial.println("[SH PREFLIGHT] ID MISMATCH; NO ERASE");return false;}
  Serial.println("[SH PREFLIGHT] SESSION REUSED ID="+actual);return true;
 }
 Serial.println("[SH PREFLIGHT] No ID response; one read-only wakeup");
 if(!hondaKlineWakeup()||!hondaReadEcmId(actual)) return false;
 return actual.equalsIgnoreCase(expected);
}
// Shindengen programming: independent source R68 protocol, not Keihin fallback.
struct FPShImage {uint16_t a=0,b=0,c=0;};
static bool fpShRead(File& f,uint32_t at,uint8_t* d,size_t n){return f.seek(at)&&f.read(d,n)==n;}
static bool fpShParams(File& f,const FPProfile& p,FPShImage& im){
 static const uint8_t sig[]={17,18,19,20,21,21,23};
 bool found=false,hit=false,sv=false,rh=false;uint8_t b[512];uint32_t after=0;
 for(uint32_t pos=0;pos<p.size;pos+=480){size_t n=p.size-pos;if(n>512)n=512;if(!fpShRead(f,pos,b,n))return false;
  size_t scan=n>480?480:n;for(size_t i=0;i<scan;i++){
   if(i+5<=n){sv|=!memcmp(b+i,"SV850",5);rh|=!memcmp(b+i,"SH850",5);}
   if(!found&&i+7<=n&&!memcmp(b+i,sig,7)){found=true;after=pos+i+7;}
   if(found&&!hit&&pos+i>=after&&i+10<=n&&b[i+8]==0xEE&&(b[i+9]==0||b[i+9]==255)){
    im.a=uint16_t(b[i])|(uint16_t(b[i+1])<<8);im.b=uint16_t(b[i+2])|(uint16_t(b[i+3])<<8);im.c=uint16_t(b[i+4])|(uint16_t(b[i+5])<<8);hit=true;
   }
  }fpBackgroundCooperate();
 }
 if(!hit)return false;
 if(p.mode==4)return !rh;
 const uint8_t marker[]={165,165,165,165,0};
 return rh&&!sv&&fpShRead(f,0xA000,b,5)&&((memcmp(b,marker,5)==0)==(p.mode==6));
}
static size_t fpShFrame(uint32_t addr,uint32_t next,const uint8_t* data,uint8_t* out){
 size_t n=fp68Frame(addr,next,data,128,out);if(n){out[0]=0x7C;out[2]=2;out[n-1]=uint8_t(0u-fp68Sum(out,n-1));}return n;
}
// Exact same block iterator used for preflight and physical write.
static bool fpShNextBlock(File& f,const FPProfile& p,uint32_t at,uint32_t& next,uint8_t* frame,const FPChecksumPatch* patch) {
 if(!fpLayout(p)||p.mode<4||at<p.base||at>=p.size||at%128) return false;
 uint8_t data[128],probe[128];
 if(!fpImageRead(f,at,data,sizeof(data),patch)) return false;
 next=at+128;
 while(p.mode==4&&next<p.size) {
  if(!fpImageRead(f,next,probe,sizeof(probe),patch)) return false;
  if(!fp68AllFF(probe,sizeof(probe))) break;
  next+=128;
 }
 return fpShFrame(at,next==p.size?0:next,data,frame)==139&&fp68Sum(frame,139)==0;
}
static bool fpShValidateFrames(File& f,const FPProfile& p,unsigned expected,const FPChecksumPatch* patch) {
 uint8_t frame[139];unsigned count=0;
 for(uint32_t at=p.base;at<p.size;) {
  uint32_t next=0;
  if(!fpShNextBlock(f,p,at,next,frame,patch)||next<=at||next>p.size||++count>expected) return false;
  at=next;fpBackgroundCooperate();
 }
 return count==expected&&count>0;
}
static bool fpExternalShMatch(File& f,FPProfile& p,uint32_t& offset,String& imageId) {
 uint8_t marker[5],id[5],ctx[20];const uint8_t rhb[]={0xA5,0xA5,0xA5,0xA5,0};
 if(p.mode==5||p.mode==6){if(!fpShRead(f,0xA000,marker,5))return false;p.mode=memcmp(marker,rhb,5)==0?6:5;}
 p.base=p.mode==6?0xA000:0x10000;if(!fpLayout(p))return false;
 String prefix;if(!fpExternalHashPrefix(f,p.base,prefix))return false;
 for(const auto& ref:FP_EXTERNAL_SH){
  if(ref.mode!=p.mode||strcmp(ref.id,p.id)||!prefix.equalsIgnoreCase(ref.prefixSha))continue;
  if(ref.id1+3>p.base||ref.id2<p.base||uint64_t(ref.id2)+2>p.size||ref.offset<p.base+8||uint64_t(ref.offset)+16>p.size||ref.offset%4)continue;
  if(!fpShRead(f,ref.id1,id,3)||!fpShRead(f,ref.id2,id+3,2))return false;
  imageId=encodeHex(id,5);if(!imageId.equalsIgnoreCase(p.id))continue;
  if(!fpShRead(f,ref.offset-8,ctx,8)||!fpShRead(f,ref.offset+4,ctx+8,12))return false;
  if(!encodeHex(ctx,sizeof(ctx)).equalsIgnoreCase(ref.contextHex))continue;
  offset=ref.offset;return true;
 }
 return false;
}
static bool fpShPlan(File& f,FPProfile& p,unsigned& count,String& sha,String& err,String& imageId,String& identityMode,FPShImage& im,const FPChecksumPatch*& patch){
 patch=nullptr;count=0;sha="";imageId="";identityMode="";
 if(!fpLayout(p)||!f||f.size()!=p.size||!f.seek(0)){err="Shindengen size/layout mismatch";return false;}
 FPSha256 ctx;fpShaInit(&ctx);
 bool ok=fpShaStart(&ctx)==0;
 uint8_t d[128],digest[32];uint32_t sum=0;
 for(uint32_t i=0;ok&&i<p.size;i+=128){ok=f.read(d,128)==128;if(!ok)break;
 ok=fpShaUpdate(&ctx,d,128)==0;
  for(unsigned j=0;j<128;j+=4) {
   sum+=uint32_t(d[j])|(uint32_t(d[j+1])<<8)|(uint32_t(d[j+2])<<16)|(uint32_t(d[j+3])<<24);
  }
  fpBackgroundCooperate();
 }
 if(ok){
 ok=fpShaFinish(&ctx,digest)==0;
 }
 fpShaFree(&ctx);
 if(!ok||!fpShRead(f,p.size-4,d,4)||memcmp(d,"ZZZZ",4)){err="Shindengen image read or trailer invalid";return false;}
 sha=encodeHex(digest,32);const auto* a=fpCatalog(p,sha);uint32_t extOffset=0;
 if(a){if(!fpCatalogMode(p,a->mode)){err="Shindengen catalog mode mismatch";return false;}p.mode=a->mode;p.base=p.mode==6?0xA000:0x10000;}
 else if(!fpExternalShMatch(f,p,extOffset,imageId)){err="Shindengen external BIN: split ID, boot prefix or checksum context not matched; no erase";return false;}
 if(!fpLayout(p)||!fpShParams(f,p,im)){err="Shindengen image signature/profile invalid";return false;}
 if(sum!=0){
  patch=a?fpFindPatch(p,sha,p.mode):fpMakeExternalPatch(f,p,sha,extOffset,sum);unsigned unused=0;
  if(!patch||!fpVerifyPatchedImage(f,p,patch,unused)){err="Shindengen checksum32 correction verification failed; no erase";return false;}
 }
 bool nz=false,nff=false;for(uint32_t i=p.base;i<p.size;i+=128){if(!fpImageRead(f,i,d,128,patch)){err="Program range read failed";return false;}
 for(unsigned j=0;j<128;j++){nz|=d[j]!=0;nff|=d[j]!=255;}if(i==p.base||p.mode!=4||!fp68AllFF(d,128))++count;fpBackgroundCooperate();}
 if(!count||!nz||!nff){err="Empty or uniform programming range";return false;}
 if(!fpShValidateFrames(f,p,count,patch)){err="Shindengen frame/address plan invalid; no erase";return false;}
 identityMode=a?"apk_catalog_shindengen":"external_split_id_reference_prefix";
 if(!a) { Serial.println("[BIN EXTERNAL] Shindengen split ID and reference prefix/context matched"); }
 return true;
}
// R46: recovery from an APK catalog image, not a substituted firmware ROM.
// Catalog bytes are not proof of physical ECU compatibility. Limit the additional
// route to a registered automatic Keihin recovery session and exact embedded ID.
// Manual backup recovery and Shindengen rules remain unchanged.
static bool fpR46CatalogExact(const FPProfile& p,const String& sha){
 if(!fpR39Hex(sha,64))return false;
 bool found=false;
 for(const auto& a:FP_APP_MAP_ALIASES){
  if(!sha.equalsIgnoreCase(a.sha))continue;
  if(strcmp(a.targetId,p.id)||strcmp(a.imageId,p.id)||a.mode!=p.mode)return false;
  found=true;
 }
 for(const auto& r:FP_REFS)if(sha.equalsIgnoreCase(r.sha)&&strcmp(r.id,p.id))return false;
 return found;
}
static bool fpR46CatalogRecovery(const FPProfile& p,const String& sha,const String& imageId,
                                 const FPChecksumPatch* patch,bool automatic,unsigned count){
 if(!automatic||!count||p.mode<1||p.mode>3||!fpR39Eligible(p)||
    !fpR39Hex(sha,64)||!imageId.equalsIgnoreCase(p.id))return false;
 // fp68Plan already checked the complete image, embedded ID and checksum.
 // Accept only the registered checksum overlay, never an arbitrary correction.
 if(patch)return patch==fpFindPatch(p,sha,p.mode)&&fpR46CatalogExact(p,sha);
 if(fpR46CatalogExact(p,sha))return true;
 // A pre-corrected copy must link unambiguously to a registered exact-ID asset.
 const FPChecksumPatch* match=nullptr;
 for(const auto& a:FP_CHECKSUM_PATCHES){
  if(!sha.equalsIgnoreCase(a.correctedSha))continue;
  if(strcmp(a.targetId,p.id)||a.mode!=p.mode||!fpR46CatalogExact(p,String(a.rawSha)))return false;
  if(match&&strcmp(match->rawSha,a.rawSha))return false;
  match=&a;
 }
 if(!match)return false;
 for(const auto& a:FP_APP_MAP_ALIASES)if(sha.equalsIgnoreCase(a.sha)&&
    (strcmp(a.targetId,p.id)||strcmp(a.imageId,p.id)||a.mode!=p.mode))return false;
 for(const auto& r:FP_REFS)if(sha.equalsIgnoreCase(r.sha)&&strcmp(r.id,p.id))return false;
 return true;
}
// R46B: extend the catalog route to Shindengen only when the independent
// split-ID / prefix / checksum-context reference agrees with the registered
// profile. Catalog folder membership alone never establishes an embedded ID.
static bool fpR46BShCatalogExact(const FPProfile& p,const String& sha){
 if(!fpR39Hex(sha,64)||p.mode<4||p.mode>6||!fpR39Eligible(p))return false;
 bool found=false;
 for(const auto& a:FP_APP_MAP_ALIASES){
  if(!sha.equalsIgnoreCase(a.sha))continue;
  if(strcmp(a.targetId,p.id)||(a.imageId[0]&&strcmp(a.imageId,p.id))||a.mode!=p.mode)return false;
  found=true;
 }
 for(const auto& r:FP_REFS)if(sha.equalsIgnoreCase(r.sha)&&strcmp(r.id,p.id))return false;
 return found;
}
static bool fpR46BShCatalogRecovery(File& f,const FPProfile& registered,const FPProfile& planned,
 const String& sha,String& imageId,const FPChecksumPatch* patch,bool automatic,unsigned count){
 if(!automatic||!count||registered.mode<4||registered.mode>6||!fpR39Eligible(registered)||
    !fpR39Hex(sha,64)||!f||f.size()!=registered.size||
    strcmp(registered.id,planned.id)||strcmp(registered.vendor,planned.vendor)||
    strcmp(registered.mcu,planned.mcu)||registered.size!=planned.size||
    registered.mode!=planned.mode||registered.base!=planned.base)return false;
 // The original planner may infer RH850B from the image. Do not let that
 // inference change a registered recovery geometry for this additional route.
 bool catalog=fpR46BShCatalogExact(registered,sha);
 if(patch){
  if(!catalog||patch!=fpFindPatch(registered,sha,registered.mode))return false;
 }else if(!catalog){
  const FPChecksumPatch* match=nullptr;
  for(const auto& a:FP_CHECKSUM_PATCHES){
   if(!sha.equalsIgnoreCase(a.correctedSha))continue;
   if(strcmp(a.targetId,registered.id)||a.mode!=registered.mode||
      !fpR46BShCatalogExact(registered,String(a.rawSha)))return false;
   if(match&&strcmp(match->rawSha,a.rawSha))return false;
   match=&a;
  }
  if(!match)return false;
 }
 // Reject contradictory raw/catalog/corrected hash assignments.
 for(const auto& a:FP_APP_MAP_ALIASES)if(sha.equalsIgnoreCase(a.sha)&&
    (strcmp(a.targetId,registered.id)||(a.imageId[0]&&strcmp(a.imageId,registered.id))||a.mode!=registered.mode))return false;
 for(const auto& r:FP_REFS)if(sha.equalsIgnoreCase(r.sha)&&strcmp(r.id,registered.id))return false;
 for(const auto& a:FP_CHECKSUM_PATCHES)if(sha.equalsIgnoreCase(a.correctedSha)&&
    (strcmp(a.targetId,registered.id)||a.mode!=registered.mode))return false;
 FPProfile proof=registered;uint32_t offset=0;String splitId;
 if(!fpExternalShMatch(f,proof,offset,splitId)||!splitId.equalsIgnoreCase(registered.id)||
    proof.mode!=registered.mode||proof.base!=registered.base||
    (patch&&patch->offset!=offset))return false;
 // fpShPlan already checked trailer, checksum32, signatures, program frames.
 imageId=splitId;
 return true;
}
// Original-backup recovery or exact-ID registered APK catalog recovery (R46).
static bool fpR39RecoveryPlan(File& f,FPProfile& p,FPShImage& im,unsigned& count,String& sha,String& err,String& imageId,String& identityMode,const FPChecksumPatch*& patch){
 if(!fpR39Session() || !fpR39ConfirmedInfo || !fpR39Original.equalsIgnoreCase(p.id) || !fpR39Eligible(p) || !f || f.size()!=p.size){err="Recovery selection or layout invalid; no erase";return false;}
 if(p.mode<=3){
  uint8_t id[5];if(!f.seek(p.idOffset)||f.read(id,5)!=5){err="Recovery original embedded ID read failed; no erase";return false;}
  imageId=encodeHex(id,5);
  if(!imageId.equalsIgnoreCase(p.id)){fpExternalHashPrefix(f,p.size,sha);fpReportKeihinIdentity(f,p,imageId,sha);err="Recovery original embedded ID mismatch; no erase";return false;}
 }
 const FPProfile registered=p; // snapshot before image-driven planner
 bool ok=p.mode>=4?fpShPlan(f,p,count,sha,err,imageId,identityMode,im,patch):fp68Plan(f,p,count,sha,err,imageId,identityMode,patch);
 if(!ok)return false;
 // An already corrected copy is accepted only when the registry links it to the
 // selected original backup digest and the exact selected profile/driver.
 bool backupMatch=sha.equalsIgnoreCase(fpR39BackupSha);
 if(!backupMatch && !patch){
  const FPChecksumPatch* registered=fpFindPatch(p,fpR39BackupSha,p.mode);
  backupMatch=registered && sha.equalsIgnoreCase(registered->correctedSha);
 }
 const bool shCatalogMatch=!backupMatch && p.mode>=4 && fpR46BShCatalogRecovery(f,registered,p,sha,imageId,patch,fpR44AutoSelected,count);
 const bool catalogMatch=!backupMatch && (shCatalogMatch || fpR46CatalogRecovery(p,sha,imageId,patch,fpR44AutoSelected,count));
 if(!backupMatch&&!catalogMatch){err="Recovery BIN not registered for exact profile or original backup; no erase";return false;}
 // Catalog associations must not contradict the manually verified original profile.
 for(const auto& r:FP_REFS)if(sha.equalsIgnoreCase(r.sha)&&strcmp(r.id,p.id)){err="Recovery conflicting reference ID";return false;}
 // A hash may appear under aliases for other targets. Require the selected exact ID,
 // and for Shindengen either an independently matched split ID or a target catalog entry.
 if(p.mode>=4){
  const auto* a=fpCatalog(p,sha);
  if(a){if(a->imageId[0] && strcmp(a->imageId,p.id)){err="Recovery catalog image ID differs";return false;}}
  else if(!imageId.equalsIgnoreCase(p.id)){err="Recovery split ID not verified";return false;}
 }else if(!imageId.equalsIgnoreCase(p.id)){err="Recovery image ID mismatch";return false;}
 if(patch && patch!=fpFindPatch(p,sha,p.mode)){err="Recovery requires valid checksum or registered correction; no erase";return false;}
 if(!fpR39Session()){err="Recovery session changed; no erase";return false;}
 imageId=p.id;
 if(catalogMatch){
  identityMode=shCatalogMatch?"r46b_registered_sh_apk_catalog_recovery":"r46_registered_apk_catalog_recovery";
  if(shCatalogMatch)Serial.println("[R46B SH RECOVERY] exact split ID, reference prefix/context and registered geometry matched");
  Serial.printf("[R46 APK RECOVERY BIN] exact profile=%s bytes=%lu base=0x%lX SHA=%s; registered catalog; hardware compatibility NOT proven; no erase in preflight\n",p.id,(unsigned long)p.size,(unsigned long)p.base,sha.c_str());
 }else{
  identityMode=fpR44AutoSelected?"registered_original_backup_recovery":"manual_original_backup_recovery";
  Serial.printf("[R39 RECOVERY BIN] backup SHA256 matched; selected=%s; no erase in preflight\n",p.id);
 }
 return true;
}
// R42: explicit, independently verified hardware-pair and image approvals.
// Geometry is necessary, not sufficient: do not authorize an arbitrary cross-ROM.
// Add one row per direction and exact SHA256 after independent hardware/OEM validation.
struct FPR42Pair { const char* target; const char* source; const char* sha; };
static const FPR42Pair FP_R42_APPROVED_PAIRS[]={
 // {"TARGET_ECM_ID", "SOURCE_ECM_ID", "64_HEX_SHA256_OF_VERIFIED_BIN"},
 {"", "", ""} // sentinel; no cross-ROM pair currently independently verified
};
static bool fpR42Geometry(const FPProfile& target,const FPProfile& source){
 return fpR39Eligible(target)&&fpR39Eligible(source)&&
        target.size==source.size && target.base==source.base &&
        target.mode==source.mode && !strcmp(target.vendor,source.vendor) &&
        !strcmp(target.mcu,source.mcu);
}
static bool fpR42KnownFailed(const FPProfile& target,const FPProfile& source){
 // The supplied Sonic bench history already showed a failure in this direction.
 return !strcmp(target.id,"0101C90F11") && !strcmp(source.id,"0101C90F01");
}
static const FPR42Pair* fpR42Approved(const FPProfile& target,const String& sha){
 const FPR42Pair* found=nullptr;
 for(const auto& a:FP_R42_APPROVED_PAIRS){
  if(strcmp(a.target,target.id)||!fpR39Hex(String(a.source),10)||
     !fpR39Hex(String(a.sha),64)||!sha.equalsIgnoreCase(a.sha))continue;
  if(found && strcmp(found->source,a.source))return nullptr; // ambiguous approval
  found=&a;
 }
 return found;
}
static bool fpR42HasApproval(const FPProfile& target){
 for(const auto& a:FP_R42_APPROVED_PAIRS)
  if(!strcmp(a.target,target.id)&&fpR39Hex(String(a.source),10)&&fpR39Hex(String(a.sha),64))return true;
 return false;
}
// Keep the physical target profile independent of the image profile. Never let
// a source-side checksum correction or mode/base fallback leak into programming.
static bool fpR42Plan(File& f,FPProfile& target,FPShImage& im,unsigned& count,String& sha,String& err,String& imageId,String& identityMode,const FPChecksumPatch*& patch,bool recovery){
 if(!f||!fpLayout(target)||f.size()!=target.size){err="R42 capacity/layout mismatch; no erase";return false;}
 if(recovery && (!fpR39Session()||!fpR39ConfirmedInfo||!fpR39Original.equalsIgnoreCase(target.id))){err="R42 recovery session invalid; no erase";return false;}
 if(fpR42HasApproval(target)){
  String digest;
  if(!fpExternalHashPrefix(f,target.size,digest)){err="R42 image hash read failed; no erase";return false;}
  const auto* approval=fpR42Approved(target,digest);
  if(approval){
   const FPProfile* src=fpProfile(String(approval->source));
   if(!src||!strcmp(target.id,src->id)||!fpR42Geometry(target,*src)||fpR42KnownFailed(target,*src)){
    err="R42 MultiROM rejected: capacity/base/MCU/driver or known failed pair; no erase";return false;
   }
   FPProfile source=*src; FPShImage sourceImage;
   bool ok=source.mode>=4?fpShPlan(f,source,count,sha,err,imageId,identityMode,sourceImage,patch):fp68Plan(f,source,count,sha,err,imageId,identityMode,patch);
   if(!ok)return false;
   // Cross-ROM: no checksum patching and no source-side geometry changes.
   if(patch||!count||!sha.equalsIgnoreCase(digest)||!imageId.equalsIgnoreCase(source.id)||!fpR42Geometry(target,source)){
    err="R42 MultiROM source identity/checksum/layout not verified; no erase";return false;
   }
   if(source.mode<=3){uint8_t id[5];if(!f.seek(source.idOffset)||f.read(id,5)!=5||!encodeHex(id,5).equalsIgnoreCase(source.id)){
    err="R42 MultiROM source embedded ID mismatch; no erase";return false;}}
   for(const auto& r:FP_REFS)if(sha.equalsIgnoreCase(r.sha)&&strcmp(r.id,source.id)){err="R42 conflicting source reference; no erase";return false;}
   if(recovery&&!fpR39Session()){err="R42 recovery session changed; no erase";return false;}
   im=sourceImage;identityMode="r42_approved_multirom";
   Serial.printf("[R42 MULTIROM OK] target=%s source=%s bytes=%lu start=0x%lX driver=%s; pair approval configured, no erase in plan\n",target.id,source.id,(unsigned long)target.size,(unsigned long)target.base,fpMode(target.mode));
   return true;
  }
 }
 bool ok=recovery?fpR39RecoveryPlan(f,target,im,count,sha,err,imageId,identityMode,patch):
   (target.mode>=4?fpShPlan(f,target,count,sha,err,imageId,identityMode,im,patch):fp68Plan(f,target,count,sha,err,imageId,identityMode,patch));
 Serial.printf("[R42 ROM PLAN] target=%s image=%s bytes=%lu start=0x%lX driver=%s ok=%d\n",target.id,imageId.c_str(),(unsigned long)target.size,(unsigned long)target.base,fpMode(target.mode),int(ok));
 if(sha.length())Serial.println("[R42 ROM SHA256] "+sha);
 if(!ok)return false;
 // Existing known cross-ID catalog aliases must also use the approved pair path.
 const auto* alias=fpCatalog(target,sha);
 if((imageId.length()&&!imageId.equalsIgnoreCase(target.id))||
    (alias&&alias->imageId[0]&&strcmp(alias->imageId,target.id))){
  err="R42 cross-ROM pair not approved; no erase";return false;
 }
 return true;
}
static bool fpR42BinReady(String& err){
 const FPProfile* recovery=fpR39RecoveryProfile(verifiedBinEcuId);
 const FPProfile* p=recovery?recovery:fpProfile(verifiedBinEcuId);
 if(!p){err="R42 ECU selection expired";return false;}
 File f=SPIFFS.open("/ecu_map.bin",FILE_READ);FPProfile selected=*p;FPShImage im;
 unsigned count=0;String sha,imageId,identityMode;const FPChecksumPatch* patch=nullptr;
 bool ok=fpR42Plan(f,selected,im,count,sha,err,imageId,identityMode,patch,recovery!=nullptr);
 if(f) { f.close(); }
 return ok;
}
static bool fpShSeed(uint16_t& seed){
 const uint8_t tx[]={0x7B,5,2,4,0x7A};
 if(KLineSerial.available()||fpLedKlineWrite(tx,sizeof(tx))!=sizeof(tx)) { return false; }
 KLineSerial.flush();
 uint8_t raw[64];size_t n=0;uint32_t start=millis(),last=start;
 while(millis()-start<850){while(KLineSerial.available()){if(n==sizeof(raw))return false;int v=fpLedKlineRead();if(v>=0){raw[n++]=uint8_t(v);last=millis();}}
 if(n&&millis()-start>=150&&millis()-last>=20){size_t o=n==7?0:n==12?5:64;
  if(o<64&&raw[o]==0x0B&&raw[o+1]==7&&raw[o+2]==4&&raw[o+3]==0&&!fp68Sum(raw+o,7)){seed=uint16_t(raw[o+4])<<8|raw[o+5];return true;}}
 delay(1);}return false;
}
static bool fpShRun(File& f,const FPProfile& p,const FPShImage& im,unsigned count,unsigned& writes,unsigned& bytes,bool& erasePossible,String& err,const FPChecksumPatch* patch){
 if(!f || !fpLayout(p) || !fpR41SizeMatches(f.size(),p.size,0)){writes=bytes=0;erasePossible=false;err=fpR41CapacityError(f?f.size():0,p.size,0);return false;}
 if(r68WriteLatched){err="Programming attempt latched";return false;}r68WriteLatched=true;writes=bytes=0;erasePossible=false;
 fp68Progress("Prepare",0,"Shindengen programming session");
 const uint8_t a[]={0x7B,8,2,2,0x50,0x19,0x76,0x9A},b[]={0x7B,8,2,3,0x25,0x37,0x86,0x96};
 if(!fp68Exchange(a,sizeof(a),150,FP68Rule::Envelope)||!fp68Exchange(b,sizeof(b),150,FP68Rule::Envelope)||!fp68Pause(10500)){err="Shindengen session ACK failed";return false;}
 uint16_t seed=0;if(!fpShSeed(seed)){err="Shindengen seed response invalid";return false;}
 uint16_t k=uint16_t(uint32_t(im.b)*(uint32_t(seed)+im.a)+(im.c?seed%im.c:seed));uint8_t key[]={0x7B,7,2,5,uint8_t(k>>8),uint8_t(k),0};key[6]=uint8_t(0u-fp68Sum(key,6));
 if(!fp68Exchange(key,sizeof(key),150,FP68Rule::Zero)){err="Shindengen programming authorization ACK failed";return false;}
 const FP68Step prep[]={{{0x7C,6,2,1,0,0x7B},6,150,0,FP68Rule::Envelope},{{0x7C,11,2,11,0,0,0,255,255,255,0x6F},11,150,0,FP68Rule::Envelope},{{0x7C,7,2,14,1,0,0x6C},7,150,0,FP68Rule::Envelope},{{0x7C,6,2,4,255,0x79},6,150,2000,FP68Rule::Zero},{{0x7C,5,2,5,0x78},5,150,0,FP68Rule::Zero}};
 erasePossible=true;unsigned prepIndex=0;for(const auto& x:prep){++prepIndex;Serial.printf("[SH PREP] %u/5 CMD=%02X\n",prepIndex,x.tx[3]);if(!fp68Exchange(x.tx,x.len,x.wait,x.rule)||(x.after&&!fp68Pause(x.after))){err="Shindengen prepare/erase ACK failed step "+String(prepIndex);return false;}}
 Serial.printf("[SH ERASE ACK] planned=%u base=0x%lX end=0x%lX\n",count,(unsigned long)p.base,(unsigned long)p.size);
 fp68Progress("Write",0,"Erase ACK received");uint8_t frame[139];unsigned prev=0;
 for(uint32_t i=p.base;i<p.size;){uint32_t next=0;
  if(!fpShNextBlock(f,p,i,next,frame,patch)){err="Shindengen block read/address failed at "+String(i);return false;}
  if(!fp68Exchange(frame,sizeof(frame),150,FP68Rule::Write)){err="Shindengen write ACK failed at "+String(i);return false;}
  ++writes;bytes+=128;unsigned pct=writes*99/count;if(pct!=prev){prev=pct;fp68Progress("Write",pct,"Writing ECU (ACK)");}i=next;
 }
 if(writes!=count){err="Shindengen write count mismatch";return false;}
 fp68Progress("Finalize",99,"Waiting for final ECU ACK");
 const FP68Step final[]={{{0x7C,5,2,8,0x75},5,150,1000,FP68Rule::Envelope},{{0x7C,5,2,9,0x74},5,150,1000,FP68Rule::Envelope},{{0x7C,5,2,10,0x73},5,150,1000,FP68Rule::Envelope},{{0x7C,5,2,12,0x71},5,150,3000,FP68Rule::Envelope},{{0x7C,5,2,13,0x70},5,150,0,FP68Rule::Final}};
 unsigned finalIndex=0;for(const auto& x:final){++finalIndex;Serial.printf("[SH FINAL] %u/5 CMD=%02X\n",finalIndex,x.tx[3]);if(!fp68Exchange(x.tx,x.len,x.wait,x.rule)||(x.after&&!fp68Pause(x.after))){err="Shindengen final ACK failed step "+String(finalIndex);return false;}}
 fp68Progress("Finalize",100,"Final ACK received; no readback");return true;
}

// RevMap R4 Yamaha factory manifest. Not a flash driver.
struct FPR4Yamaha { const char* ecu; const char* sw; const char* chip; uint32_t size; const char* sha; int32_t dbOffset; int32_t mapOffset; };
static const FPR4Yamaha FP_R4_YAMAHA[]={
 {"2PV1","02794080","RL78",27648,"6DA4B3CA471C61CCD8A680C53B785F6DF58FEE6C5EBC24384AB3D30AA5618771",0x2000,0x0},
 {"2TP0","02920000","M16C",32768,"7436D61ADAFEFE318366F0A9C7CED5667B9DBFF47454345FB296A186E210CFF4",0x8000,0x3CB0},
 {"B63-H594A-00","12183080","MC9S12",245760,"C285F7FE24AD5334D808FD162053D21EA14EF23E6E90EB9403F16AB6DD246516",0x4000,0x3BBF6},
 {"B63-H594A-01","12183001","MC9S12",245760,"94987CE9BD143421732E4E45AE629EF955AC221D8BCFD9DDAEE3E31E1BE9110D",0x4000,0x3},
 {"B63-H594A-20","12183080","MC9S12",245760,"699ADB9DAE3E4D5A2752EA12CD920D8E8EB396C380700A34C6A46069756A25ED",0x4000,0x3BBF6},
 {"B63-H594A-11","12183041","MC9S12",245760,"1163AF46E57220423A3FECB54C9C70084652BB8A410B3E04774B4FA1883045D0",0x4000,0x3BBF6},
 {"B6H-H594A-02","12198002","MC9S12",245760,"8BA1253F2B1244FE9E593A6591EA6B3D81404273117F25096FA32450D692663A",0x4000,0x3BBF6},
 {"B3F-H594A-10","120D6040","MC9S12",245760,"44AAD0A1CA7B271A4F7A234083C8B876A1BD52A2B2CB5A49CC87F9E4DACF2453",0x4000,0x3BBF6},
 {"B3F-H594A-00","120D6000","MC9S12",245760,"91E7BB08EAED507885F1633CFE968F9B153C00D863881A0ADB993D1948D7DFF5",0x4000,0x3BBF6},
 {"B3M0","120DD000","RL78",27648,"E4FF426AA05932C9539168FE3CA91183642A9613E4CE7663AFD0C7AF0F576C81",0x2000,0x0},
 {"2PV0","02794040","M16C",32768,"128B80757E22005BD525ED9205617B0FBD97D124183BC2A03F1F1456DCD4463D",0x8000,0x3BFE},
 {"2PH0","02818000","M16C",32768,"C6452C44149AAB8E0E37855B07712A76EB7EDC6DB3D7E533D61413AF8C7A3D03",0x8000,0x342C},
 {"2PH1","02818040","M16C",16384,"D7B23CBA824AF9CAE7C54E38A7A0A0E3E98731D605CBC7069EDBBE36AAE555EE",0x8000,0x2DC0},
 {"BY80","12A48000","M16C",16384,"899F1C966A41D7F8CB210208D6B09A111AFC2769F90E4898016E9DFF97ABADF7",0x8000,0x2DC0},
 {"2DP0","02520000","M16C",65536,"8BE75F6173F565922A0168FD5629E91BCFF6240E37F7EAF5BD46A947DE8641DF",0x8000,0x540C},
 {"2DP1","02520000","M16C",65536,"8BE75F6173F565922A0168FD5629E91BCFF6240E37F7EAF5BD46A947DE8641DF",0x8000,0x540C},
 {"BK60","126C6000","M16C",24576,"8A0E3E948026176640CF8C1AA16BE7A15BD48FBD83C2A60ED867A5A38035BE64",0x8000,0x481C},
 {"B8D0","12214000","M16C",26624,"90B8ADA4B2DF7293398E9FB6A342B7DBA3C2F3943F97D11FE2BDBCAF2BA10D9B",0x8000,0x4A2C},
 {"BG70","12108000","M16C",32768,"DD67FC4373B5D1E79D5D52A51ED5A375544541C3F36FA2E0488D08424E376D48",0x8000,0x3CB0},
 {"2SX0","028E8000","M16C",32768,"DF86312F9EC5C519ED3BBD399C35C43EB0BF60B1A0B5778F8126F8BDA9D13FFD",0x8000,0x3430},
 {"54P0","05120000","M16C",32768,"09A0A832BA75B55B497CF27D3F36A15D7468B3480855BB777CF9D046D5947D7D",0x8000,0x8000},
 {"54P0","05120001","M16C",32768,"09A0A832BA75B55B497CF27D3F36A15D7468B3480855BB777CF9D046D5947D7D",0x8000,0x8000},
 {"54P1","05120002","M16C",32768,"30BBE869C505DE4A7BFFD8837CD2A9C19E6DC07AC02118778950C2F171490DE2",0x8000,0x8000},
 {"54P1","05120003","M16C",32768,"30BBE869C505DE4A7BFFD8837CD2A9C19E6DC07AC02118778950C2F171490DE2",0x8000,-1},
};

// BEGIN R4 PORTABLE CODECS (offline, no UART calls).
// Formula IDs match RevMap R4. Odd tail is added to sums, not WordXor.
struct FPR4Checksum16 {
 uint32_t byteSum=0,wordSum=0; uint16_t wordXor=0; uint8_t byteXor=0,pending=0; bool odd=false;
 void add(const uint8_t* p,size_t n,bool le){while(n--){uint8_t b=*p++;byteSum+=b;byteXor^=b;if(!odd){pending=b;odd=true;}else{uint16_t w=le?(uint16_t(pending)|(uint16_t(b)<<8)):(uint16_t(pending)<<8|b);wordSum+=w;wordXor^=w;odd=false;}}}
 uint16_t value(unsigned formula) const {const uint32_t w=wordSum+(odd?pending:0);switch(formula){case 1:return uint16_t(w);case 2:return uint16_t(0u-w);case 3:return uint16_t(byteSum);case 4:return uint16_t(0u-byteSum);case 5:return wordXor;case 6:return byteXor;default:return 0;}}
 uint8_t matches(uint16_t stored) const {uint8_t mask=0;for(unsigned i=1;i<=6;++i)if(value(i)==stored)mask|=uint8_t(1u<<i);return mask;}
};
// X/Y/Z are deliberately explicit wire fields: R4 does not establish a universal address encoding.
static bool fpR4KeihinReadFrame(uint8_t x,uint8_t y,uint8_t z,unsigned n,uint8_t* out){
 if(!out||n==0||n>250)return false;
 const uint8_t frame[]={0x82,0x82,0x00,0x09,x,y,z,uint8_t(n),uint8_t(0xF3u-x-y-z-n)};
 memcpy(out,frame,9);return true;
}
// Strict parser: accepts exactly one complete response, with optional exact TX echo.
// Rejects stale/trailing/partial frames and bad checksums; never publishes partial data.
static bool fpR4KeihinReadPayload(const uint8_t* rx,size_t len,const uint8_t* tx,size_t txLen,unsigned n,uint8_t* out){
 if(!rx||!out||n==0||n>250)return false;
 if(tx&&txLen&&len==txLen+n+5&&memcmp(rx,tx,txLen)==0){rx+=txLen;len-=txLen;}
 if(len!=n+5||rx[0]!=0x92||rx[1]!=0x92||rx[2]!=0||rx[3]!=len)return false;
 uint8_t sum=0;for(size_t i=0;i<len;++i)sum+=rx[i];if(sum)return false;
 memcpy(out,rx+4,n);return true;
}
static bool fpR4ShReadFrame(uint32_t addr,uint8_t* out){
 if(!out||addr%4)return false;
 const uint8_t a=uint8_t(addr>>24),b=uint8_t(addr>>16),c=uint8_t(addr>>8),d=uint8_t(addr);
 const uint8_t frame[]={0x72,0x08,0x80,a,b,c,d,uint8_t(0x06u-a-b-c-d)};
 memcpy(out,frame,8);return true;
}
// Strict four-byte response codec, without claiming native FindData4 equivalence.
static bool fpR4ShReadPayload(const uint8_t* rx,size_t len,uint8_t* out){
 if(!rx||!out||len!=8||rx[0]!=2||rx[1]!=8||!(rx[2]&0x80))return false;
 uint8_t sum=0;for(size_t i=0;i<len;++i)sum+=rx[i];if(sum)return false;
 memcpy(out,rx+3,4);return true;
}
// END R4 PORTABLE CODECS


static void fpR4YamahaCheck(const String& ecu,const String& sw){
 const FPR4Yamaha* p=nullptr;for(const auto& e:FP_R4_YAMAHA)if(ecu.equalsIgnoreCase(e.ecu)&&sw.equalsIgnoreCase(e.sw)){p=&e;break;}
 if(!p){Serial.println("[R4 YM] Unknown ECU + software pair");return;}
 File f=SPIFFS.open("/yamaha_ref.bin",FILE_READ);
 if(!f||f.size()!=p->size){Serial.printf("[R4 YM] Need original /yamaha_ref.bin size=%lu SHA256=%s\n",(unsigned long)p->size,p->sha);return;}
 String sha;if(!fpExternalHashPrefix(f,p->size,sha)||!sha.equalsIgnoreCase(p->sha)){Serial.println("[R4 YM] Factory SHA256 mismatch; no formula selected");return;}
 // Evaluate distinct metadata candidates plus R4 length-2 fallback as separate hypotheses.
 const int32_t offsets[]={p->dbOffset,p->mapOffset,int32_t(p->size-2)};unsigned candidates=0;
 for(unsigned i=0;i<3;++i){int32_t off=offsets[i];bool duplicate=false;for(unsigned j=0;j<i;++j)duplicate|=offsets[j]==off;
  if(duplicate||off<8||uint64_t(off)+2>p->size)continue;
  uint8_t stored[2],buf[512];if(!f.seek(off)||f.read(stored,2)!=2||!f.seek(0)){Serial.println("[R4 YM] Read failed");return;}
  FPR4Checksum16 cs;for(uint32_t at=0;at<uint32_t(off);){size_t n=uint32_t(off)-at;if(n>sizeof(buf))n=sizeof(buf);if(f.read(buf,n)!=n){Serial.println("[R4 YM] Read failed");return;}cs.add(buf,n,true);at+=n;fpBackgroundCooperate();}
  uint16_t value=uint16_t(stored[0])|(uint16_t(stored[1])<<8);uint8_t mask=cs.matches(value);
  Serial.printf("[R4 YM] offset=0x%lX stored=%04X mask=%02X source=%s\n",(unsigned long)off,unsigned(value),unsigned(mask),i==0?"database":i==1?"mapping":"fallback hypothesis");
  for(unsigned k=1;k<=6;++k)if(mask&(1u<<k)){++candidates;Serial.printf("[R4 YM] candidate formula=%u offset=0x%lX LE\n",k,(unsigned long)off);}
 }
 Serial.printf("[R4 YM] candidates=%u; %s; offline only, no BIN modification, no ECU TX\n",candidates,candidates==1?"unique candidate, hardware unverified":candidates?"ambiguous":"no match");
}
static void fpR4ShowHonda(const String& id){
 const auto* r=fpR4Honda(id);const auto* p=fpProfile(id);if(!r){Serial.println("[R4 ECU] Not in RevMap registry");return;}
 Serial.printf("[R4 ECU] %s %s %s %s bytes=%lu start=%s checksum=%s ecmAddress=%s\n",r->id,r->part,r->vendor,r->type,(unsigned long)r->size,r->start,r->checksum,r->address);
 if(p)Serial.printf("[V24 PROFILE] %s bytes=%lu base=0x%lX driver=%s; R4 is reference only\n",p->part,(unsigned long)p->size,(unsigned long)p->base,fpMode(p->mode));
 if(p&&p->size!=r->size)Serial.println("[R4 ECU] SIZE CONFLICT; do not infer compatibility");
}
static void fpR4SelfTest(){
 const uint8_t d[]={1,2,3,4};FPR4Checksum16 cs;cs.add(d,1,true);cs.add(d+1,3,true);
 uint8_t tx[9],sh[8];bool ok=cs.value(1)==0x0604&&cs.value(2)==0xF9FC&&cs.value(5)==0x0602&&fpR4KeihinReadFrame(0,0,0,8,tx)&&fp68Sum(tx,9)==0&&fpR4ShReadFrame(4,sh)&&fp68Sum(sh,8)==0;
 Serial.printf("[R4 TEST] %s; offline codecs only, no ECU TX\n",ok?"PASS":"FAIL");
}

// R61: OBD-II on TWAI or standard KWP Fast Init. Honda/Yamaha proprietary paths unchanged.
enum class ObdLink : uint8_t { Off, CAN, KWP };
static bool fpR61Auto=false,fpR61OnlyKwp=false;
static uint8_t fpR61Probe=0;
static uint32_t fpR61KwpAt=0;
static bool fpR61ClearPending=false;
static uint32_t fpR61PendingAt=0,fpR61PendingEpoch=0;
static uint8_t fpR61ReadCount=0;
static uint8_t fpR61DtcSnapshot[64]={};
static size_t fpR61DtcSnapshotLen=0;
static bool obdCanInstalled=false, obdCanExtended=false;
// R51: connection standby, not a DTC/clear request.
static bool fpR51ObdArmed=false, fpR51ObdExt=false;
// R58: independent 30-second ignition-on windows; unsigned subtraction handles rollover.
static constexpr uint32_t FP_R58_IGNITION_WAIT_MS=30000U;
static bool fpR58WaitExpired(uint32_t now,uint32_t started){return uint32_t(now-started)>=FP_R58_IGNITION_WAIT_MS;}
static uint32_t fpR51ObdRate=500, fpR51ObdEpoch=0, fpR51ObdNext=0;
static uint32_t fpR58ObdStarted=0;
static void fpR51ObdCancel(){fpR51ObdArmed=false;}
static uint32_t obdCanResponder=0, obdCanRate=500;
static ObdLink obdLink=ObdLink::Off;
static uint32_t obdLastTx=0;
static uint16_t obdLiveMask=0;
static uint32_t obdSupported20=0,obdSupported40=0;
static bool obdClearArmed=false,obdDtcReadValid=false;
static uint32_t obdClearAt=0,obdClearEpoch=0,obdClearResponder=0;
// R56 OBD2 CODEC BEGIN
struct FPR56Pid{uint8_t pid,bytes;const char* key;};
static constexpr FPR56Pid fpR56Pids[]={
 {0x0C,2,"rpm"},{0x0D,1,"speed"},{0x05,1,"coolant"},{0x0F,1,"intake"},
 {0x11,1,"throttle"},{0x0B,1,"map"},{0x04,1,"load"},{0x10,2,"maf"},
 {0x0E,1,"timing"},{0x42,2,"voltage"},{0x46,1,"ambient"},{0x5C,1,"oilTemp"},{0x1F,2,"runtime"}
};
static constexpr unsigned FP_R56_PID_COUNT=sizeof(fpR56Pids)/sizeof(fpR56Pids[0]);
static bool fpR56PidBit(uint32_t bits,uint8_t base,uint8_t pid){return pid>base&&unsigned(pid)-base<=32U&&(bits&(uint32_t(1)<<(32U-(unsigned(pid)-base))));}
static bool fpR56DecodePid(const FPR56Pid& spec,const uint8_t* data,size_t n,float& value){
 if(n!=size_t(2+spec.bytes)||data[0]!=0x41||data[1]!=spec.pid)return false;
 const float a=data[2];const unsigned w=spec.bytes==2?unsigned(data[2])*256U+data[3]:0;
 switch(spec.pid){case 0x0C:value=w/4.0f;break;case 0x05:case 0x0F:case 0x46:case 0x5C:value=a-40;break;
 case 0x11:case 0x04:value=a*100.0f/255.0f;break;case 0x0E:value=a/2.0f-64;break;
 case 0x10:value=w/100.0f;break;case 0x42:value=w/1000.0f;break;case 0x1F:value=w;break;
 default:value=a;break;}return true;
}
static bool fpR56DtcPayload(const uint8_t* data,size_t n){
 if(n<2||data[0]!=0x43||n!=2U+2U*data[1])return false;
 for(size_t i=2;i<n;i+=2)if(!data[i]&&!data[i+1])return false;
 return true;
}
static bool fpR56ClearAllowed(bool armed,uint32_t now,uint32_t at,bool sameLink,bool readValid,bool rpmZero){return armed&&sameLink&&readValid&&rpmZero&&uint32_t(now-at)<60000U;}
// R56 OBD2 CODEC END
static uint32_t obdSupported=0,obdSampleSeq=0,obdSession=0;
static uint8_t obdSlot=0,obdMisses=0;
static uint32_t obdFieldMs[FP_R56_PID_COUNT]={};
static bool obdPidSupported(uint8_t pid){return pid<=0x20?fpR56PidBit(obdSupported,0,pid):pid<=0x40?fpR56PidBit(obdSupported20,0x20,pid):fpR56PidBit(obdSupported40,0x40,pid);}
static bool obdHasLivePid(){for(const auto& spec:fpR56Pids)if(obdPidSupported(spec.pid))return true;return false;}
static float obdLiveValues[FP_R56_PID_COUNT]={};
static void obdStop(){fpR61ClearPending=false;fpR61ReadCount=0;fpR61DtcSnapshotLen=0;if(obdLink==ObdLink::KWP){KLineSerial.end();fpKlineIdlePins(KLINE_TX_PIN,KLINE_RX_PIN);}if(obdCanInstalled){twai_stop();twai_driver_uninstall();obdCanInstalled=false;}obdCanResponder=0;obdLink=ObdLink::Off;obd2LiveActive=false;obdLiveMask=0;obdSupported=obdSupported20=obdSupported40=0;obdMisses=0;obdClearArmed=false;obdDtcReadValid=false;}
struct ObdPacket{uint8_t source;uint8_t data[64];size_t len;};
// R19: independent classic CAN, standard ISO-TP addressing, read-only OBD.
static bool obdCanGuard(){return (!fpR60Owner||fpR60LocalLink())&&!isUploading&&!fpWaitWrite&&!fpRecoveryRequired&&!fpAwaitReconnect;}
static bool obdCanTx(uint32_t id,const uint8_t* bytes){
 twai_message_t m{};m.identifier=id;m.extd=obdCanExtended;m.ss=1;m.data_length_code=8;memcpy(m.data,bytes,8);
 return twai_transmit(&m,pdMS_TO_TICKS(30))==ESP_OK;
}
static bool obdCanRx(twai_message_t& m,uint32_t start,uint32_t limit,uint32_t epoch,uint32_t expected){
 while(uint32_t(millis()-start)<limit){
  if(fpR51ObdArmed&&fpR58WaitExpired(millis(),fpR58ObdStarted))return false;
  if(!obdCanGuard()||fpBtEpoch.load(std::memory_order_relaxed)!=epoch)return false;
  if(twai_receive(&m,pdMS_TO_TICKS(10))!=ESP_OK)continue;
  if(m.rtr||bool(m.extd)!=obdCanExtended||m.data_length_code>8||m.data_length_code<2)continue;
  if(obdCanExtended ? ((m.identifier&0x1FFFFF00U)!=0x18DAF100U) : (m.identifier<0x7E8||m.identifier>0x7EF))continue;
  if(expected&&m.identifier!=expected)continue;
  return true;
 }return false;
}
static uint32_t obdCanPhysical(uint32_t id){return obdCanExtended?(0x18DA00F1U|((id&0xFFU)<<8)):id-8U;}
static size_t obdCanRequest(uint8_t service,int pid,ObdPacket*out,size_t cap,bool allowClear=false){
 if(!obdCanInstalled||!cap||!obdCanGuard()||(service!=1&&service!=3&&service!=9&&!(service==4&&pid<0&&allowClear&&obdCanResponder)))return 0;
 const uint32_t epoch=fpBtEpoch.load(std::memory_order_relaxed);
 twai_clear_receive_queue();
 uint8_t tx[8]={uint8_t(pid>=0?2:1),service,uint8_t(pid>=0?pid:0),0,0,0,0,0};
 uint32_t id=obdCanResponder?obdCanPhysical(obdCanResponder):(obdCanExtended?0x18DB33F1U:0x7DFU);
 obdLastTx=millis();if(!obdCanTx(id,tx))return 0;
 const uint32_t start=millis();twai_message_t m{};
 while(obdCanRx(m,start,700,epoch,obdCanResponder)){
  uint8_t kind=m.data[0]>>4;size_t len=0,used=0;ObdPacket p{};
  if(kind==0){len=m.data[0]&15;if(!len||len>7||len+1>m.data_length_code)continue;memcpy(p.data,m.data+1,len);used=len;}
  else if(kind==1){len=((m.data[0]&15U)<<8)|m.data[1];if(len<=7||len>sizeof(p.data)||m.data_length_code!=8)continue;memcpy(p.data,m.data+2,6);used=6;}
  else continue;
  if(p.data[0]!=uint8_t(service+0x40)||(pid>=0&&(len<2||p.data[1]!=pid)))continue;
  uint32_t responder=m.identifier;
  if(kind==1){uint8_t fc[8]={0x30,0,0,0,0,0,0,0};if(!obdCanTx(obdCanPhysical(responder),fc))return 0;uint8_t seq=1;
   while(used<len){if(!obdCanRx(m,start,1000,epoch,responder)||m.data[0]!=uint8_t(0x20|seq))return 0;size_t n=len-used;if(n>7)n=7;if(m.data_length_code<n+1)return 0;memcpy(p.data+used,m.data+1,n);used+=n;seq=(seq+1)&15;}
  }
  p.source=uint8_t(responder);p.len=len;out[0]=p;obdCanResponder=responder;return 1;
 }return 0;
}
static bool obdCanConnect(uint32_t rate,bool ext){
 obdStop();obdCanExtended=ext;obdCanRate=rate;
 twai_general_config_t g=TWAI_GENERAL_CONFIG_DEFAULT((gpio_num_t)OBD_CAN_TX_PIN,(gpio_num_t)OBD_CAN_RX_PIN,TWAI_MODE_NORMAL);
 g.tx_queue_len=0;g.rx_queue_len=32;
 twai_timing_config_t t=TWAI_TIMING_CONFIG_500KBITS();if(rate==250){twai_timing_config_t t250=TWAI_TIMING_CONFIG_250KBITS();t=t250;}
 twai_filter_config_t f=TWAI_FILTER_CONFIG_ACCEPT_ALL();
 if(twai_driver_install(&g,&t,&f)!=ESP_OK)return false;
 obdCanInstalled=true;if(twai_start()!=ESP_OK){obdStop();return false;}
 obdLink=ObdLink::CAN;ObdPacket p[1];if(obdCanRequest(1,0,p,1)&&p[0].len==6){obdSupported=(uint32_t(p[0].data[2])<<24)|(uint32_t(p[0].data[3])<<16)|(uint32_t(p[0].data[4])<<8)|p[0].data[5];return true;}obdStop();return false;
}
// R61: ISO 14230-4 OBD Fast Init, standard three-byte headers and SUM8.
// No proprietary Yamaha commands; do not equate echo with a response.
static bool fpR61KwpGuard(uint32_t epoch){return obdCanGuard()&&fpR60DiagLink()&&fpBtEpoch.load(std::memory_order_relaxed)==epoch&&(!fpR51ObdArmed||!fpR58WaitExpired(millis(),fpR58ObdStarted));}
// Parser: exact physical response header addressed to tester, length and checksum.
static bool fpR61KwpFrame(const uint8_t* f,size_t n){
 if(n<5||(f[0]&0xC0)!=0x80||f[1]!=0xF1||f[2]==0xF1||f[2]==0x33||n!=size_t(4+(f[0]&63))||(f[0]&63)==0)return false;
 uint8_t sum=0;for(size_t i=0;i+1<n;++i)sum+=f[i];return sum==f[n-1];
}
// Canonicalize legacy DTC pairs to the existing CAN-shaped internal packet.
static bool fpR61KwpDtcAppend(const uint8_t* d,size_t n,ObdPacket& out){
 if(n<3||n>7||d[0]!=0x43||((n-1)&1))return false;
 for(size_t i=1;i<n;i+=2){if(!d[i]&&!d[i+1])continue;if(out.len+2>sizeof(out.data))return false;out.data[out.len++]=d[i];out.data[out.len++]=d[i+1];++out.data[1];}return true;
}
static bool fpR61KwpExchange(uint8_t sid,int pid,ObdPacket& out,bool allowClear=false){
 if(obdLink!=ObdLink::KWP||(sid!=0x81&&sid!=1&&sid!=3&&sid!=9&&!(sid==4&&allowClear&&obdCanResponder)))return false;
 const uint32_t epoch=fpBtEpoch.load(std::memory_order_relaxed);
 if(sid!=0x81&&uint32_t(millis()-fpR61KwpAt)>4500U)return false; // expired session: never silently re-init for write
 if(sid!=0x81){while(uint32_t(millis()-fpR61KwpAt)<60U){if(!fpR61KwpGuard(epoch))return false;delay(1);}}
 if(!fpR61KwpGuard(epoch))return false;
 while(KLineSerial.available())fpLedKlineRead();
 const size_t txLen=pid<0?5:6;uint8_t tx[6]={uint8_t(pid<0?0xC1:0xC2),0x33,0xF1,sid,uint8_t(pid<0?0:pid),0};
 uint8_t cs=0;for(size_t i=0;i+1<txLen;++i)cs+=tx[i];tx[txLen-1]=cs;
 if(fpLedKlineWrite(tx,txLen)!=txLen||uart_wait_tx_done(UART_NUM_2,pdMS_TO_TICKS(25))!=ESP_OK)return false;
 const uint32_t start=millis();uint32_t last=start;uint8_t raw[256];size_t used=0;bool overflow=false;
 while(uint32_t(millis()-start)<(sid==4?900U:350U)){
  if(!fpR61KwpGuard(epoch))return false;
  while(KLineSerial.available()){int b=fpLedKlineRead();if(b<0)break;if(used<sizeof(raw))raw[used++]=uint8_t(b);else overflow=true;last=millis();}
  if(used&&uint32_t(millis()-last)>=65U){if(!(used==txLen&&memcmp(raw,tx,txLen)==0))break;}
  delay(1);
 }
 fpR61KwpAt=millis();Serial.printf("[R61 KWP] SID=%02X RX=%s\n",sid,encodeHex(raw,used).c_str());
 if(overflow||!fpR61KwpGuard(epoch))return false;
 size_t at=(used>=txLen&&memcmp(raw,tx,txLen)==0)?txLen:0;
 bool seen=false;uint8_t source=0;out=ObdPacket{};
 if(sid==3){out.data[0]=0x43;out.len=2;}
 while(at<used){const size_t n=4+(raw[at]&63);if(n>used-at||!fpR61KwpFrame(raw+at,n))return false;
  const uint8_t* f=raw+at;const uint8_t* d=f+3;const size_t len=n-4;at+=n;
  if((obdCanResponder&&f[2]!=obdCanResponder)||(seen&&f[2]!=source))return false; // only a single ECU session is supported
  if(d[0]!=uint8_t(sid+0x40)||(pid>=0&&(len<2||d[1]!=pid)))return false;
  if(sid==3){if(!fpR61KwpDtcAppend(d,len,out))return false;}
  else{if(seen||len>sizeof(out.data))return false;memcpy(out.data,d,len);out.len=len;}
  seen=true;source=f[2];
 }
 if(!seen)return false;
 out.source=source;return true;
}
static bool fpR61KwpConnect(){
 obdStop();const uint32_t epoch=fpBtEpoch.load(std::memory_order_relaxed);
 KLineSerial.end();fpKlineIdlePins(KLINE_TX_PIN,KLINE_RX_PIN);obdLink=ObdLink::KWP;
 for(unsigned i=0;i<30;++i){if(!fpR61KwpGuard(epoch)){obdStop();return false;}delay(10);}
 if(!fpKlineIdleOk(KLINE_RX_PIN,"OBD KWP")){obdStop();return false;}
 digitalWrite(KLINE_TX_PIN,LOW);delay(25);digitalWrite(KLINE_TX_PIN,HIGH);
 const uint32_t hi=micros();fpKlineBegin(KLineSerial,KLINE_RX_PIN,KLINE_TX_PIN);
 while(uint32_t(micros()-hi)<25000U)delayMicroseconds(100);
 if(uint32_t(micros()-hi)>30000U||!fpR61KwpGuard(epoch)){obdStop();return false;}
 ObdPacket p{};if(!fpR61KwpExchange(0x81,-1,p)||p.len!=3||p.data[2]!=0x8F||!(p.data[1]==0xE9||p.data[1]==0x6B||p.data[1]==0x6D||p.data[1]==0xEF)||!p.source){obdStop();return false;}
 obdCanResponder=p.source;
 if(!fpR61KwpExchange(1,0,p)||p.len!=6){obdStop();return false;}
 obdSupported=(uint32_t(p.data[2])<<24)|(uint32_t(p.data[3])<<16)|(uint32_t(p.data[4])<<8)|p.data[5];return true;
}
static size_t obdRequest(uint8_t service,int pid,ObdPacket*out,size_t cap){
 if(!out||!cap)return 0;
 if(obdLink==ObdLink::CAN)return obdCanRequest(service,pid,out,cap);
 return obdLink==ObdLink::KWP&&service!=9&&fpR61KwpExchange(service,pid,out[0])?1:0;
}
static const char* obdName(){if(obdLink==ObdLink::KWP)return "ISO 14230-4 KWP";if(obdLink==ObdLink::CAN)return obdCanExtended?(obdCanRate==250?"CAN 29bit 250k":"CAN 29bit 500k"):(obdCanRate==250?"CAN 11bit 250k":"CAN 11bit 500k");return "NONE";}
// Explicit isolated bench test only. No ECU response or session is synthesized.
static bool obdBenchTest(){
 if(!obdCanGuard()||obdLink!=ObdLink::Off||obdCanInstalled)return false;
 twai_general_config_t g=TWAI_GENERAL_CONFIG_DEFAULT((gpio_num_t)OBD_CAN_TX_PIN,(gpio_num_t)OBD_CAN_RX_PIN,TWAI_MODE_NO_ACK);
 g.tx_queue_len=0;g.rx_queue_len=8;
 twai_timing_config_t t=TWAI_TIMING_CONFIG_500KBITS();
 twai_filter_config_t f=TWAI_FILTER_CONFIG_ACCEPT_ALL();
 if(twai_driver_install(&g,&t,&f)!=ESP_OK)return false;
 obdCanInstalled=true;
 if(twai_start()!=ESP_OK){obdStop();return false;}
 const uint8_t frames[][8]={{2,1,0,0,0,0,0,0},{2,1,0x0C,0,0,0,0,0},{1,3,0,0,0,0,0,0},{2,9,2,0,0,0,0,0}};
 bool ok=true;
 for(const auto &bytes:frames){
  if(!obdCanGuard()){ok=false;break;}
  twai_message_t tx{},rx{};tx.identifier=0x7DF;tx.data_length_code=8;tx.self=1;tx.ss=1;memcpy(tx.data,bytes,8);
  bool match=twai_transmit(&tx,pdMS_TO_TICKS(50))==ESP_OK&&twai_receive(&rx,pdMS_TO_TICKS(200))==ESP_OK&&!rx.extd&&!rx.rtr&&rx.identifier==tx.identifier&&rx.data_length_code==8&&memcmp(rx.data,bytes,8)==0;
  Serial.printf("[R20 BENCH] ID=7DF DATA=%s SELF_RX=%s\n",encodeHex(bytes,8).c_str(),match?"PASS":"FAIL");
  if(!match){ok=false;break;}delay(100);
 }
 obdStop();return ok;
}
static String obdDtcCode(uint8_t a,uint8_t b){char s[6];snprintf(s,sizeof(s),"%c%1X%1X%02X","PCBU"[a>>6],(a>>4)&3,a&15,b);return String(s);}
static void obdDtc(){
 obd2LiveActive=false;obdClearArmed=false;obdDtcReadValid=false;fpR61DtcSnapshotLen=0;fpR61ReadCount=0;
 ObdPacket p[1];bool ok=obdCanGuard()&&fpR60DiagLink()&&obdRequest(3,-1,p,1)&&fpR56DtcPayload(p[0].data,p[0].len);
 if(!ok){ // APK's DTC parser ignores ok/error: do NOT return an empty array on failure.
  Serial.println("[R56 OBD2] READ DTC FAILED; no empty success array sent");
  JsonDocument e;e["type"]="error";e["cmd"]="obd2_read_dtc";e["ok"]=false;e["message"]="No valid mode 03 response";sendJson(e);
  obdStop();JsonDocument r;r["type"]="obd2_connect_result";r["ok"]=false;r["protocol"]="NONE";r["error"]="DTC response invalid";sendJson(r);return;
 }
 JsonDocument d;d["type"]="obd2_dtc_result";JsonArray codes=d["dtcs"].to<JsonArray>();
 unsigned count=0;String seen[31];for(size_t i=2;i<p[0].len;i+=2){String code=obdDtcCode(p[0].data[i],p[0].data[i+1]);bool dup=false;for(unsigned j=0;j<count;j++)dup|=seen[j]==code;if(dup)continue;seen[count++]=code;codes.add(code);}
 d["ok"]=true;d["count"]=count;d["scope"]="selected_ecu_confirmed_emissions_dtcs";obdDtcReadValid=true;fpR61ReadCount=count;fpR61DtcSnapshotLen=p[0].len;memcpy(fpR61DtcSnapshot,p[0].data,p[0].len);sendJson(d);
}
static void fpR56ClearArm(){
 obdClearArmed=false;
 if(!fpR60DiagLink()||!obdCanGuard()||obdLink==ObdLink::Off||!obdCanResponder||!obdDtcReadValid||!fpR61ReadCount||!obdPidSupported(0x0C)){
  Serial.println("[R56 CLEAR] ARM refused; connect, read DTC, supported RPM required");return;
 }
 obdClearArmed=true;obdClearAt=millis();obdClearEpoch=fpBtEpoch.load(std::memory_order_relaxed);obdClearResponder=obdCanResponder;
 Serial.println("[R56 CLEAR] ARM 60s, one attempt; ignition ON engine OFF; clear also resets emissions readiness/freeze frame");
}
static void fpR56ClearDtc(){
 obd2LiveActive=false;const bool armed=obdClearArmed;obdClearArmed=false;
 const bool same=fpR60DiagLink()&&obdCanGuard()&&obdLink!=ObdLink::Off&&obdCanResponder&&obdClearResponder==obdCanResponder&&fpBtEpoch.load(std::memory_order_relaxed)==obdClearEpoch;
 JsonDocument r;r["type"]="obd2_clear_result";r["ok"]=false;r["attempted"]=false;
 if(!fpR56ClearAllowed(armed,millis(),obdClearAt,same,obdDtcReadValid,true)||!obdPidSupported(0x0C)){
  r["error"]="Read DTC first; engine OFF; confirm on OLED or local OBD CLEAR ARM";sendJson(r);Serial.println("[R56 CLEAR] blocked; no 04 TX");return;
 }
 ObdPacket p[1];
 // Require the same DTC payload immediately before clear. If changed, force another read/confirmation.
 if(!fpR61DtcSnapshotLen||!obdRequest(3,-1,p,1)||!fpR56DtcPayload(p[0].data,p[0].len)||p[0].len!=fpR61DtcSnapshotLen||memcmp(p[0].data,fpR61DtcSnapshot,p[0].len)!=0){
  obdDtcReadValid=false;r["error"]="DTC changed or no valid response; read again before clearing";sendJson(r);return;
 }
 float rpm=0;bool stopped=obdRequest(1,0x0C,p,1)&&fpR56DecodePid(fpR56Pids[0],p[0].data,p[0].len,rpm)&&rpm==0;
 if(!fpR56ClearAllowed(armed,millis(),obdClearAt,fpR60DiagLink()&&obdCanGuard()&&obdCanResponder==obdClearResponder&&fpBtEpoch.load(std::memory_order_relaxed)==obdClearEpoch,obdDtcReadValid,stopped)||SerialBT.available()||Serial.available()){
  r["error"]="Engine not confirmed stopped or authorization expired";sendJson(r);return;
 }
 obdDtcReadValid=false;r["attempted"]=true;
 if(obdLink==ObdLink::KWP)Serial.println("[R61 CLEAR] KWP functional service 04: all emissions responders may be affected");
 bool ack=(obdLink==ObdLink::CAN?obdCanRequest(4,-1,p,1,true)!=0:fpR61KwpExchange(4,-1,p[0],true))&&p[0].len==1&&p[0].data[0]==0x44;
 // 44 is acknowledgement only. Read back once; no automatic repeat of 04.
 if(ack){delay(200);obdDtc();}
 const bool verified=ack&&obdDtcReadValid&&fpR61ReadCount==0;
 r["ok"]=verified;r["ack"]=ack;r["readbackVerified"]=ack&&obdDtcReadValid;
 if(ack&&obdDtcReadValid)r["remaining"]=fpR61ReadCount;
 if(!verified)r["error"]=!ack?"No valid 44 ACK; outcome unknown":!obdDtcReadValid?"ACK received; readback failed":"ACK received; DTC remains";
 sendJson(r);Serial.printf("[R61 CLEAR] service 04 ACK=%d READBACK=%d; no repeat\n",int(ack),int(verified));
}
static void obdVin(){JsonDocument d;d["type"]="obd2_vin_result";ObdPacket p[12];size_t n=obdRequest(9,2,p,12);String vin;uint8_t seq=1;bool valid=n>0;for(size_t j=0;j<n&&valid;j++){if(p[j].len<4||p[j].data[2]!=seq++){valid=false;break;}for(size_t k=3;k<p[j].len;k++){char c=char(p[j].data[k]);if(c==0&&vin.length()==0)continue;if(!((c>='0'&&c<='9')||(c>='A'&&c<='Z'))||c=='I'||c=='O'||c=='Q'){valid=false;break;}vin+=c;}}valid=valid&&vin.length()==17;d["ok"]=valid;d["vin"]=valid?vin:String("");if(!valid)d["error"]="VIN not supported or incomplete";sendJson(d);}
static uint32_t fpR56ReadBitmap(uint8_t base){ObdPacket p[1];if(!obdRequest(1,base,p,1)||p[0].len!=6)return 0;return (uint32_t(p[0].data[2])<<24)|(uint32_t(p[0].data[3])<<16)|(uint32_t(p[0].data[4])<<8)|p[0].data[5];}
static void obdLiveTick(){
 unsigned k=0;bool found=false;
 for(unsigned i=0;i<FP_R56_PID_COUNT;i++){k=obdSlot++%FP_R56_PID_COUNT;if(obdPidSupported(fpR56Pids[k].pid)){found=true;break;}}
 if(!found){obd2LiveActive=false;return;}
 const auto& spec=fpR56Pids[k];ObdPacket p[1];float v=0;bool ok=obdRequest(1,spec.pid,p,1)&&fpR56DecodePid(spec,p[0].data,p[0].len,v);
 JsonDocument d;d["type"]="obd2_live_data";d["protocol"]=obdName();d["timestampMs"]=millis();d["sampleSeq"]=++obdSampleSeq;d["streamId"]=obdSession;d["pid"]=spec.pid;d["ok"]=ok;
 if(ok){obdMisses=0;obdLiveValues[k]=v;obdFieldMs[k]=millis();obdLiveMask|=uint16_t(1u<<k);d["updatedField"]=spec.key;}
 else{obdLiveMask&=uint16_t(~(1u<<k));++obdMisses;d["gap"]=true;}
 JsonArray fields=d["availableFields"].to<JsonArray>();JsonArray missing=d["unavailableFields"].to<JsonArray>();JsonObject ages=d["fieldAgeMs"].to<JsonObject>();
 for(unsigned i=0;i<FP_R56_PID_COUNT;i++){const char* key=fpR56Pids[i].key;if((obdLiveMask&(1u<<i))&&uint32_t(millis()-obdFieldMs[i])<=10000U){if(fpR56Pids[i].pid==0x1F)d[key]=unsigned(obdLiveValues[i]);else d[key]=obdLiveValues[i];fields.add(key);ages[key]=uint32_t(millis()-obdFieldMs[i]);}else missing.add(key);}
 if(ok)sendJson(d); // no synthetic zero or gap frame sent to legacy live parser
 if(obdMisses>=3){obdStop();JsonDocument e;e["type"]="obd2_connect_result";e["ok"]=false;e["protocol"]="NONE";e["error"]="OBD monitor lost";sendJson(e);}
}

// V31: Yamaha diagnostic connection probe, from RevMap R4 section 8.
// This is NOT a Yamaha programming, security, CO, or sensor decoding backend.
struct FPYmhProbe { const char* name; uint8_t bytes[6]; uint8_t size; };
static const FPYmhProbe FP_YMH_PROBES[] = {
    {"ISO FastInit", {0x81,0x12,0xF1,0x81,0x05},5},
    {"2PH0 StartComm", {0x81,0x10,0xF0,0x81,0x02},5},
    {"XMAX Functional", {0xC1,0x33,0xF0,0x81,0x65},5},
    {"Sanyo 0x11", {0x81,0x11,0xF1,0x81,0x04},5},
    {"Yamaha Broadcast", {0x81,0x00,0xF1,0x81,0xF3},5},
    {"Direct Session", {0x82,0x12,0xF1,0x10,0x81,0x16},6},
    {"Canonical Session", {0x82,0x10,0xF0,0x10,0x83,0x15},6}
};
struct FPYmhReply { uint8_t source=0; size_t offset=0,length=0; };
static bool fpYmhParseReply(const uint8_t* raw,size_t n,const FPYmhProbe& req,FPYmhReply& out){
    // Require a complete, checksummed KWP frame addressed to the tester.
    // Physical target must match; functional/broadcast may return another ECU address.
    bool found=false;
    for(size_t i=0;i+5<=n;++i){
        const uint8_t* f=raw+i;
        if((f[0]&0x80)==0 || f[1]!=req.bytes[2])continue;
        const bool functional=(req.bytes[0]&0x40)!=0||req.bytes[1]==0;
        if(f[2]==0||f[2]==0xF0||f[2]==0xF1||(!functional&&f[2]!=req.bytes[1]))continue;
        size_t h=3,l=f[0]&0x3F;
        if(!l){h=4;l=f[3];}
        if(!l||h+l+1>n-i)continue;
        size_t total=h+l+1;uint8_t sum=0;for(size_t j=0;j<total-1;++j)sum+=f[j];
        if(sum!=f[total-1]||f[h]!=uint8_t(req.bytes[3]+0x40))continue;
        // StartCommunication carries key bytes; session mode must match request.
        if(req.bytes[3]==0x81&&l<3)continue;
        if(req.bytes[3]==0x10&&(l<2||f[h+1]!=req.bytes[4]))continue;
        if(found&&out.source!=f[2])return false; // ambiguous functional response
        out.source=f[2];out.offset=i;out.length=total;found=true;i+=total-1;
    }
    return found;
}
static bool fpYmhConnected=false;
enum class FPYmhMode : uint8_t { Off, FI, KWP };
static FPYmhMode fpYmhMode=FPYmhMode::Off;
static uint8_t fpYmhTarget=0,fpYmhTester=0;
static bool fpYmhSessionReady=false;
static unsigned fpFiFailures=0;
// R6: diagnostic ownership separate from monitor ownership.
static bool fpR6DiagActive=false;
// R50: direct DIAG arm; wait cooperatively for a valid ECU boot reply.
static bool fpR50DiagArmed=false;
static bool fpR51Generic=false, fpR51BootAck=false;
static uint32_t fpR51AckMs=0;
static bool fpR56DiagIntent=false; // explicit ymh_diag_enter only; cleared by stop/new link
// R56: legacy APK may stop an old stream before starting its selected page.
// A recent boot ACK is a passive handoff ticket, not permission to poll ECU.
// Only a subsequent explicit feature command may consume it.
static constexpr uint32_t FP_R56_HANDOFF_MS=15000U;
static bool fpR56TicketFresh(bool ack,uint32_t now,uint32_t at,bool sameLink,bool safe){
    return ack && sameLink && safe && uint32_t(now-at)<FP_R56_HANDOFF_MS;
}
// R53: DIAG only, two key-on phases separated by a quiet 5-second interval.
static bool fpR53OffDelay=false, fpR53SecondBoot=false;
static uint32_t fpR53OffStarted=0;
static constexpr uint32_t FP_R53_OFF_MS=5000U;
static uint32_t fpR50NextProbeUs=0;
static uint32_t fpR58FiStarted=0;
static uint8_t fpR6Page=0,fpR6Group=0,fpR6Nav=0;
static bool fpR6NavPending=false;
// R54 ENTER: request next confirmed read-only sample, not MODE/actuator.
static bool fpR54DetailPending=false;
static uint32_t fpR6DiagEpoch=0,fpR6LastPoll=0;
static bool fpR6NeedsCycle=false;
// CO requested by APK, but ECU-specific write protocol remains unverified.
static bool fpR22CoPending=false;
// R55 CO MENU PROBE CORE BEGIN
// Candidate only: SMAX 15384 baud initial DIAG menu + a different Yamaha
// dash bridge at 16040 baud reports C0/C1 and CD as ENTER. Not validated on 2PV0.
struct FPR55CoProbe {
    enum Phase : uint8_t { Idle, Hold, ReleaseD0, SelectCO, PollCO, ReleaseCO, EnterC1, PollC1, Done, Failed };
    Phase phase=Idle;
    unsigned count=0, hold=0, waitAt=0, ff=0;
    void start(){*this=FPR55CoProbe{};phase=Hold;}
    bool active() const {return phase>=Hold&&phase<=PollC1;}
    uint8_t command() const {
        switch(phase){case Hold:return 0xCE;case SelectCO:return 0xCB;case EnterC1:return 0xCD;default:return 0xCA;}
    }
    void step(Phase p){phase=p;count=0;}
    void consume(bool valid,const uint8_t* f){
        if(!active())return;
        if(!valid||!f||uint8_t(f[0]+f[1]+f[2]+f[3])!=f[4]||f[0]||f[1]){step(Failed);return;}
        const bool d0=f[2]==0x40&&f[3]==0xD0;
        const bool c0=f[2]==0x40&&f[3]==0xC0;
        const bool c1=f[2]==0x40&&f[3]==0xC1;
        ++count;
        switch(phase){
        case Hold:
            ++hold;
            if(f[2]==0x80&&f[3]==0){if(!waitAt)waitAt=hold;}
            else if(f[2]==0x40&&f[3]==0xFF&&!waitAt){if(++ff>=32)step(Failed);}
            else if(d0&&waitAt){if(hold-waitAt>=128U)step(ReleaseD0);}
            else step(Failed);
            if(phase==Hold&&(hold>=256U||(!waitAt&&hold>=128U)))step(Failed);
            break;
        case ReleaseD0: if(d0)step(SelectCO);else step(Failed);break;
        case SelectCO: case PollCO:
            if(c0)step(ReleaseCO);
            else if(d0&&count<32U){if(phase==SelectCO)phase=PollCO;}
            else step(Failed);
            break;
        case ReleaseCO: if(c0)step(EnterC1);else step(Failed);break;
        case EnterC1: case PollC1:
            if(c1)step(Done);
            else if(c0&&count<32U){if(phase==EnterC1)phase=PollC1;}
            else step(Failed);
            break;
        default:step(Failed);break;
        }
    }
};
// R55 CO MENU PROBE CORE END
static FPR55CoProbe fpR55CoProbe;
static bool fpR55CoBenchEnabled=false; // explicit local opt-in per boot; not a production CO backend
static uint32_t fpR55CoLastUs=0;

static uint32_t fpR22LiveSeq=0,fpR22LiveSession=0;
static void fpR22CoBlocked(const char* action){
 JsonDocument d;d["type"]="ymh_co_result";d["ok"]=false;d["action"]=action;d["coSupported"]=false;d["valueKnown"]=false;d["message"]="CO protocol not validated; no ECU command sent";sendJson(d);
}
// R5: legacy APK dispatches Yamaha state through type=status, not connect_result.
static void fpYmhStatus(const char* state){
    JsonDocument d; d["type"]="status"; d["status"]=state; d["message"]=state; sendJson(d);
}
// SMAX FI reference mapping, candidate only on 2PV0; not physical model ID.
struct FPR5FiSample { unsigned rpm; int ect; uint8_t dtc, opaque; };
static bool fpR5DecodeFi(const uint8_t* f, FPR5FiSample& v){
    if(!f || uint8_t(f[0]+f[1]+f[2]+f[3])!=f[4] || !(f[0]|f[1]|f[2]|f[3]|f[4]) || (f[0]==0 && f[1]==0 && f[2]==0x40))return false;
    v.rpm=unsigned(f[0])*50U; v.ect=int(f[3])-30; v.dtc=f[2]&0x7F; v.opaque=f[1];return true;
}
static bool fpR5Refresh(uint8_t (&f)[5]);
static void fpYmhStop(){fpR56DiagIntent=false;fpR55CoProbe=FPR55CoProbe{};fpR53OffDelay=false;fpR53SecondBoot=false;fpR50DiagArmed=false;fpR51Generic=false;fpR51BootAck=false;fpR22CoPending=false;if(fpR6DiagActive)fpR6NeedsCycle=true;fpR6DiagActive=false;fpR6Page=fpR6Group=fpR6Nav=0;fpR6NavPending=false;fpR54DetailPending=false;fpYmhConnected=false;ymhLiveActive=false;fpYmhMode=FPYmhMode::Off;fpYmhSessionReady=false;fpFiFailures=0;}
// R4 FI reference: exact echo + five-byte SUM8 payload. No correction of corrupt bytes.
static bool fpFiExchange(uint8_t cmd,uint8_t (&out)[5],bool &status40,bool verbose){
    status40=false;
    if((cmd!=0xFD && cmd!=0x01 && cmd!=0xCE && cmd!=0xCA && cmd!=0xCB && cmd!=0xCC)||YamahaKLineSerial.available()||digitalRead(KLINE_RX_PIN)!=HIGH)return false;
    if(fpLedYmhWrite(&cmd,1)!=1)return false;
    YamahaKLineSerial.flush();
    uint8_t raw[32];size_t n=0;bool overflow=false;
    const uint32_t at=micros();
    while(uint32_t(micros()-at)<15000U){
        while(YamahaKLineSerial.available()){
            int v=fpLedYmhRead();if(v<0)break;
            if(n==sizeof(raw)){overflow=true;break;}raw[n++]=uint8_t(v);
        }
        if(overflow)break;
        delayMicroseconds(100);
    }
    if(verbose)Serial.printf("[FI RX] CMD=%02X RAW=%s\n",cmd,encodeHex(raw,n).c_str());
    if(overflow||n!=6||raw[0]!=cmd)return false;
    const uint8_t *f=raw+1;
    if(uint8_t(f[0]+f[1]+f[2]+f[3])!=f[4])return false;
    const bool zero=!(f[0]|f[1]|f[2]|f[3]|f[4]);
    status40=cmd==0xFD && f[0]==0 && f[1]==0 && f[2]==0x40 && f[3]==0 && f[4]==0x40;
    if(cmd==0xFD ? !zero : (cmd==0x01 && (zero || (f[0]==0 && f[1]==0 && f[2]==0x40))))return false;
    memcpy(out,f,5);return true;
}
static bool fpFiMonitor(uint8_t (&out)[5],bool verbose=false){bool marker=false;return fpFiExchange(0x01,out,marker,verbose);}
static bool fpR5Refresh(uint8_t (&f)[5]){
    const uint32_t epoch=fpBtEpoch.load(std::memory_order_relaxed);
    for(unsigned i=0;i<3;++i){
        if(fpBtEpoch.load(std::memory_order_relaxed)!=epoch)return false;
        unsigned stale=0;while(YamahaKLineSerial.available()&&stale<64){fpLedYmhRead();++stale;}
        if(stale)Serial.printf("[FI STALE] bytes=%u\n",stale);
        if(!YamahaKLineSerial.available()&&fpFiMonitor(f))return true;
        delay(20);
    }return false;
}
// R17: FI evidence is distinct from model identity and from no response.
static bool fpR17FiEvidence=false;
static bool fpFiProbe(uint32_t baud=15384,bool diagOnly=false,uint32_t windowMs=8000U){
    fpR17FiEvidence=false;
    fpYmhStop();YamahaKLineSerial.end();fpKlineIdlePins(KLINE_TX_PIN,KLINE_RX_PIN);
    YamahaKLineSerial.begin(baud,SERIAL_8N1,KLINE_RX_PIN,KLINE_TX_PIN,false);
    Serial.printf("[FI ARM] UART2 BAUD=%lu POWER_CYCLE_NOW WINDOW_MS=%lu\n",(unsigned long)baud,(unsigned long)windowMs);
    const uint32_t epoch=fpBtEpoch.load(std::memory_order_relaxed), at=millis();
    unsigned attempts=0;uint8_t f[5];
    while(uint32_t(millis()-at)<windowMs){
        if(fpBtEpoch.load(std::memory_order_relaxed)!=epoch)return false;
        const uint32_t start=millis();unsigned stale=0;
        while(YamahaKLineSerial.available()&&stale++<64)fpLedYmhRead();
        if(YamahaKLineSerial.available())break;
        if(digitalRead(KLINE_RX_PIN)==HIGH){
            delayMicroseconds(300);
            if(digitalRead(KLINE_RX_PIN)==HIGH){
                bool marker=false;++attempts;
                if(fpFiExchange(0xFD,f,marker,attempts<=3)){
                    fpR17FiEvidence=true;
                    if(diagOnly){fpYmhMode=FPYmhMode::FI;fpR6NeedsCycle=true;Serial.println("[R8 DIAG] Fresh FD ACK; no 01 sent");return true;}
                    Serial.println("[FI] FD ACK candidate; checking two monitor replies");
                    if(fpFiMonitor(f,true)&&fpFiMonitor(f,true)&&fpBtEpoch.load(std::memory_order_relaxed)==epoch){
                        fpYmhMode=FPYmhMode::FI;fpYmhConnected=true;fpR6NeedsCycle=false;
                        Serial.println("[FI CONNECT OK] MONITOR_01 ID_UNVERIFIED");return true;
                    }
                    break;
                }
                if(marker){fpR17FiEvidence=true;Serial.println("[FI] FD STATUS 4000 NOT ACK; power cycle required");break;}
            }
        }
        while(uint32_t(millis()-start)<50U){if(fpBtEpoch.load(std::memory_order_relaxed)!=epoch)return false;delay(1);}
    }
    Serial.printf("[FI FAIL] attempts=%u; power cycle / check echo\n",attempts);return false;
}
// Only source-supported read-only KWP requests. Strict addressed reply and additive checksum.

// R6 DIAG: source R136/R140 + SMAX FI state diagram. Candidate on 2PV0.
// Engine OFF, bench only; no actuator, reset, erase or CO operations.
static bool fpR6Guard(){return (!fpR60Owner||fpR60LocalLink())&&!isUploading&&!fpWaitWrite&&!fpRecoveryRequired&&!fpAwaitReconnect && fpBtEpoch.load(std::memory_order_relaxed)==fpR6DiagEpoch;}
static bool fpR56HandoffReady(){
    return fpYmhMode==FPYmhMode::FI && !fpR50DiagArmed && !fpR6DiagActive && !fpR22CoPending && !ymhLiveActive &&
        fpR56TicketFresh(fpR51BootAck,millis(),fpR51AckMs,SerialBT.hasClient()&&fpBtEpoch.load(std::memory_order_relaxed)==fpR6DiagEpoch,fpR6Guard());
}
static bool fpR56StopHandoff(){
    if(!fpR56HandoffReady())return false;
    // STOP ends streaming/ownership. Retain only ACK evidence for a subsequent explicit start.
    fpYmhConnected=false;ymhLiveActive=false;
    Serial.println("[R56 SYNC] STOP accepted; passive FI ACK retained temporarily; NO ECU TX");
    return true;
}
static void fpR56ExpireHandoff(){
    if(fpR51BootAck && !fpR56HandoffReady()){
        fpYmhStop();fpR6NeedsCycle=true;
        Serial.println("[R56 SYNC] FI ACK handoff expired/invalid; fresh connection required");
        if(SerialBT.hasClient())fpYmhStatus("ymh_disconnected");
    }
}
// R8: bounded diagnostic trace, static storage; no logging inside entry sequence.
struct FPR8Trace { uint32_t start,period,txUs,firstUs,totalUs; uint8_t cmd,n,raw[16]; const char* result; };
static FPR8Trace fpR8Trace[352];
static unsigned fpR8TraceCount=0;
static bool fpR8Recording=false;
static uint32_t fpR8Previous=0;
static void fpR8Dump(){
    fpR8Recording=false;
    for(unsigned i=0;i<fpR8TraceCount;++i){const auto &t=fpR8Trace[i];
        Serial.printf("[R10 TRACE] N=%u TX=%02X RAW=%s RESULT=%s PERIOD_US=%lu TX_US=%lu FIRST_RX_US=%lu TOTAL_US=%lu\n",i+1,unsigned(t.cmd),encodeHex(t.raw,t.n).c_str(),t.result,(unsigned long)t.period,(unsigned long)t.txUs,(unsigned long)t.firstUs,(unsigned long)t.totalUs);
    }
    fpR8TraceCount=0;
}
static void fpR6DiagFail(const char* why){
    const bool allowRetry=fpR56DiagIntent&&SerialBT.hasClient()&&fpR6Guard();
    fpYmhStop();fpR56DiagIntent=allowRetry;fpR6NeedsCycle=true;fpR8Dump();
    Serial.printf("[R10 DIAG FAIL] %s POWER_CYCLE_REQUIRED\n",why);
    JsonDocument r;r["type"]="error";r["cmd"]="ymh_diag_enter";r["ok"]=false;r["message"]=why;r["powerCycleRequired"]=true;sendJson(r);fpYmhStatus("ymh_diag_failed");fpYmhStatus("ymh_disconnected");
}
static bool fpR6ReadPage(uint8_t p){return p>=1&&p<=9;}
static const char* fpR6PageName(uint8_t p){switch(p){case 1:return "TPS (candidate)";case 3:return "Intake pressure (candidate)";case 5:return "IAT (candidate)";case 6:return "ECT (candidate)";case 7:return "Speed (candidate)";case 8:return "Lean sensor (candidate)";case 9:return "Battery (candidate)";default:return "Raw diagnostic";}}
static bool fpR6Exchange(uint8_t cmd,uint8_t (&f)[5],bool trace){
    FPR8Trace t{};t.cmd=cmd;t.result="NOT_SENT";t.firstUs=UINT32_MAX;
    t.start=micros();t.period=fpR8Previous?uint32_t(t.start-fpR8Previous):0;fpR8Previous=t.start;
    auto finish=[&](const char* result,bool ok){t.result=result;t.totalUs=uint32_t(micros()-t.start);
        if(fpR8Recording && fpR8TraceCount<352)fpR8Trace[fpR8TraceCount++]=t;
        else if(trace&&!fpR8Recording)Serial.printf("[R10 DIAG RX] TX=%02X RAW=%s RESULT=%s\n",unsigned(cmd),encodeHex(t.raw,t.n).c_str(),result);
        return ok;};
    const bool coEnter=cmd==0xCD&&fpR55CoBenchEnabled&&fpR22CoPending&&fpR55CoProbe.phase==FPR55CoProbe::EnterC1;
    if(!fpR6Guard() || (cmd!=0xFD&&cmd!=0xCE&&cmd!=0xCA&&cmd!=0xCB&&cmd!=0xCC&&!coEnter))return finish("GUARD",false);
    // Do not discard stale bytes and then transmit into an unknown frame.
    if(YamahaKLineSerial.available()){
        while(YamahaKLineSerial.available()&&t.n<sizeof(t.raw)){int v=fpLedYmhRead();if(v<0)break;t.raw[t.n++]=uint8_t(v);}
        return finish("STALE_NO_TX",false);
    }
    if(digitalRead(KLINE_RX_PIN)!=HIGH)return finish("RX_BUSY_NO_TX",false);
    const uint32_t at=micros();
    if(fpLedYmhWrite(&cmd,1)!=1 || uart_wait_tx_done(UART_NUM_2,pdMS_TO_TICKS(10))!=ESP_OK)return finish("TX_FAIL",false);
    t.txUs=uint32_t(micros()-at);
    while(uint32_t(micros()-at)<15000U){
        if(!fpR6Guard())return finish("GUARD_CHANGED",false);
        while(YamahaKLineSerial.available()){
            int v=fpLedYmhRead();if(v<0)break;
            if(t.n==sizeof(t.raw))return finish("OVERFLOW",false);
            if(!t.n)t.firstUs=uint32_t(micros()-at);
            t.raw[t.n++]=uint8_t(v);
        }
        delayMicroseconds(50);
    }
    if(t.n!=6||t.raw[0]!=cmd)return finish(t.n==1&&t.raw[0]==cmd?"ECHO_ONLY":"LENGTH_OR_ECHO",false);
    const uint8_t* p=t.raw+1;
    if(uint8_t(p[0]+p[1]+p[2]+p[3])!=p[4])return finish("SUM8_FAIL",false);
    memcpy(f,p,5);return finish("SUM8_OK",true);
}
// R7: FF is a checksum-valid marker of unknown meaning, NOT a DIAG ACK.
enum class FPR7Kind : uint8_t { Invalid, Wait, MarkerFF, ReadyD0, Page, Data };
static FPR7Kind fpR7Classify(const uint8_t* f, size_t n){
    if(!f || n!=5 || uint8_t(f[0]+f[1]+f[2]+f[3])!=f[4] || f[0] || f[1]) return FPR7Kind::Invalid;
    if(f[2]==0x40 && f[3]==0xFF) return FPR7Kind::MarkerFF;
    if(f[2]==0x80 && f[3]==0) return FPR7Kind::Wait;
    if(f[2]==0x40 && f[3]==0xD0) return FPR7Kind::ReadyD0;
    if(f[2]==0x40 && f[3]>=1 && f[3]<=9) return FPR7Kind::Page;
    if(f[2]==0) return FPR7Kind::Data;
    return FPR7Kind::Invalid;
}
static bool fpR6Tag(const uint8_t* f){return f[0]==0&&f[1]==0&&f[2]==0x40;}
static bool fpR6Data(const uint8_t* f){return f[0]==0&&f[1]==0&&f[2]==0;}
// R21: SMAX reference conversions only; never promote to verified 2PV0 mapping.
static bool fpR21DiagValue(uint8_t page,uint8_t raw,float& value,const char*& unit){
    switch(page){
      case 1: value=raw/2.06f;unit="deg";return true;
      case 3: value=raw/2.02f;unit="kPa";return true;
      case 5: case 6: value=int(raw)-30;unit="C";return true;
      case 8: value=raw*0.02f;unit="V";return true;
      case 9: value=raw*0.073f;unit="V";return true;
      default:return false; // D07 needs pulse timing and vehicle calibration.
    }
}
static void fpR6Emit(const uint8_t* f){
    JsonDocument d;d["type"]="ymh_diag_data";d["dcode"]=fpR6Page;d["name"]=fpR6PageName(fpR6Page);d["value"]=unsigned(f[3]);d["unit"]="raw";d["raw"]=encodeHex(f,5);d["ok"]=true;d["sensorMapVerified"]=false;d["identityVerified"]=false;d["isActuator"]=false;d["isSwitch"]=false;d["switchLabel"]="";
    d["rawValue"]=unsigned(f[3]);d["mapping"]="SMAX_REFERENCE_CANDIDATE";
    float value=0;const char* unit="raw";
    if(fpR21DiagValue(fpR6Page,f[3],value,unit)){
        d["value"]=value;d["unit"]=unit;d["candidateValue"]=value;d["candidateUnit"]=unit;
    }
    sendJson(d);
}
// R50: configure UART before ignition; no monitor 01 and no forced OFF delay.
// No ignition-sense input exists in this source: FD ACK is communication
// evidence, not physical key position. Bounded probe per loop, until cancel.
static bool fpR50ArmBoot(){
    YamahaKLineSerial.end();fpKlineIdlePins(KLINE_TX_PIN,KLINE_RX_PIN);
    YamahaKLineSerial.begin(15384,SERIAL_8N1,KLINE_RX_PIN,KLINE_TX_PIN,false);
    uint32_t actual=0;
    if(uart_get_baudrate(UART_NUM_2,&actual)!=ESP_OK||actual<15380U||actual>15388U)return false;
    fpR8TraceCount=0;fpR8Previous=0;fpR8Recording=true;
    fpR50NextProbeUs=micros();fpR50DiagArmed=true;
    Serial.println("[R50 DIAG] ARMED; waiting for ECU FD ACK; no monitor 01");
    fpR58FiStarted=millis();
    fpYmhStatus("ymh_key_off"); // original APK maps this to HIDUPKAN KUNCI KONTAK
    Serial.println("[R58 FI] KEY ON wait: 30000 ms");
    return true;
}
// R10: R140 reference menu confirmation, candidate on 2PV0.
// Manual ignition only. Exact D0 required throughout the bounded second press.
struct FPR10Confirm {
    enum Phase : uint8_t { Release, Confirm, Poll, Done, Failed };
    Phase phase=Release;
    unsigned release=0,confirm=0,poll=0;
    const char* reason="IN_PROGRESS";
    uint8_t command() const {return phase==Confirm?0xCE:0xCA;}
    bool active() const {return phase!=Done&&phase!=Failed;}
    void consume(FPR7Kind kind,uint8_t code){
        if(!active())return;
        if(kind==FPR7Kind::Page && code==1){phase=Done;reason="D01_TAG";return;}
        if(kind!=FPR7Kind::ReadyD0){phase=Failed;reason="Unexpected confirmation frame";return;}
        switch(phase){
            case Release: if(++release>=8U)phase=Confirm;break;
            case Confirm: if(++confirm>=8U)phase=Poll;break;
            case Poll: if(++poll>=64U){phase=Failed;reason="D0 persists after second MODE";}break;
            default:break;
        }
    }
};
static void fpR50CompleteEntry(uint8_t (&f)[5]);
static void fpR55CoFinish(const char* why,bool c1Seen=false){
    fpYmhStop();fpR22CoPending=true;fpR6NeedsCycle=true;fpR8Dump();
    Serial.printf("[R55 CO] %s; C1=%d; NO CO ADJUST/SAVE TX\n",why,int(c1Seen));
    JsonDocument r;r["type"]="ymh_co_result";r["action"]="enter";r["ok"]=false;
    r["menuC1Seen"]=c1Seen;r["coSupported"]=false;r["valueKnown"]=false;
    r["powerCycleRequired"]=true;r["message"]=why;sendJson(r);
    fpYmhStatus("ymh_co_failed");
}
static void fpR55CoTick(){
    if(!fpR55CoProbe.active())return;
    if(!fpR60DiagLink()||!fpR6Guard()||!fpR55CoBenchEnabled){fpYmhStop();fpR6NeedsCycle=true;fpR8Recording=false;return;}
    if(uint32_t(micros()-fpR55CoLastUs)<15000U)return;
    fpR55CoLastUs=micros();uint8_t f[5]{};
    const uint8_t tx=fpR55CoProbe.command();
    const bool valid=fpR6Exchange(tx,f,false);
    if(!fpR60DiagLink()||!fpR6Guard()){fpYmhStop();fpR6NeedsCycle=true;fpR8Recording=false;return;}
    fpR55CoProbe.consume(valid,f);
    if(fpR55CoProbe.phase==FPR55CoProbe::Done){fpR55CoFinish("Candidate C1 menu seen; CO value format and adjustment not verified",true);return;}
    if(fpR55CoProbe.phase==FPR55CoProbe::Failed)fpR55CoFinish("CO menu probe stopped: unexpected response or bounded retry exhausted");
}
// User-operated key cycle: no physical ignition sense is available.
// Keep the existing arm flag set for command exclusion and cancellation.
static void fpR53BeginOffDelay(){
    fpR51Generic=false;fpR51BootAck=false;fpYmhConnected=false;
    fpR6NeedsCycle=true;fpR53SecondBoot=false;fpR53OffDelay=true;
    fpR50DiagArmed=true;fpR8Recording=false;
    YamahaKLineSerial.end();fpKlineIdlePins(KLINE_TX_PIN,KLINE_RX_PIN);
    Serial.println(fpR22CoPending?"[R55 CO] FIRST FD ACK; KEY OFF requested; 5000 ms quiet interval":"[R53 DIAG] FIRST FD ACK; KEY OFF requested; 5000 ms quiet interval");
    fpYmhStatus("ymh_key_on"); // legacy APK: MATIKAN KUNCI KONTAK
    fpR53OffStarted=millis();
}
static void fpR55CoEnter(){
    fpR60FiLabel="SETTING CO";fpR56ExpireHandoff();
    if(fpR22CoPending){if(!fpR50DiagArmed&&!fpR55CoProbe.active()){fpR22CoBlocked("enter");fpYmhStatus("ymh_co_failed");}return;}
    if(!fpR60DiagLink()||isUploading||fpWaitWrite||fpRecoveryRequired||fpAwaitReconnect||fpR6DiagActive||fpR53OffDelay||fpR53SecondBoot||(fpR50DiagArmed&&!fpR51Generic)){
        fpR22CoBlocked("enter_busy");fpYmhStatus("ymh_co_failed");return;
    }
    if(!fpR55CoBenchEnabled){
        fpYmhStop();fpR22CoPending=true;fpR6NeedsCycle=true;
        Serial.println("[R55 CO] Bench probe disabled. Local Serial: YM CO PROBE ON. No CO ECU TX.");
        fpR22CoBlocked("enter_bench_opt_in_required");fpYmhStatus("ymh_co_failed");return;
    }
    if(fpR56HandoffReady()){
        fpR22CoPending=true;ymhLiveActive=false;fpR53BeginOffDelay();return;
    }
    if(fpR50DiagArmed&&fpR51Generic){fpR22CoPending=true;fpR51Generic=false;return;}
    if(fpYmhConnected){fpR22CoBlocked("enter_requires_fresh_boot");fpYmhStatus("ymh_co_failed");return;}
    hondaLiveActive=false;hondaDiagSensorActive=false;autoMapActive=false;fpR51ObdCancel();obdStop();fpYmhStop();
    detectedEcuId="";binUploadVerified=false;fpR22CoPending=true;
    fpR6DiagEpoch=fpBtEpoch.load(std::memory_order_relaxed);
    if(!fpR50ArmBoot())fpR55CoFinish("CO first UART initialization failed");
}
static void fpR6DiagEnter(){
    fpR60FiLabel="DIAGNOSTIC";fpR56ExpireHandoff();
    if(fpR22CoPending){fpR22CoBlocked("stop_co_before_diag");return;}
    if(fpR6DiagActive){fpR56DiagIntent=true;fpYmhStatus("ymh_diag_entered");return;}
    if(fpR50DiagArmed){
        fpR56DiagIntent=true;
        if(fpR53OffDelay||fpR53SecondBoot)return; // duplicate DIAG must not restart cycle
        fpR51Generic=false;return; // explicit DIAG selected during first wait
    }
    // Legacy APK sends the feature command only after generic connect success.
    if(fpR56HandoffReady()){
        fpR56DiagIntent=true;fpR53BeginOffDelay();return;
    }
    if(!fpR60DiagLink()||isUploading||fpWaitWrite||fpRecoveryRequired||fpAwaitReconnect){fpYmhStatus("ymh_diag_failed");return;}
    if(fpYmhConnected){
        JsonDocument r;r["type"]="error";r["cmd"]="ymh_diag_enter";r["ok"]=false;
        r["message"]="Stop monitor, switch ignition OFF, then arm DIAG before key ON";r["powerCycleRequired"]=true;
        fpYmhStop();fpR6NeedsCycle=true;sendJson(r);fpYmhStatus("ymh_diag_failed");return;
    }
    hondaLiveActive=false;hondaDiagSensorActive=false;autoMapActive=false;fpR51ObdCancel();obdStop();fpYmhStop();detectedEcuId="";binUploadVerified=false;
    fpR6DiagEpoch=fpBtEpoch.load(std::memory_order_relaxed);fpR56DiagIntent=true;
    if(!fpR50ArmBoot())fpR6DiagFail("DIAG UART initialization failed");
}
static void fpR50CompleteEntry(uint8_t (&f)[5]){
    // Reference: CE until WAIT, then 128 periods, D0, then CA only.
    unsigned waitAt=0,ffCount=0,d0Count=0;bool ready=false,tag=false;
    for(unsigned i=1;i<=256;++i){
        if(!fpR6Exchange(0xCE,f,false)){fpR6DiagFail("MODE transport/checksum invalid");return;}
        const auto kind=fpR7Classify(f,5);
        if(kind==FPR7Kind::Page && f[3]==1){tag=true;break;}
        if(kind==FPR7Kind::MarkerFF && !waitAt){++ffCount;if(ffCount>=32)break;}
        else if(kind==FPR7Kind::Wait){if(!waitAt)waitAt=i;}
        else if(kind==FPR7Kind::ReadyD0){++d0Count;if(waitAt && i-waitAt>=128U){ready=true;break;}}
        else {fpR6DiagFail("Unexpected MODE frame");return;}
        if(!waitAt && i>=128)break;
    }
    if(!tag&&!ready){Serial.printf("[R10 HOLD END] FF=%u D0=%u WAIT_AT=%u\n",ffCount,d0Count,waitAt);fpR6DiagFail("DIAG entry not confirmed; capture OEM tool required if repeated");return;}
    // R9 log: WAIT x31, D0 x98, CA x64 still D0. The hold counter
    // already satisfied i-waitAt>=128; preserve that working sequence.
    // R140 candidate: release, one short second MODE, then release/poll.
    // Never send MODE once D01 or any other unexpected page/data appears.
    FPR10Confirm menu;
    if(!tag){
        while(menu.active()){
            if(!fpR6Exchange(menu.command(),f,false)){fpR6DiagFail("Confirmation transport/checksum invalid");return;}
            menu.consume(fpR7Classify(f,5),f[3]);
        }
        tag=menu.phase==FPR10Confirm::Done;
        if(!tag){fpR6DiagFail(menu.reason);return;}
    }
    // Require actual data after D01, release MODE immediately with CA.
    if(!fpR6Exchange(0xCA,f,false)||fpR7Classify(f,5)!=FPR7Kind::Data){fpR6DiagFail("D01 tag seen but first data not confirmed");return;}
    fpR8Recording=false;
    fpR6DiagActive=true;fpYmhConnected=true;fpR6Page=1;fpR6Group=1;fpR6Nav=0;fpR6LastPoll=micros()-15000U;currentYmhDCode=1;
    Serial.printf("[R10 DIAG] D01 TAG AND DATA VALID RELEASE=%u CONFIRM=%u POLL=%u RAW=%s\n",menu.release,menu.confirm,menu.poll,encodeHex(f,5).c_str());fpYmhStatus("ymh_diag_entered");fpR6Emit(f);
}
// Do not leave a pending CO/DIAG or connection owner after ignition timeout.
static void fpR58FiTimeout(){
    const bool generic=fpR51Generic, co=fpR22CoPending;
    const bool cycleRequired=fpR6NeedsCycle||fpR53SecondBoot;
    const bool retryDiag=fpR56DiagIntent&&!generic&&!co;
    fpYmhStop();fpR56DiagIntent=retryDiag;fpR6NeedsCycle=cycleRequired;
    fpR8Recording=false;fpR8TraceCount=0;
    YamahaKLineSerial.end();fpKlineIdlePins(KLINE_TX_PIN,KLINE_RX_PIN);
    const char* why="ECU tidak merespons dalam 30 detik. Silakan coba kembali.";
    Serial.println("[R58 FI] IGNITION TIMEOUT 30000 ms; standby released");
    if(generic){
        JsonDocument r;r["type"]="ymh_connect_result";r["ok"]=false;r["protocol"]="NONE";r["detectedProtocol"]="NONE";r["identityVerified"]=false;r["liveSupported"]=false;r["message"]=why;r["error"]=why;sendJson(r);
        fpYmhStatus("ymh_connect_failed");
    }else if(co){
        JsonDocument r;r["type"]="ymh_co_result";r["action"]="enter";r["ok"]=false;r["coSupported"]=false;r["valueKnown"]=false;r["message"]=why;sendJson(r);
        fpYmhStatus("ymh_co_failed");
    }else{
        JsonDocument r;r["type"]="error";r["cmd"]="ymh_diag_enter";r["ok"]=false;r["message"]=why;r["powerCycleRequired"]=cycleRequired;sendJson(r);
        fpYmhStatus("ymh_diag_failed");
    }
    // Existing APK connection state is also reset after feature failure.
    if(!generic)fpYmhStatus("ymh_disconnected");
}
static void fpR50DiagWaitTick(){
    if(!fpR50DiagArmed)return;
    if(!fpR60DiagLink()||!fpR6Guard()){fpYmhStop();fpR8Recording=false;return;}
    if(fpR53OffDelay){
        if(uint32_t(millis()-fpR53OffStarted)<FP_R53_OFF_MS)return;
        fpR53OffDelay=false;fpR53SecondBoot=true;
        Serial.println("[R53 DIAG] 5 s elapsed; arm second FD wait; KEY ON requested");
        if(!fpR50ArmBoot()){if(fpR22CoPending)fpR55CoFinish("CO second UART initialization failed");else fpR6DiagFail("Second DIAG UART initialization failed");}
        return;
    }
    if(fpR58WaitExpired(millis(),fpR58FiStarted)){fpR58FiTimeout();return;}
    if(int32_t(micros()-fpR50NextProbeUs)<0)return;
    fpR50NextProbeUs=micros()+15000U;
    if(YamahaKLineSerial.available()||digitalRead(KLINE_RX_PIN)!=HIGH){
        unsigned count=0;while(YamahaKLineSerial.available()&&count++<64)fpLedYmhRead();
        return;
    }
    if(fpR8TraceCount>=8)fpR8TraceCount=0;
    uint8_t f[5]{};
    const bool validAck=fpR6Exchange(0xFD,f,false)&&!(f[0]|f[1]|f[2]|f[3]|f[4]);
    if(!fpR60DiagLink()||!fpR6Guard()){fpYmhStop();fpR8Recording=false;return;}
    if(fpR58WaitExpired(millis(),fpR58FiStarted)){fpR58FiTimeout();return;}
    if(!validAck)return;
    // No delay/log/BT send between validated boot ACK and first MODE command.
    fpR50DiagArmed=false;fpYmhMode=FPYmhMode::FI;
    if(fpR51Generic){
        fpR51Generic=false;fpR51BootAck=true;fpR51AckMs=millis();fpR8Recording=false;
        fpYmhConnected=true;fpR6NeedsCycle=false;fpR17FiEvidence=true;
        Serial.println("[R56 SYNC] FD ACK valid; awaiting explicit LIVE/DIAG/CO command; no 01 sent");
        JsonDocument r;r["type"]="ymh_connect_result";r["ok"]=true;r["protocol"]="YAMAHA_FI";r["detectedProtocol"]="YAMAHA_FI";r["baud"]=15384;r["identityVerified"]=false;r["liveSupported"]=false;r["rawLiveSupported"]=false;r["sensorMapVerified"]=false;r["flashSupported"]=false;r["diagCandidate"]=true;r["bootAckOnly"]=true;r["message"]="FI boot ACK confirmed; feature session pending";sendJson(r);fpYmhStatus("ymh_connected");return;
    }
    if(!fpR53SecondBoot){fpR53BeginOffDelay();return;}
    fpR53SecondBoot=false;fpR6NeedsCycle=true;
    if(fpR22CoPending){
        if(!fpR55CoBenchEnabled){fpR55CoFinish("CO bench opt-in lost");return;}
        fpR55CoProbe.start();fpR55CoLastUs=micros()-15000U;fpR55CoTick();return;
    }
    fpR50CompleteEntry(f);
}
static void fpR6DiagTick(){
    if(!fpR6DiagActive)return;
    if(uint32_t(micros()-fpR6LastPoll)<15000U)return;
    fpR6LastPoll=micros();uint8_t f[5]{};const uint8_t cmd=fpR6Nav?fpR6Nav:0xCA;fpR6Nav=0;
    if(!fpR6Exchange(cmd,f,cmd!=0xCA)){fpR6DiagFail("DIAG response invalid or lost");return;}
    if(fpR6Tag(f)){
        if(!fpR6ReadPage(f[3])){fpR6DiagFail("Page outside read-only test range; power cycle");return;}
        fpR6NavPending=false;fpR6Page=f[3];currentYmhDCode=fpR6Page;fpR6Group=0;
        Serial.printf("[R10 DIAG TAG] D%02u\n",unsigned(fpR6Page));return;
    }
    if(!fpR6Data(f)||fpR6Group>=7){fpR6DiagFail("DIAG frame sequence invalid");return;}
    if(++fpR6Group==1){
        Serial.printf("[R10 DIAG DATA] D%02u RAW=%s\n",unsigned(fpR6Page),encodeHex(f,5).c_str());
        // Ignore samples while waiting for navigation to confirm a new tag.
        if(fpR6NavPending)return;
        if(fpR54DetailPending){
            fpR54DetailPending=false;
            Serial.printf("[R54 ENTER] D%02u %s RAW=%u; fresh sample, read-only\n",unsigned(fpR6Page),fpR6PageName(fpR6Page),unsigned(f[3]));
        }
        fpR6Emit(f);
    }
}
static void fpR6DiagButton(const String& key){
    if(key=="enter"){
        if(!fpR6DiagActive){
            if(fpR50DiagArmed&&!fpR51Generic&&!fpR22CoPending){
                Serial.println("[R56 SYNC] DIAG ENTER while already armed; no restart");return;
            }
            if(fpR56DiagIntent&&SerialBT.hasClient()&&fpR6Guard()&&!fpR22CoPending){
                Serial.println("[R56 SYNC] Explicit DIAG retry via Connect/ENTER");fpR6DiagEnter();return;
            }
            Serial.println("[R56 SYNC] Shared ENTER ignored without explicit DIAG selection");
            fpYmhStatus("ymh_diag_failed");return;
        }
        // Reuse the current CA polling sequence and existing APK data format.
        // If UP/DOWN is pending, wait for the next validated page and sample.
        fpR54DetailPending=true;
        Serial.printf("[R54 ENTER] refresh requested D%02u navPending=%u\n",unsigned(fpR6Page),unsigned(fpR6NavPending));
        return;
    }
    if(!fpR6DiagActive){fpYmhStatus("ymh_diag_failed");return;}
    // No wraparound from D01 or above D09; never emit MODE on active pages.
    if(!fpR6Nav&&!fpR6NavPending&&key=="up"&&fpR6Page<9){fpR54DetailPending=false;fpR6Nav=0xCB;fpR6NavPending=true;}
    else if(!fpR6Nav&&!fpR6NavPending&&key=="down"&&fpR6Page>1){fpR54DetailPending=false;fpR6Nav=0xCC;fpR6NavPending=true;}
    else {JsonDocument d;d["type"]="error";d["cmd"]="ymh_diag_cmd";d["ok"]=false;d["message"]="Navigation busy or outside D01-D09 test range";sendJson(d);}
}

static bool fpYmhKwpRead(uint8_t service,uint8_t param,uint8_t (&payload)[64],size_t &len){
    len=0;if(fpYmhMode!=FPYmhMode::KWP||!fpYmhConnected||YamahaKLineSerial.available())return false;
    if(!((service==0x10&&(param==0x83||param==0x81))||(service==0x21&&param==1)||(service==0x18&&param==0xFF)))return false;
    uint8_t tx[]={0x82,fpYmhTarget,fpYmhTester,service,param,0};
    for(unsigned i=0;i<5;i++)tx[5]+=tx[i];
    if(fpLedYmhWrite(tx,sizeof(tx))!=sizeof(tx))return false;
    YamahaKLineSerial.flush();uint8_t raw[320];size_t n=0;bool overflow=false;
    const uint32_t at=millis(),epoch=fpBtEpoch.load(std::memory_order_relaxed);
    while(uint32_t(millis()-at)<350U){
        if(fpBtEpoch.load(std::memory_order_relaxed)!=epoch)return false;
        while(YamahaKLineSerial.available()){int v=fpLedYmhRead();if(v<0)break;if(n==sizeof(raw)){overflow=true;break;}raw[n++]=uint8_t(v);}
        if(overflow)break;
        delay(1);
    }
    Serial.printf("[YMH KWP] TX=%s RX=%s\n",encodeHex(tx,6).c_str(),encodeHex(raw,n).c_str());
    if(overflow||n<6||memcmp(raw,tx,6))return false;
    bool found=false;
    for(size_t i=6;i+5<=n;){
        const uint8_t *f=raw+i;if(!(f[0]&0x80)||f[1]!=fpYmhTester||f[2]!=fpYmhTarget)return false;
        size_t h=3,l=f[0]&63;if(!l){h=4;l=f[3];}
        if(!l||l>64||h+l+1>n-i)return false;
        uint8_t sum=0;for(size_t j=0;j<h+l;j++)sum+=f[j];
        if(sum!=f[h+l])return false;
        if(f[h]==uint8_t(service+0x40)){
            if(found||((service==0x10||service==0x21)&&(l<2||f[h+1]!=param)))return false;
            memcpy(payload,f+h,l);len=l;found=true;
        }else if(f[h]==0x7F)return false;
        i+=h+l+1;
        if(i==n)return found;
        if(n-i<5)return false;
    }
    return false;
}
static bool fpYmhKwpReady(){
    if(fpYmhSessionReady)return true;
    uint8_t b[64];size_t n;
    fpYmhSessionReady=fpYmhKwpRead(0x10,0x83,b,n);
    if(!fpYmhSessionReady&&fpYmhTarget==0x10)fpYmhSessionReady=fpYmhKwpRead(0x10,0x81,b,n);
    return fpYmhSessionReady;
}
static void fpYmhLiveTick(){
    JsonDocument d;d["type"]="ymh_live_raw";d["identityVerified"]=false;d["sensorMapVerified"]=false;
    bool ok=false;
    if(fpYmhMode==FPYmhMode::FI){
        uint8_t f[5];FPR5FiSample v{};ok=fpR5Refresh(f)&&fpR5DecodeFi(f,v);
        if(ok){
            d["type"]="ymh_live_data";d["protocol"]="YAMAHA_FI";d["raw"]=encodeHex(f,5);
            d["rpm"]=v.rpm;d["ect"]=v.ect;d["dtc"]=v.dtc;
            d["dtcDesc"]=v.dtc==13?"MAP sensor circuit (T150 reference; candidate)":v.dtc==15?"TPS circuit (T150 reference; candidate)":"Candidate FI monitor code; model mapping unverified";
            d["dataQuality"]="reference_candidate";d["dtcRaw"]=f[2];
            d["rawRpm"]=f[0];d["rawEct"]=f[3];
            JsonArray missing=d["unavailableFields"].to<JsonArray>();
            const char* unavailable[]={"speed","iat","bat","tpsV","tpsP","o2","gear","inj","ign","angle","atm","map"};
            for(const char* key:unavailable)missing.add(key);
            d["opaque"]=v.opaque;d["mapping"]="SMAX_REFERENCE_CANDIDATE";
            JsonArray fields=d["availableFields"].to<JsonArray>();fields.add("rpm");fields.add("ect");fields.add("dtc");
        }
    }else if(fpYmhMode==FPYmhMode::KWP){uint8_t f[64];size_t n=0;ok=fpYmhKwpReady()&&fpYmhKwpRead(0x21,1,f,n);if(ok){d["protocol"]="KWP2000";d["raw"]=encodeHex(f,n);}}
    d["timestampMs"]=millis();d["sampleSeq"]=++fpR22LiveSeq;d["streamId"]=fpR22LiveSession;
    if(ok){fpFiFailures=0;d["ok"]=true;sendJson(d);}
    else {d["ok"]=false;d["gap"]=true;d["type"]="ymh_live_gap";sendJson(d);if(++fpFiFailures>=3){fpYmhStop();fpYmhStatus("ymh_disconnected");}}
}
// Collect candidate current codes only; no historical or clear command.
static void fpR5FiDtc(JsonDocument& d){
    bool seen[128]={};unsigned valid=0;const uint32_t epoch=fpBtEpoch.load(std::memory_order_relaxed);
    for(unsigned i=0;i<128;++i){
        if(!SerialBT.hasClient()||fpBtEpoch.load(std::memory_order_relaxed)!=epoch)break;
        uint8_t f[5];FPR5FiSample v{};if(!fpR5Refresh(f)||!fpR5DecodeFi(f,v))break;
        if(v.dtc) { seen[v.dtc]=true; }
        ++valid;
        delay(1);
    }
    d["samples"]=valid;d["complete"]=valid==128;d["ok"]=valid==128;d["candidateOnly"]=true;
    d["historyVerified"]=false;d["mapping"]="SMAX_REFERENCE_CANDIDATE";
    JsonArray codes=d["candidateCodes"].to<JsonArray>();for(unsigned i=1;i<128;++i)if(seen[i])codes.add(i);
    d["message"]=valid==128?"Current candidate codes only; history not read":"Incomplete scan; no DTC conclusion";
}

static bool fpYmhProbeConnection(const FPYmhProbe*& matched,FPYmhReply& reply){
    matched=nullptr;fpYmhStop();
    // Shared UART2; caller must stop other protocol streams first.
    Serial.printf("[YMH UART] UART2 RX=%d TX=%d 10400 8N1\n",YMH_KLINE_RX_PIN,YMH_KLINE_TX_PIN);
    YamahaKLineSerial.end();fpKlineIdlePins(YMH_KLINE_TX_PIN,YMH_KLINE_RX_PIN);delay(100);
    if(!fpKlineIdleOk(YMH_KLINE_RX_PIN,"YAMAHA WAKE"))return false;
    digitalWrite(YMH_KLINE_TX_PIN,LOW);delay(25);digitalWrite(YMH_KLINE_TX_PIN,HIGH);
    fpKlineBegin(YamahaKLineSerial,YMH_KLINE_RX_PIN,YMH_KLINE_TX_PIN);delay(20);
    const uint32_t epoch=fpBtEpoch.load(std::memory_order_relaxed);
    for(const auto& req:FP_YMH_PROBES){
        if(fpBtEpoch.load(std::memory_order_relaxed)!=epoch)return false;
        while(YamahaKLineSerial.available()) { YamahaKLineSerial.read(); }
        delay(5);
        Serial.println(String("[YMH TX] ")+req.name+" "+encodeHex(req.bytes,req.size));
        if(fpLedYmhWrite(req.bytes,req.size)!=req.size)return false;
        YamahaKLineSerial.flush();uint8_t raw[256];size_t n=0;bool overflow=false;
        const uint32_t start=millis();
        while(millis()-start<350){
            if(fpBtEpoch.load(std::memory_order_relaxed)!=epoch)return false;
            while(YamahaKLineSerial.available()){
                int v=fpLedYmhRead();if(v<0)break;
                if(n==sizeof(raw)){overflow=true;break;}raw[n++]=uint8_t(v);
            }
            if(overflow)break;
            delay(1);
        }
        Serial.println(String("[YMH RX] ")+encodeHex(raw,n));
        if(!overflow&&fpYmhParseReply(raw,n,req,reply)){
            matched=&req;fpYmhConnected=true;fpYmhMode=FPYmhMode::KWP;fpYmhTarget=reply.source;fpYmhTester=req.bytes[2];fpYmhSessionReady=req.bytes[3]==0x10;
            Serial.printf("[YMH CONNECT OK] %s source=0x%02X frame=%s\n",req.name,reply.source,encodeHex(raw+reply.offset,reply.length).c_str());
            return true;
        }
        Serial.println("[YMH PROBE] No unique valid positive response");
    }
    return false;
}
static void fpYmhConnectCommand(bool fiOnly=false){
    (void)fiOnly; // OBD1 legacy AUTO now means FI only; no blind fallback.
    if(fpR53OffDelay||fpR53SecondBoot){
        Serial.println("[R53 DIAG] Duplicate generic connect ignored during key cycle");return;
    }
    if(fpR50DiagArmed&&fpR51Generic&&SerialBT.hasClient()&&fpR6Guard()){
        Serial.println("[R58 FI] Duplicate CONNECT; original deadline retained");return;
    }
    if(isUploading||fpWaitWrite||fpRecoveryRequired||fpAwaitReconnect||!SerialBT.hasClient()){
        JsonDocument r;r["type"]="ymh_connect_result";r["ok"]=false;r["message"]="ECU busy or Bluetooth disconnected";sendJson(r);return;
    }
    hondaLiveActive=false;hondaDiagSensorActive=false;autoMapActive=false;fpR51ObdCancel();obdStop();fpYmhStop();
    detectedEcuId="";binUploadVerified=false;isSimulationMode=false;
    fpOledPhase(FPOledPhase::Detect);fpR6DiagEpoch=fpBtEpoch.load(std::memory_order_relaxed);
    fpR51Generic=true;fpR17FiEvidence=false;
    if(!fpR50ArmBoot()){fpYmhStop();JsonDocument r;r["type"]="ymh_connect_result";r["ok"]=false;r["message"]="FI UART init failed";sendJson(r);return;}
    Serial.println("[R58 FI] STANDBY 30000 ms; no Honda/KWP fallback");
}

// Each CAN attempt is bounded by the remaining ignition window.
static void fpR58ObdTimeout(){
    fpR51ObdCancel();obdStop();
    Serial.println("[R58 OBD2] IGNITION TIMEOUT 30000 ms; standby released");
    JsonDocument r;r["type"]="obd2_connect_result";r["ok"]=false;r["protocol"]="NONE";r["identityVerified"]=false;r["flashSupported"]=false;r["transport"]="NONE";r["supportedPidBitmap"]=0;
    r["error"]="ECU tidak merespons dalam 30 detik. Silakan coba kembali.";r["message"]="ECU tidak merespons dalam 30 detik. Silakan coba kembali.";sendJson(r);
}
static void fpR51ObdTick(){
    if(!fpR51ObdArmed)return;
    if(!fpR60DiagLink()||!obdCanGuard()||fpBtEpoch.load(std::memory_order_relaxed)!=fpR51ObdEpoch){fpR51ObdCancel();obdStop();return;}
    if(fpR58WaitExpired(millis(),fpR58ObdStarted)){fpR58ObdTimeout();return;}
    if(int32_t(millis()-fpR51ObdNext)<0)return;
    bool ok=false;
    if(fpR61OnlyKwp)ok=fpR61KwpConnect();
    else if(fpR61Auto){const uint8_t i=fpR61Probe++%5U;
        if(i==1)ok=fpR61KwpConnect();else {const uint8_t j=i?i-1:0;ok=obdCanConnect(j>=2?250:500,(j&1)!=0);}
    }else ok=obdCanConnect(fpR51ObdRate,fpR51ObdExt);
    if(!fpR60DiagLink()||!obdCanGuard()||fpBtEpoch.load(std::memory_order_relaxed)!=fpR51ObdEpoch){fpR51ObdCancel();obdStop();return;}
    if(fpR58WaitExpired(millis(),fpR58ObdStarted)){fpR58ObdTimeout();return;}
    if(!ok){fpR51ObdNext=millis()+1000U;return;}
    fpR51ObdCancel();Serial.printf("[R61 OBD2] VALID PID 00 RESPONSE: %s\n",obdName());
    JsonDocument r;r["type"]="obd2_connect_result";r["ok"]=true;r["protocol"]=obdName();r["identityVerified"]=false;r["flashSupported"]=false;r["transport"]=obdLink==ObdLink::KWP?"KLINE":"CAN";r["supportedPidBitmap"]=obdSupported;sendJson(r);
}

// R59: four active-HIGH buttons, single action on release. Keep the V29
// debounce, release-to-arm and multi-key rejection; long-hold applies to ENTER
// on selected write-capable Honda menu items only.
struct FPButtonState {
    uint8_t raw=0,stable=0,pressed=0;
    bool armed=false;
    uint32_t rawSince=0,pressedSince=0,lastHeld=0;
    void cancel(uint32_t now){raw=stable=pressed=0;armed=false;rawSince=pressedSince=now;lastHeld=0;}
    uint8_t sample(uint8_t bits,uint32_t now,bool allowed){
        if(!allowed){cancel(now);return 0;}
        if(bits!=raw){raw=bits;rawSince=now;}
        if(bits&&(bits&(bits-1))){armed=false;pressed=0;}
        if(uint32_t(now-rawSince)<35)return 0;
        if(!armed){if(!bits){stable=0;pressed=0;armed=true;}return 0;}
        if(stable==raw)return 0;
        stable=raw;
        if(stable){
            if(pressed){armed=false;pressed=0;return 0;}
            pressed=stable;pressedSince=now;return 0;
        }
        const uint8_t action=pressed;
        const uint32_t held=uint32_t(rawSince-pressedSince);
        pressed=0;armed=false;
        lastHeld=held;
        return action;
    }
};
// Pure navigation reducer. Outputs only legacy Honda action IDs (1/2/4).
// No ECU access on a page transition. K3 >=1.5 s required for Clear/Reset.
static uint8_t fpR59MenuStep(uint8_t& menu,uint8_t& selected,uint8_t key,uint32_t held){
    if(key!=1&&key!=2&&key!=4&&key!=8)return 0;
    if(menu==0){if(key==4){menu=1;selected=0;}return 0;}
    if(key==8){menu=menu==1?0:menu>=6?5:1;selected=0;return 0;}
    unsigned n=menu==1||menu==2?4:menu==3||menu==4?2:menu==5?3:0;
    if(!n)return 0;
    if(key==1){selected=(selected+n-1)%n;return 0;}
    if(key==2){selected=(selected+1)%n;return 0;}
    if(menu==1){menu=selected+2;selected=0;return 0;}
    if(menu==5){menu=selected+6;selected=0;return 0;}
    if(((menu==2&&selected>=2)||(menu==4&&selected==1))&&held<1500)return 0;
    uint8_t action=menu==2?(selected==0?8:uint8_t(1u<<(selected-1))):menu==3?uint8_t(16+selected):uint8_t(18+selected);
    menu=0;selected=0;return action;
}
static FPButtonState fpButtons;
static bool fpLocalDiagSessionReady=false;
static void fpButtonsBegin(){
    pinMode(BTN_UP_PIN,INPUT_PULLDOWN);pinMode(BTN_DOWN_PIN,INPUT_PULLDOWN);
    pinMode(BTN_ENTER_PIN,INPUT_PULLDOWN);pinMode(BTN_BACK_PIN,INPUT_PULLDOWN);
    fpButtons.cancel(millis());
    Serial.println("[R59 BUTTON] K1 UP=25 K2 DOWN=26 K3 ENTER=27 K4 BACK=23; active HIGH; CLEAR/RESET hold ENTER 1500ms then release");
}
static __attribute__((noinline)) void fpDispatchCommand(JsonDocument& doc, const String& cmd);
static void fpR60EndLocal();
void processCommand(const String& line) {
    if(fpR60Owner)fpR60EndLocal();
    fpButtons.cancel(millis()); // no stale press across a synchronous command
    fpR59MenuClose(); // APK/serial command has priority over local UI
    if (line.indexOf("_chunk") == -1) {
        Serial.println("[RAW RX] " + line);
    }

    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, line);
    if (err) {
        Serial.println("[ERR] JSON Parse gagal: " + String(err.c_str()) + " (Len=" + String(line.length()) + ")");
        return;
    }

    String msgType = doc["type"] | "";
    String cmd = "";

    if (msgType.equalsIgnoreCase("cmd")) {
        cmd = doc["name"] | "";
    } else {
        cmd = msgType;
    }

    cmd.trim();
    cmd.toLowerCase();
    if (cmd == "get_device_id") {
        JsonDocument res;
        res["type"] = "device_id";
        res["id"] = deviceUniqueId;
        res["ok"] = fpFactoryIdValid;
        if (!fpFactoryIdValid) res["error"] = "Factory ESP32 ID unavailable";
        res["version"] = FIRMWARE_VERSION;
        sendJson(res);
    }
    else {
        fpDispatchCommand(doc, cmd);
    }
    fpStackReport("CMD_DONE");
}

static bool fpR39Select(const String& original,const String& raw,const String& backupSha,bool confirmed,String& err,bool automatic=false){
 if(!confirmed || !fpR39Hex(original,10) || !fpR39Hex(raw,10) || !fpR39Hex(backupSha,64) || raw.equalsIgnoreCase(original) || raw.equalsIgnoreCase("0000000000") || raw.equalsIgnoreCase("FFFFFFFFFF")){err="Confirm physical ECU label and supply original ID, observed ID and original backup SHA256";return false;}
 if(!SerialBT.hasClient() || isUploading || fpWaitWrite || binUploadVerified || fpAwaitReconnect || fpRecoveryRequired || r68WriteLatched || fpR6DiagActive || fpR6NeedsCycle || fpYmhConnected || obdLink!=ObdLink::Off || hondaLiveActive || hondaDiagSensorActive || ymhLiveActive || autoMapActive || !fpR39FreshInfo || fpR39LastInfoEpoch!=fpBtEpoch.load(std::memory_order_relaxed) || !raw.equalsIgnoreCase(detectedEcuId)){err="Recovery needs fresh INFO in idle bench session; inspect and reboot after failed programming";return false;}
 const FPProfile* p=fpProfile(original);
 if(!p || !fpR39Eligible(*p)){err="Original profile has no supported recovery driver/layout";return false;}
 const FPProfile* rawProfile=fpProfile(raw);
 if(rawProfile && !fpR41SizeMatches(p->size,p->size,rawProfile->size)){
  err=fpR41CapacityError(p->size,rawProfile->size,rawProfile->size);return false;
 }
 if(rawProfile && !fpR42Geometry(*p,*rawProfile)){
  err="R42 known live profile conflicts with recovery base/MCU/driver; no erase";return false;
 }
 fpR39Raw=raw;fpR39Original=p->id;fpR39BackupSha=backupSha;
 fpR39Epoch=fpR39LastInfoEpoch;fpR39Armed=true;fpR39ConfirmedInfo=false;
 if(!fpR39Session()){fpR39Armed=false;err="Bluetooth session changed";return false;}
 fpR44AutoSelected=automatic;
 Serial.printf("[%s] raw=%s original=%s; %s, no erase\n",automatic?"R44 RECOVERY AUTO":"R39 RECOVERY SELECT",raw.c_str(),p->id,automatic?"registered bench tuple; hardware not measured":"operator-confirmed label");return true;
}
// R44 auto-select uses exactly the same session guard as manual selection.
// Explicit APK selection retains priority; an unknown ID alone never authorizes a profile.
static bool fpR40SelectOnInfo(JsonDocument& doc,const String& raw){
 const String profile=doc["profileId"]|"";
 if(fpR39Armed){
  if(profile.length() || (doc["recoveryMode"]|false)){
   return profile.equalsIgnoreCase(fpR39Original) &&
          String(doc["rawId"]|"").equalsIgnoreCase(fpR39Raw) &&
          String(doc["originalSha256"]|"").equalsIgnoreCase(fpR39BackupSha) &&
          (doc["benchLabelConfirmed"]|false);
  }
  return true;
 }
 String err;bool ok=false;
 if(profile.length() || (doc["recoveryMode"]|false)){
  const String observed=doc["rawId"]|"";
  if(!observed.equalsIgnoreCase(raw)){err="Observed recovery ID changed";}
  else ok=fpR39Select(profile,raw,doc["originalSha256"]|"",doc["benchLabelConfirmed"]|false,err);
 }else if(fpR44AutoEnabled){
  FPR44Entry entry;const auto match=fpR44Lookup(raw,entry);
  if(match==FPR44Lookup::None)return true;
  if(match==FPR44Lookup::Conflict){Serial.println("[R44 RECOVERY AUTO BLOCK] registry conflict/unavailable; manual selection required");return true;}
  ok=fpR39Select(entry.original,raw,entry.sha,true,err,true);
  if(!ok){Serial.println("[R44 RECOVERY AUTO BLOCK] "+err);return true;}
 }else return true;
 if(!ok)Serial.println("[R40 RECOVERY SELECT BLOCKED] "+err);
 return ok;
}
// Register only from the local serial console, after a fresh INFO and physical
// label/backup confirmation. No auto-enrollment from uploaded or failed BINs.
static bool fpR44Register(const String& original,const String& raw,const String& sha,String& err){
 const FPR44Entry entry{original,sha};
 if(!fpR44RegistryReady||!fpR44EntryValid(raw,entry)){err="Invalid/unsupported tuple, normal raw ID, or registry unavailable";return false;}
 FPR44Entry old;const auto match=fpR44Lookup(raw,old);
 if(match==FPR44Lookup::Conflict||(match==FPR44Lookup::Match&&!fpR44Same(old,entry))){err="Raw ID already ambiguous or mapped differently; no overwrite";return false;}
 if(!fpR39Select(original,raw,sha,true,err))return false;
 if(match==FPR44Lookup::Match)return true;
 Preferences prefs;bool saved=false;
 if(prefs.begin("fp_recovery44",false)){
  const String key=fpR44Key(raw),value=original+":"+sha;
  if(!prefs.isKey(key.c_str()))saved=prefs.putString(key.c_str(),value)==value.length() && prefs.getString(key.c_str(),"")==value;
  prefs.end();
 }
 if(!saved){fpR39Armed=false;fpR39ConfirmedInfo=false;err="NVS save failed; selection cancelled";return false;}
 return true;
}
static bool fpR44Idle(){return !isUploading&&!fpWaitWrite&&!binUploadVerified&&!fpAwaitReconnect&&!fpRecoveryRequired&&!r68WriteLatched;}
static void fpR44SetAuto(bool enabled){
 if(!fpR44Idle()){Serial.println("[R44 AUTO] busy; no change");return;}
 fpR44AutoEnabled=enabled;fpR39Armed=false;fpR39ConfirmedInfo=false;fpR39FreshInfo=false;detectedEcuId="";
 Serial.printf("[R44 AUTO] enabled=%d; repeat INFO; setting applies until reboot\n",int(enabled));
}
static void fpR44Forget(const String& raw){
 if(!fpR44Idle()||!fpR39Hex(raw,10)||!fpR44RegistryReady){Serial.println("[R44 FORGET] blocked: busy/invalid ID/registry unavailable");return;}
 Preferences prefs;bool ok=false;
 if(prefs.begin("fp_recovery44",false)){const String key=fpR44Key(raw);ok=!prefs.isKey(key.c_str())||prefs.remove(key.c_str());prefs.end();}
 if(ok){fpR39Armed=false;fpR39FreshInfo=false;fpR39ConfirmedInfo=false;detectedEcuId="";}
 Serial.printf("[R44 FORGET] ok=%d; built-in tuple unchanged; repeat INFO\n",int(ok));
}
// R47: direct read-only Honda flash-counter query. No programming or key access.
static bool fpR47DiagnosticIdle() {
    return fpR44Idle() && !fpR39Armed && !fpR50DiagArmed && !fpR51ObdArmed && !fpR6DiagActive && !fpR6NeedsCycle &&
           !fpYmhConnected && obdLink == ObdLink::Off && !hondaLiveActive &&
           !hondaDiagSensorActive && !ymhLiveActive && !autoMapActive &&
           !isSimulationMode;
}
static void fpR47ReadOnly(const String& cmd) {
    const bool counter = cmd == "read_flash_count" || cmd == "flash_count_read";
    JsonDocument r;
    r["type"] = counter ? "flash_count_result" : "ecu_identity_result";
    r["ok"] = false; r["success"] = false; r["readOnly"] = true;
    r["attempted"] = false; r["identityVerified"] = false;
    if (counter) { r["flashCount"] = -1; r["flashCountValid"] = false; }
    const uint32_t epoch = fpBtEpoch.load(std::memory_order_relaxed);
    const auto sameLink = [&]() {
        return SerialBT.hasClient() && fpBtEpoch.load(std::memory_order_relaxed) == epoch;
    };
    const String expected = detectedEcuId;
    HondaEcuInfo info;
    if (!sameLink() || !fpR47DiagnosticIdle() || !fpR39FreshInfo ||
        fpR39LastInfoEpoch != epoch || !lookupHondaEcu(expected, info) ||
        !fpProfile(expected) || (info.vendor != 1 && info.vendor != 2)) {
        r["error"] = "Run INFO on a known Honda ECU; stop live data and finish transfer/recovery first";
    } else if (counter && info.vendor == 2 && !expected.equalsIgnoreCase("0102E30F01")) {
        r["error"] = "Shindengen counter response layout not verified for this profile";
    } else {
        String actual;
        r["attempted"] = true;
        const bool idOk = hondaKlineWakeup() && sameLink() && hondaReadEcmId(actual) &&
                          sameLink() && actual.equalsIgnoreCase(expected);
        if (!idOk) {
            detectedEcuId = ""; fpR39FreshInfo = false; fpR39ConfirmedInfo = false;
            r["error"] = "ECU identity changed or no valid reply; repeat INFO";
        } else {
            int value = -1;
            const bool readOk = !counter || hondaReadFlashCount(info.vendor, value);
            if (sameLink()) {
                r["identityVerified"] = true; r["ecmId"] = actual;
                r["part"] = info.partNumber; r["model"] = info.modelName; r["vendor"] = info.vendor;
                r["ok"] = readOk; r["success"] = readOk;
                if (counter) { r["flashCount"] = readOk ? value : -1; r["flashCountValid"] = readOk; }
                if (!readOk) r["error"] = "No validated flash-counter response";
            } else {
                detectedEcuId = ""; fpR39FreshInfo = false; fpR39ConfirmedInfo = false;
                r["error"] = "Bluetooth session changed";
            }
        }
    }
    Serial.println(counter ? "[R47 COUNTER READ] No erase/write command" : "[R47 ECM ID READ] No key credential read");
    if (sameLink()) sendJson(r);
}
static void fpR47ResetUnavailable(const String& cmd) {
    JsonDocument r;
    r["type"] = "reset_flash_count_result"; r["cmd"] = cmd;
    r["ok"] = false; r["success"] = false; r["attempted"] = false;
    r["supported"] = false; r["ack"] = false; r["eraseSent"] = false;
    r["error"] = "Counter reset unavailable: no verified manufacturer service procedure for this firmware";
    Serial.println("[R47 COUNTER RESET BLOCKED] No ECU command sent");
    sendJson(r);
}
static __attribute__((noinline)) void fpDispatchCommand(JsonDocument& doc, const String& cmd) {
    // R57: reply to unsupported IMMO before session guards; do not touch ECU/session state.
    // V30: no verified Honda IMMO backend. Fail closed; ordinary ECU ID
    // is not proof of access to immobilizer data or successful renewal.
    if (cmd == "immo_read" || cmd == "immo_read_auto") {
        JsonDocument res;
        res["type"] = "Immo_read_result";
        res["ok"] = false;
        res["supported"] = false;
        res["ack"] = false;
        res["attempted"] = false;
        res["vendor"] = "HONDA";
        res["size"] = 0;
        res["key_id"] = "";
        res["ecm_id"] = "";
        res["model"] = "";
        res["model_idx"] = doc["model_idx"] | -1;
        res["data"] = "";
        res["error"] = "Honda Smartkey read belum didukung: protokol fisik belum terverifikasi";
        Serial.println("[IMMO READ BLOCKED] No verified backend; no ECU command sent");
        sendJson(res);
        return;
    }
    if (cmd == "immo_reset") {
        JsonDocument res;
        res["type"] = "Immo_reset_result";
        res["ok"] = false;
        res["supported"] = false;
        res["ack"] = false;
        res["attempted"] = false;
        res["vendor"] = "HONDA";
        res["written"] = 0;
        res["failed"] = 0;
        res["note"] = "Reset Smartkey tidak dijalankan";
        res["error"] = "Honda Smartkey reset belum didukung: protokol fisik belum terverifikasi";
        Serial.println("[IMMO RESET BLOCKED] No verified backend; no ECU command sent");
        sendJson(res);
        return;
    }

    if(cmd.startsWith("obd2_"))Serial.printf("[R56 OBD2 SYNC] RX=%s armed=%u link=%s live=%u\n",cmd.c_str(),unsigned(fpR51ObdArmed),obdName(),unsigned(obd2LiveActive));
    if(cmd.startsWith("ymh_"))Serial.printf("[R56 SYNC] RX=%s boot=%u armed=%u live=%u diag=%u co=%u\n",cmd.c_str(),unsigned(fpR51BootAck),unsigned(fpR50DiagArmed),unsigned(ymhLiveActive),unsigned(fpR6DiagActive),unsigned(fpR22CoPending));
    if(fpR22CoPending && cmd!="ymh_diag_stop" && cmd!="ymh_live_stop" && cmd!="ymh_co_enter" && cmd!="ymh_co_save" && cmd!="ymh_co_set" && cmd!="ymh_diag_cmd"){
        JsonDocument r;r["type"]="error";r["cmd"]=cmd;r["ok"]=false;r["message"]="Stop CO session first";sendJson(r);return;
    }
    if(fpR61ClearPending&&cmd!="obd2_clear_dtc"){
        fpR61ClearPending=false;obdClearArmed=false;obdDtcReadValid=false;
        JsonDocument r;r["type"]="obd2_clear_result";r["ok"]=false;r["attempted"]=false;r["error"]="Confirmation cancelled by new command";sendJson(r);
    }
    if(fpR51ObdArmed && cmd!="obd2_live_stop" && cmd!="obd2_disconnect" && cmd!="obd2_connect"){
        JsonDocument r;r["type"]="error";r["cmd"]=cmd;r["ok"]=false;r["message"]="OBD2 standby; stop before other operations";sendJson(r);return;
    }
    if(fpR50DiagArmed && cmd!="ymh_connect" && cmd!="ymh_diag_stop" && cmd!="ymh_live_stop" && cmd!="ymh_diag_enter" && cmd!="ymh_co_enter" && !(fpR22CoPending&&(cmd=="ymh_co_save"||cmd=="ymh_co_set"||cmd=="ymh_diag_cmd")) && !(cmd=="ymh_diag_cmd" && String(doc["cmd"]|"")=="enter")){
        JsonDocument r;r["type"]="error";r["cmd"]=cmd;r["ok"]=false;r["message"]="Diagnostic armed; stop diagnostic before other operations";sendJson(r);return;
    }
    if (cmd == "read_flash_count" || cmd == "flash_count_read" || cmd == "ecu_identity_read") {
        fpR47ReadOnly(cmd); return;
    }
    if (cmd == "reset_flash_count" || cmd == "flash_count_reset" ||
        cmd == "reset_flash_counter" || cmd == "resetsdgn" || cmd == "resetkeihin") {
        fpR47ResetUnavailable(cmd); return;
    }
    if (cmd == "read_key_id" || cmd == "keyless_read" || cmd == "read_keyless_id") {
        JsonDocument r; r["type"] = "Immo_read_result";
        r["ok"] = false; r["supported"] = false; r["attempted"] = false; r["ack"] = false;
        r["key_id"] = ""; r["error"] = "Smart Key credential reading unavailable; use authorized service procedure";
        Serial.println("[R47 KEY ID BLOCKED] No ECU command sent"); sendJson(r); return;
    }
    if(cmd=="recovery_cancel"){
        JsonDocument r;r["type"]="recovery_cancel_result";
        const bool ok=!isUploading && !fpRecoveryRequired && !fpAwaitReconnect;
        if(ok){fpR44AutoEnabled=false;fpR39Armed=false;fpR39FreshInfo=false;detectedEcuId="";fpFinishWriteStorage(r,false,false);}
        r["ok"]=ok;sendJson(r);return;
    }
    if(cmd=="recovery_select"){
        JsonDocument r;r["type"]="recovery_select_result";String err;
        const bool ok=fpR39Select(doc["profileId"]|"",doc["rawId"]|"",doc["originalSha256"]|"",doc["benchLabelConfirmed"]|false,err);
        r["ok"]=ok;r["error"]=err;if(ok){r["recoveryProfileId"]=fpR39Original;r["rawId"]=fpR39Raw;}sendJson(r);return;
    }
    if (cmd == "write") {
        fpWaitWrite = false;
        Serial.println("[WRITE RX] Explicit command parsed");
    }

    // Stop requests are local and idempotent, including while recovery is pending.
    if(cmd=="ymh_live_stop"){ymhLiveActive=false;if(fpR56StopHandoff())return;if(fpR22CoPending){fpYmhStop();fpR6NeedsCycle=true;fpR8Recording=false;fpYmhStatus("ymh_diag_stopped");return;}if(fpR50DiagArmed||fpR51BootAck){if(fpR51BootAck)fpR6NeedsCycle=true;fpYmhStop();fpR8Recording=false;Serial.println("[R51 FI] standby cancelled");}return;}
    if(cmd=="obd2_live_stop"){if(fpR51ObdArmed)fpR60ViewClear();obd2LiveActive=false;obdClearArmed=false;if(fpR51ObdArmed){fpR51ObdCancel();obdStop();Serial.println("[R51 OBD2] standby cancelled");}return;}
    if(cmd=="obd2_disconnect"){fpR51ObdCancel();obdStop();return;}
    if(cmd=="ymh_diag_stop"){
        fpR56DiagIntent=false;
        if(fpR56StopHandoff()){fpYmhStatus("ymh_diag_stopped");return;}
        const bool wasDiag=fpR6DiagActive;ymhLiveActive=false;if(fpR22CoPending){fpYmhStop();fpR6NeedsCycle=true;fpR8Recording=false;fpYmhStatus("ymh_diag_stopped");return;}
        if(fpR50DiagArmed||fpR51BootAck){if(fpR51BootAck)fpR6NeedsCycle=true;fpYmhStop();fpR8Recording=false;fpR8TraceCount=0;Serial.println("[R50 DIAG] standby cancelled");fpYmhStatus("ymh_diag_stopped");return;}
        if(wasDiag){fpYmhStop();fpR6NeedsCycle=true;fpR8Dump();fpYmhStatus("ymh_disconnected");}
        Serial.println((wasDiag||fpR6NeedsCycle)?"[R10 DIAG STOP] Power cycle required to restore monitor":(fpYmhConnected?"[YMH STOP] no active DIAG; monitor link retained":"[YMH STOP] no active session"));fpYmhStatus("ymh_diag_stopped");return;
    }
    if(fpRecoveryRequired&&(cmd=="info"||cmd=="detect"||(cmd=="write"||cmd=="sh_check"||cmd=="bin_check"||cmd=="upload_start"||cmd=="ota_start")||cmd.startsWith("diag_")||cmd.startsWith("obd2_")||cmd.startsWith("ymh_")||cmd=="live_start")){
        JsonDocument r;r["type"]=cmd=="write"?"write_result":(cmd=="upload_start"?"upload_ready":(cmd=="ota_start"?"ota_ready":"error"));r["cmd"]=cmd;r["ok"]=false;r["success"]=false;r["error"]="Prior programming failed; power cycle ECU and use RECOVERY INSPECT AFTER CYCLE on Serial; WRITE remains locked";if(cmd=="write"){r["erasePossible"]=true;r["stagingCleanup"]="recovery_preserved";}sendJson(r);return;
    }
    if(fpR39Session() && (cmd=="ota_start"||cmd=="live_start"||cmd.startsWith("diag_")||cmd.startsWith("ymh_")||cmd.startsWith("obd2_")||cmd.startsWith("immo_")||cmd.startsWith("ymsz_"))){
        JsonDocument r;r["type"]="error";r["cmd"]=cmd;r["ok"]=false;r["error"]="Recovery selected; cancel locally before other ECU operations";sendJson(r);return;
    }
    // Do not start a new ECU operation while the programmed ECU awaits reconnect.
    if(fpAwaitReconnect && (cmd=="write" || cmd=="sh_check" || cmd=="bin_check" || cmd=="upload_start" || cmd=="ota_start" ||
       cmd.startsWith("diag_") || cmd.startsWith("obd2_") || cmd.startsWith("ymh_") ||
       cmd=="live_start")) {
        JsonDocument r;
        r["type"]=cmd=="write"?"write_result":(cmd=="upload_start"?"upload_ready":(cmd=="ota_start"?"ota_ready":"error"));
        r["cmd"]=cmd;r["ok"]=false;r["success"]=false;
        r["powerCycleRequired"]=true;
        r["error"]="Matikan dan hidupkan kontak ECU, kemudian jalankan INFO.";
        sendJson(r);return;
    }
    if((fpR6DiagActive||fpR6NeedsCycle)&&(cmd=="info"||cmd=="detect"||cmd=="write"||cmd=="sh_check"||cmd=="bin_check"||cmd.startsWith("diag_")||cmd.startsWith("obd2_")||cmd=="live_start"||cmd=="upload_start"||cmd=="ota_start"||cmd.startsWith("immo_")||cmd.startsWith("ymsz_"))){JsonDocument r;r["type"]="error";r["cmd"]=cmd;r["ok"]=false;r["message"]="DIAG state unknown; power cycle and reconnect Yamaha first";sendJson(r);return;}
    if(cmd.startsWith("obd2_")&&(fpYmhConnected||fpR22CoPending)){JsonDocument r;r["type"]="error";r["cmd"]=cmd;r["ok"]=false;r["message"]="Stop Yamaha session first";sendJson(r);return;}
    if(cmd=="info"||cmd=="detect"||cmd=="write"||cmd=="sh_check"||cmd=="bin_check"||cmd.startsWith("diag_")||cmd.startsWith("obd2_")||cmd=="live_start"||cmd=="upload_start"||cmd=="ota_start"||cmd.startsWith("immo_")||cmd.startsWith("ymsz_"))fpYmhStop();
    // Exclusive K-line session ownership; stop OBD before Honda/other ECU commands.
    if(cmd=="info"||cmd=="detect"||cmd=="write"||cmd=="sh_check"||cmd=="bin_check"||cmd.startsWith("diag_")||cmd.startsWith("ymh_")||cmd=="live_start"||cmd=="upload_start"||cmd=="ota_start")obdStop();
    // 1. IDENTITAS PERANGKAT, VERSI FIRMWARE & LISENSI
    if(cmd=="ymh_catalog"){
        JsonDocument r;r["type"]="ymh_catalog_result";r["metadataOnly"]=true;
        JsonArray arr=r["profiles"].to<JsonArray>();for(const auto& p:FP_R4_YAMAHA){JsonObject e=arr.add<JsonObject>();e["ecu"]=p.ecu;e["software"]=p.sw;e["mcu"]=p.chip;e["size"]=p.size;e["identityVerified"]=false;}
        sendJson(r);return;
    }
    if (cmd == "get_features") {
        JsonDocument res;
        res["type"] = "features";
        res["honda_diag"] = true;
        res["yamaha_diag"] = true;
        res["remap"] = true;
        res["manual_recovery_select"] = true;
        res["verified_multirom_pairs"] = true;
        res["configured_recovery"] = fpR44RegistryReady && fpR44AutoEnabled;
        res["automatic_recovery"] = fpR44AutoEnabled && fpR44RegistryReady;
        res["recovery_registry"] = fpR44RegistryReady;
        res["apk_catalog_recovery"] = fpR44RegistryReady && fpR44AutoEnabled;
        res["sh_apk_catalog_recovery_strict"] = fpR44RegistryReady && fpR44AutoEnabled;
        res["recovery_inspect"] = true;
        res["recovery_init_verified"] = false;
        res["smartkey"] = true; // legacy menu capability, not proof of Honda key-ID support
        res["honda_key_id_read"] = false;
        res["flash_count_read"] = true;
        res["flash_count_reset"] = false;
        res["ecu_identity_read"] = true;
        res["diagnostic_revision"] = "R47";
        res["obd2"] = true;res["obd2_can"] = true;res["obd2_kline"] = true;res["obd2_clear_dtc"] = false; // standard KWP candidate; clear requires local confirmation
        sendJson(res);
    }
    else if (cmd == "bind_device") {
        isDeviceBound = fpFactoryIdValid;
        JsonDocument res;
        res["type"] = "bind_result";
        res["id"] = deviceUniqueId;
        res["ok"] = fpFactoryIdValid;
        if (!fpFactoryIdValid) res["error"] = "Factory ESP32 ID unavailable";
        res["version"] = FIRMWARE_VERSION;
        sendJson(res);
    }
    else if (cmd == "confirm_response") {
        bool accepted = doc["result"] | false;
        sendLog(accepted ? "Konfirmasi diterima" : "Dibatalkan pengguna");
    }

    // 2. DETEKSI & FLASHING ECU (HONDA K-LINE - FIX ECM ID)
    else if (cmd == "info" || cmd == "detect") {
        if(fpAwaitReconnect && fpPostGuardActive(millis(),fpFinalAckMs)) {
            Serial.println("[POSTFLASH] INFO deferred: final ACK guard");
            JsonDocument r;r["type"]="detect_result";r["success"]=false;
            r["powerCycleRequired"]=true;r["postFlashPending"]=true;
            r["error"]="Programming final ACK diterima. Matikan dan hidupkan kontak, lalu ulangi INFO.";
            sendJson(r);return;
        }
        if(isUploading){JsonDocument r;r["type"]="detect_result";r["success"]=false;r["error"]="Transfer active";sendJson(r);return;}
        const uint32_t recoveryInfoEpoch=fpBtEpoch.load(std::memory_order_relaxed);
        fpR39FreshInfo=false;fpR39ConfirmedInfo=false;
        hondaLiveActive=false;hondaDiagSensorActive=false;autoMapActive=false;
        fpOledPhase(FPOledPhase::Detect);
        String rawHexId = "";
        bool wakeOk = false;
        bool connected = false;
        const unsigned attempts=fpAwaitReconnect?1:3;
        for (unsigned attempt = 1; attempt <= attempts && !connected; ++attempt) {
            Serial.printf("[KLINE CONNECT] Attempt %u/%u\n", attempt, attempts);
            wakeOk = hondaKlineWakeup();
            connected = wakeOk && hondaReadEcmId(rawHexId);
            if (!connected && attempt < attempts) delay(300);
        }
        const bool postCheck=fpAwaitReconnect;
        if(postCheck && (!connected || !fpPostFlashIdMatches(rawHexId,fpProgrammedId,fpProgrammedImageId))) {
            detectedEcuId="";
            JsonDocument r;r["type"]="detect_result";r["success"]=false;
            r["powerCycleRequired"]=true;r["postFlashPending"]=true;
            r["expectedId"]=fpProgrammedId;
            r["expectedImageId"]=fpProgrammedImageId;
            if(connected)r["observedId"]=rawHexId;
            r["error"]=connected?"ECM ID berbeda setelah programming; periksa ECU di bench.":
                 "ECU belum merespons setelah programming. Matikan kontak, tunggu ECU off, hidupkan kembali dan ulangi INFO.";
            Serial.println(connected?"[POSTFLASH] ID MISMATCH":"[POSTFLASH] WAIT ECU POWER CYCLE");
            sendJson(r);return;
        }
        if(postCheck && connected) {
            fpAwaitReconnect=false;
            r68WriteLatched=false; // only after final ACK and matching live ECU ID
            Serial.println("[POSTFLASH] WRITE latch released; new upload required");
            Serial.println("[POSTFLASH] RECONNECTED ID="+rawHexId+"; NO READBACK");
            if(!rawHexId.equalsIgnoreCase(fpProgrammedId)) Serial.println("[POSTFLASH] Observed catalog image ID; previous ID="+fpProgrammedId);
        }

        JsonDocument res;
        res["type"] = "detect_result";
        if(!connected && !postCheck && !fpWaitWrite && !binUploadVerified && !ENABLE_BENCH_SIMULATION){
            detectedEcuId="";isSimulationMode=false;
            delay(1500);
            const FPYmhProbe* matched=nullptr;FPYmhReply reply{};
            const bool fi=fpFiProbe();
            if(fi){res["success"]=false;res["linkDetected"]=true;res["protocol"]="YAMAHA_FI";
                res["identityVerified"]=false;res["flashSupported"]=false;res["rawLiveSupported"]=true;res["liveSupported"]=false;
                res["error"]="FI link detected; use Yamaha diagnostic menu";sendJson(res);return;}
            if(fpR17FiEvidence||fpR6NeedsCycle){fpR6NeedsCycle=true;res["success"]=false;res["protocol"]="YAMAHA_FI";res["identityVerified"]=false;res["flashSupported"]=false;res["powerCycleRequired"]=true;res["error"]="FI response seen; power cycle before retry";sendJson(res);return;}
            delay(1500);
            const bool kwp=fpYmhProbeConnection(matched,reply);
            if(kwp){
                res["success"]=false; // legacy Honda detect_result requires real Honda ECM ID
                res["linkDetected"]=true;res["protocol"]="KWP2000";
                res["identityVerified"]=false;res["flashSupported"]=false;
                res["liveSupported"]=false;res["strategy"]=matched->name;res["ecuAddress"]=reply.source;
                res["error"]="KWP link detected; ECU brand/identity unverified. Use Yamaha diagnostic menu.";
                Serial.println("[AUTO ECU] KWP LINK ONLY; brand not verified");
                fpOledEcu(true,"KWP","LINK ONLY",false,false);sendJson(res);return;
            }
            Serial.println("[AUTO ECU] NO VALID RESPONSE");
        }

        detectedEcuId = connected ? rawHexId : String("");
        if(fpR39Armed && !fpR39RecoveryProfile(detectedEcuId)){
            fpR39Armed=false;detectedEcuId="";isSimulationMode=false;
            fpFinishWriteStorage(res,false,false);
            res["success"]=false;res["rawId"]=rawHexId;res["error"]="Recovery observed ID mismatch or no valid Honda response; selection cancelled";
            sendJson(res);return;
        }
        if (connected) {
            isSimulationMode = false;
            res["success"] = true;
            res["protocol"]="HONDA";res["identityVerified"]=true;
            Serial.println("[AUTO ECU] HONDA ID="+rawHexId);

            HondaEcuInfo ecuInfo;
            if (lookupHondaEcu(rawHexId, ecuInfo)) {
                res["ecmId"] = rawHexId;
                res["rawId"] = rawHexId;
                res["part"] = ecuInfo.partNumber;
                res["model"] = ecuInfo.modelName;
                res["sizeKB"] = ecuInfo.sizeKB;
                res["vendor"] = ecuInfo.vendor;
            } else {
                res["ecmId"] = rawHexId;
                res["rawId"] = rawHexId;
                res["part"] = "ID-" + rawHexId;
                res["model"] = "HONDA FI (" + rawHexId + ")";
                res["sizeKB"] = 0; // unknown raw ID is not a capacity measurement
                res["vendor"] = 1;
            }
            fpR39LastInfoEpoch=recoveryInfoEpoch;
            fpR39FreshInfo=SerialBT.hasClient() && recoveryInfoEpoch==fpBtEpoch.load(std::memory_order_relaxed);
            if(fpR39FreshInfo && !postCheck && !fpR40SelectOnInfo(doc,rawHexId)){
                detectedEcuId="";fpR39FreshInfo=false;fpR39Armed=false;
                fpFinishWriteStorage(res,false,false); // discard any stale staging authorization
                res["success"]=false;res["flashSupported"]=false;
                res["recoverySelectionRequired"]=true;
                res["error"]="Recovery profile rejected; inspect configuration and repeat INFO";
                sendJson(res);return;
            }
            int flashCount = -1;
            const FPProfile* selectedRecovery=fpR39RecoveryProfile(rawHexId);
            int vendor = selectedRecovery ? (selectedRecovery->mode>=4?2:1) : res["vendor"].as<int>();
            bool countOk = hondaReadFlashCount(vendor, flashCount);
            res["flashCount"] = flashCount;
            res["flashCountValid"] = countOk;
            if(postCheck){
                res["postFlashReconnected"]=true;
                res["previousId"]=fpProgrammedId;
                res["expectedImageId"]=fpProgrammedImageId;
                res["readbackVerified"]=false;
                res["powerCycleRequired"]=false;
                Serial.printf("[POSTFLASH] FLASH_COUNT valid=%d value=%d\n",(int)countOk,flashCount);
            }
            // Recheck epoch after flash-count communication before confirming recovery.
            fpR39FreshInfo=SerialBT.hasClient() && recoveryInfoEpoch==fpBtEpoch.load(std::memory_order_relaxed);
            // A configured tuple is not a hardware measurement. Require fresh live count
            // response for auto selection; never infer a profile from its numeric value.
            if(fpR39Armed && fpR44AutoSelected && !countOk){
                fpR39Armed=false;fpR39ConfirmedInfo=false;
                Serial.println("[R44 RECOVERY AUTO BLOCK] flash count response invalid; no write");
            }
            const FPProfile* recovery=fpR39FreshInfo?fpR39RecoveryProfile(rawHexId):nullptr;
            const FPProfile* p=recovery?recovery:fpProfile(rawHexId);
            if(recovery){
                fpR39ConfirmedInfo=true;
                res["identityVerified"]=false;res["recoveryMode"]=true;
                res["automaticRecovery"]=fpR44AutoSelected;
                res["recoveryInitVerified"]=false; // existing programming sequence, not a verified dedicated bootloader recovery
                res["recoveryProfileId"]=recovery->id;res["ecmId"]=recovery->id;
                res["rawId"]=rawHexId;res["part"]=recovery->part;
                res["model"]=String("RECOVERY ")+recovery->model;res["sizeKB"]=recovery->size/1024;res["vendor"]=recovery->mode>=4?2:1;
                Serial.printf("[R39 RECOVERY INFO] raw=%s selected=%s; hardware identity not verified\n",rawHexId.c_str(),recovery->id);
            }
            res["flashDriver"]=p?fpMode(p->mode):"UNSUPPORTED";
            res["flashSupported"]=(!fpR39Armed || recovery) && p&&fpLayout(*p);
            if(!recovery && (!p || !fpLayout(*p))){
                // A candidate is informational only. Manual selection binds the original
                // profile and verified backup to a fresh Bluetooth/ECU session.
                if(fpR43CandidateMatch(rawHexId)){
                    const FPProfile* candidate=fpProfile(String(FP_R40_RECOVERY_ORIGINAL));
                    if(candidate && fpR39Eligible(*candidate)){
                        res["candidateProfileId"]=candidate->id;
                        res["candidateModel"]=candidate->model;
                        res["candidateSizeKB"]=candidate->size/1024;
                        res["candidateFlashBase"]=candidate->base;
                        res["model"]=String("RECOVERY CANDIDATE ")+candidate->model;
                        res["part"]=candidate->part;
                        Serial.printf("[R43 RECOVERY CANDIDATE] raw=%s last-known=%s; confirm hardware and original backup SHA; no write\n",rawHexId.c_str(),candidate->id);
                    }
                }
                res["recoveryCandidate"]=true;
                res["recoverySelectionRequired"]=true;
                res["identityVerified"]=false;
                Serial.println("[R40 RECOVERY CANDIDATE] live Honda response; original profile not confirmed");
            }
            if(p){res["flashBase"]=p->base;res["mcu"]=p->mcu;}
            if(const auto* r=fpR4Honda(rawHexId)){res["revmapR4Reference"]=true;res["revmapR4Size"]=r->size;res["revmapR4Type"]=r->type;res["revmapR4SizeConflict"]=p&&p->size!=r->size;}
        } else if (ENABLE_BENCH_SIMULATION) {
            isSimulationMode = true;
            res["success"] = true;
            res["ecmId"] = "38770-K59-A71";
            res["rawId"] = "0104832101";
            res["part"] = "KEIHIN-SIM";
            res["model"] = "VARIO 150 (SIMULASI)";
            res["sizeKB"] = 64;
            res["flashCount"] = 0;
            res["vendor"] = 1;
        } else {
            isSimulationMode = false;
            res["success"] = false;
            res["error"] = wakeOk ? "Wakeup OK, ECM ID tidak valid atau tidak diterima" : "Wakeup ECU gagal: tidak ada ACK valid";
        }
        sendJson(res);
    }
    else if (cmd == "write" || cmd == "sh_check" || cmd == "bin_check") {
        const bool checkOnly=cmd!="write";
        fpOledPhase(FPOledPhase::Check);
        JsonDocument res;
        res["type"] = checkOnly ? "flash_check_result" : "write_result";
        res["ok"] = false;
        res["success"] = false;
        res["bytesWritten"] = 0;
        res["stage"] = "preflight";
        hondaLiveActive = false;
        hondaDiagSensorActive = false;
        ymhLiveActive=false;obd2LiveActive=false;
        String error;
        if (isSimulationMode || isUploading || !binUploadVerified || !binHasExpectedCrc ||
            !SPIFFS.exists("/ecu_map.bin")) {
            error = "BIN belum selesai atau CRC32 belum valid";
        } else if (verifiedBinEcuId.length() == 0) {
            error = "ECU belum diidentifikasi sebelum upload BIN; ulangi INFO dan upload";
        } else {
            String currentId;
            const FPProfile* recoveryProfile=fpR39RecoveryProfile(verifiedBinEcuId);
            const FPProfile* expectedProfile=recoveryProfile?recoveryProfile:fpProfile(verifiedBinEcuId);
            const bool shExpected=expectedProfile&&expectedProfile->mode>=4;
            const bool liveOk=(!fpR39Armed || recoveryProfile) && (shExpected?fpShVerifyLiveId(verifiedBinEcuId,currentId):(hondaKlineWakeup()&&hondaReadEcmId(currentId)));
            if (fpR39Armed && !recoveryProfile) {
                error = "Recovery selection expired; no erase";
            } else if (cmd=="sh_check" && !shExpected) {
                error = "SH CHECK only supports Shindengen profiles";
            } else if (!liveOk) {
                error = "ECU tidak dapat diidentifikasi ulang";
            } else if (!currentId.equalsIgnoreCase(verifiedBinEcuId)) {
                error = "ECM ID berubah sejak upload BIN";
            } else {
                res["rawId"] = currentId;
                File f = SPIFFS.open("/ecu_map.bin", FILE_READ);
                uint32_t expected=0,knownRawSize=0;
                if (!f || f.size() != verifiedBinSize || !fpR41Capacity(currentId,f.size(),expected,knownRawSize)) {
                    if(f)fpR41Capacity(currentId,f.size(),expected,knownRawSize);
                    error = fpR41CapacityError(f?f.size():0,expected,knownRawSize);
                    res["expectedBytes"]=expected;res["actualBytes"]=f?f.size():0;res["knownRawBytes"]=knownRawSize;
                } else {
                    uint8_t buf[512]; size_t total = 0;
                    uint32_t crc = 0xFFFFFFFFUL;
                    while (total < verifiedBinSize) {
                        size_t want = verifiedBinSize - total;
                        if (want > sizeof(buf)) want = sizeof(buf);
                        size_t n = f.read(buf, want);
                        if (n != want) { error = "Gagal membaca BIN"; break; }
                        crc = binCrc32Update(crc, buf, n);
                        total += n; fpBackgroundCooperate();
                    }
                    crc ^= 0xFFFFFFFFUL;
                    if (error.length() == 0 && crc != binExpectedCrc) error = "CRC32 BIN berubah";
                    res["binBytes"] = total;
                    res["crc32"] = crc;
                    if (error.length() == 0) {
                        res["binVerified"] = true;
                        Serial.println("[WRITE PREFLIGHT] BIN CRC valid, ECM ID unchanged");
                        const FPProfile* found=recoveryProfile?fpR39RecoveryProfile(currentId):fpProfile(currentId); FPProfile selected=found?*found:FPProfile{}; const FPProfile* p=found?&selected:nullptr; FPShImage shImage; unsigned count=0,writes=0,bytes=0;
                        bool erasePossible=false; String sha,imageId,identityMode; const FPChecksumPatch* patch=nullptr;
                        if(!p||!fpLayout(*p))error="Unsupported target profile; no erase";
                        else if(fpR42Plan(f,selected,shImage,count,sha,error,imageId,identityMode,patch,recoveryProfile!=nullptr)) {
                            if(recoveryProfile){res["recoveryMode"]=true;res["recoveryProfileId"]=p->id;}
                            res["imageId"]=imageId;res["identityMode"]=identityMode;
                            res["compatibilityVerified"]=false;
                            res["sha256"]=sha;res["checksumCorrected"]=patch!=nullptr;res["programSha256"]=patch?String(patch->correctedSha):sha;res["plannedBlocks"]=count;res["base"]=p->base;
                            res["payloadBytes"]=p->mode==2?64:128;res["readbackVerified"]=false;res["driver"]=fpMode(p->mode);
                            Serial.printf("[FLASH PLAN] ID=%s driver=%s blocks=%u SHA=%s\n",currentId.c_str(),fpMode(p->mode),count,sha.c_str());
                            String finalId;
                            const bool finalIdOk=p->mode>=4?fpShVerifyLiveId(currentId,finalId):(hondaReadEcmId(finalId)&&finalId.equalsIgnoreCase(currentId));
                            if(!finalIdOk || (recoveryProfile&&!fpR39RecoveryProfile(finalId)))error="Final ECU ID or recovery session check failed; no erase";
                            else if(checkOnly){
                                res["ok"]=true;res["success"]=true;res["stage"]="preflight_only";
                                Serial.printf("[%s CHECK PASS] blocks=%u; no programming or erase sent\n",cmd=="sh_check"?"SH":"BIN",count);
                            }
                            else if(!fpR41SizeMatches(f.size(),p->size,knownRawSize) || !fpR41Capacity(finalId,f.size(),expected,knownRawSize)){
                                error=fpR41CapacityError(f.size(),expected,knownRawSize);
                            }
                            else if(p->mode>=4?fpShRun(f,*p,shImage,count,writes,bytes,erasePossible,error,patch):fp68Run(f,*p,count,writes,bytes,erasePossible,error,patch)) {
                                res["ok"]=true;res["success"]=true;res["ack"]=true;
                                res["note"]="FINAL_ACK_OK; no readback or engine validation";
                                res["stage"]="final_ack";
                                fpProgrammedId=recoveryProfile?String(p->id):currentId; // physical profile, not necessarily new ROM ID
                                fpProgrammedImageId=imageId;
                                fpFinalAckMs=millis();
                                fpAwaitReconnect=true;
                                res["postFlashPending"]=true;
                                res["powerCycleRequired"]=true;
                                Serial.println("[POSTFLASH] FINAL ACK; WAIT ECU POWER CYCLE");
                            } else {res["stage"]="program_failed";if(recoveryProfile)erasePossible=true;} // conservatively retain recovery image on any programming failure
                            res["bytesWritten"]=bytes;res["written"]=bytes;res["blocksWritten"]=writes;
                            res["erasePossible"]=erasePossible;
                            if(erasePossible){
                                binUploadVerified=false;detectedEcuId="";fpRecoveryRequired=error.length()>0;
                                if(fpRecoveryRequired){
                                    fpR43FailedProfile=p->id;fpR43FailedRaw=currentId;fpR43FailedImage=imageId;fpR43FailedSha=sha;
                                    fpR43FailedBlocks=writes;fpR43FailedBytes=bytes;
                                    Serial.printf("[R43 RECOVERY REQUIRED] profile=%s raw=%s image=%s ackedBlocks=%u ackedBytes=%u; power cycle and RECOVERY INSPECT\n",p->id,currentId.c_str(),imageId.c_str(),writes,bytes);
                                }
                            }
                        }
                    }
                }
                if (f) f.close();
            }
        }
        res["error"] = error;
        res["message"] = error.length() ? error : String(checkOnly?"Preflight passed; no programming sent.":"Final ACK received; power cycle and verify ECU. No readback.");
        if(error.length()) Serial.println("[WRITE BLOCKED/FAIL] " + error);
        else if(!checkOnly) Serial.println("[WRITE FINAL_ACK] no readback");
        if(!checkOnly){fpR39Armed=false;fpR39FreshInfo=false;fpFinishWriteStorage(res,isUploading,fpRecoveryRequired);}
        sendJson(res);
    }

    // 3. TRANSFER FILE BIN & OTA
    else if (cmd == "upload_start") {
        handleUploadStart(doc, false);
    }
    else if (cmd == "ota_start") {
        handleUploadStart(doc, true);
    }
    else if (cmd == "upload_chunk" || cmd == "ota_chunk") {
        handleUploadChunk(doc);
    }
    else if (cmd == "upload_cancel") {
        abortUpload("Upload dibatalkan oleh pengguna");
    }
    else if (cmd == "upload_end" || cmd == "ota_end") {
        if (isUploading && ((cmd == "ota_end") == isOtaUpload)) {
            finalizeUpload();
        } else if (cmd == "upload_end" && !isUploading) {
            JsonDocument res;
            res["type"] = "upload_result";
            res["ok"] = binUploadVerified;
            res["path"] = binUploadVerified ? "/ecu_map.bin" : "";
            res["error"] = binUploadVerified ? "" : "Tidak ada transfer BIN yang valid";
            sendJson(res);
            if (binUploadVerified && !fpAwaitReconnect && !fpRecoveryRequired) {
                fpWaitWrite = fpBinReadyMetadata();
                fpWaitWriteSince = millis();
            }
        }
    }

    // 4. REMAP LIVE DATA & AUTOMAP
    else if (cmd == "live_start") {
        if (!isSimulationMode) {
            if (fpIsShindengenLive()) {
                String actual;
                bool ok = hondaReadEcmId(actual);
                if (!ok) ok = hondaKlineWakeup() && hondaReadEcmId(actual);
                if (!ok || !actual.equalsIgnoreCase(detectedEcuId)) {
                    hondaLiveActive=false; hondaDiagSensorActive=false;
                    JsonDocument error; error["type"]="error"; error["cmd"]=cmd;
                    error["ok"]=false; error["message"]="ECU live session invalid; run INFO"; sendJson(error); return;
                }
                fpResetShLive();
                Serial.println("[LIVE PROFILE] SHINDENGEN TABLE17 -> TABLE11 fallback");
            } else hondaKlineWakeup();
        }
        hondaLiveInterval = doc["interval"] | 50;
        hondaDiagSensorActive = false; // V18: remap and diagnostic UI use distinct events
        hondaLiveActive = true;
    }
    else if (cmd == "live_stop") {
        hondaLiveActive = false;
    }
    else if (cmd == "set_axis") {
        sendLog("Konfigurasi Axis RPM/TPS/MAP diperbarui");
    }
    else if (cmd == "automap_start") {
        autoMapMode = doc["mode"] | "tps";
        autoMapActive = true;
    }
    else if (cmd == "automap_stop") {
        autoMapActive = false;
    }

    // 5. DIAGNOSTIK HONDA / K-LINE (FIX OFFSET & DESKRIPSI DTC)
    else if (cmd == "diag_read_dtc") {
        if (isUploading) {
            JsonDocument res;
            res["type"] = "diag_dtc_start";
            res["ok"] = false;
            res["vendor"] = "HONDA";
            res["count"] = 0;
            res["error"] = "Transfer aktif";
            sendJson(res);
            sendHondaDtcEnd();
        } else { fpOledPhase(FPOledPhase::DtcRead); hondaReadDtcAndEmit(fpLocalDiagSessionReady); }
        markHondaDiagnosticFinished();
    }
    else if (cmd == "diag_clear_dtc") {
        if(!isUploading)fpOledPhase(FPOledPhase::DtcClear);
        uint8_t status = 0xFF;
        const bool ack = !isUploading && hondaService60("CLEAR_DTC", 0x01, status, fpLocalDiagSessionReady);
        HondaDtcScan scan;
        if (ack) {
            delay(80);
            scan = hondaScanDtc(true);
        }
        JsonDocument res;
        res["type"] = "diag_clear_result";
        res["ok"] = ack; // command-level ACK, not proof physical faults are gone
        res["ack"] = ack;
        res["readbackValid"] = scan.requiredValid == 4;
        res["allObservedPagesEmpty"] = scan.requiredValid == 4 && scan.optionalValid == 2 && scan.count == 0;
        if (scan.requiredValid + scan.optionalValid > 0) res["remainingDtc"] = scan.count;
        if (ack) res["status"] = status;
        else res["error"] = "Clear DTC: tidak ada ACK valid atau transfer aktif";
        sendJson(res);
        if (ack) emitHondaDtcScan(scan, true); else sendHondaDtcEnd();
        if(!isUploading)fpOledDiagResult(fpClearResultPhase(ack,scan.requiredValid,scan.optionalValid,scan.count));
        markHondaDiagnosticFinished();
    }
    else if (cmd == "diag_sensor_start") {
        if (!isSimulationMode) {
            if (fpIsShindengenLive()) {
                String actual;
                bool ok = hondaReadEcmId(actual);
                if (!ok) ok = hondaKlineWakeup() && hondaReadEcmId(actual);
                if (!ok || !actual.equalsIgnoreCase(detectedEcuId)) {
                    hondaLiveActive=false; hondaDiagSensorActive=false;
                    JsonDocument error; error["type"]="error"; error["cmd"]=cmd;
                    error["ok"]=false; error["message"]="ECU live session invalid; run INFO"; sendJson(error); return;
                }
                fpResetShLive();
                Serial.println("[LIVE PROFILE] SHINDENGEN TABLE17 -> TABLE11 fallback");
            } else hondaKlineWakeup();
        }
        hondaDiagInterval = doc["interval"] | 200;
        if (hondaDiagInterval < 200) hondaDiagInterval = 200;
        hondaLiveActive = false; // V18: prevent live_data from masking diag_sensor
        hondaDiagSensorActive = true;
    }
    else if (cmd == "diag_sensor_stop") {
        hondaDiagSensorActive = false;
        JsonDocument res;
        res["type"] = "diag_sensor_stopped";
        sendJson(res);
    }
    else if (cmd == "diag_reset_ecm") {
        if(!isUploading)fpOledPhase(FPOledPhase::EcuReset);
        uint8_t status = 0xFF;
        const bool ack = !isUploading && hondaService60("RESET_ECM", 0x03, status, fpLocalDiagSessionReady);
        // Both 00 and 01 occur in ANALIST reset log; adaptation remains unverified.
        const bool ok = ack; // both 00 and 01 observed; command ACK only
        JsonDocument res;
        res["type"] = "diag_reset_result";
        res["ok"] = ok;
        res["ack"] = ack;
        if (ack) res["status"] = status;
        res["adaptationVerified"] = false;
        res["note"] = ok ? "ECU merespons service 60/03; adaptasi belum diverifikasi" :
            "Reset ECM: tidak ada ACK valid atau transfer aktif";
        if (!ok) res["error"] = "Reset ECM tidak mendapat ACK valid";
        sendJson(res);
        delay(15);
        if (ack) {
            delay(80);
            hondaReadDtcAndEmit(true, true);
        } else sendHondaDtcEnd();
        if(!isUploading)fpOledDiagResult(ack?FPOledPhase::EcuResetAck:FPOledPhase::EcuResetFailed);
        markHondaDiagnosticFinished();
    }

    // 7. SCU YAMAHA / SUZUKI (YMSZ I2C EEPROM)
    else if (cmd == "ymsz_connect") {
        bool found = scanScuEeprom();
        JsonDocument res;
        res["type"] = "ymsz_connect_result";
        res["ok"] = found;
        res["brand"] = found ? "YAMAHA/SUZUKI" : "";
        res["eeprom"] = found ? "AT24C02" : "";
        res["size"] = found ? (int)scuEepromSize : 0;
        res["addr_count"] = found ? 1 : 0;
        res["addresses"] = found ? ("0x" + String(scuI2cAddr, HEX)) : "";
        res["error"] = found ? "" : "SCU tidak terdeteksi di jalur I2C";
        sendJson(res);
    }
    else if (cmd == "ymsz_disconnect") {
        scuEepromSize = 0;
    }
    else if (cmd == "ymsz_read_yamaha" || cmd == "ymsz_read_suzuki") {
        bool isSuzuki = (cmd == "ymsz_read_suzuki");
        bool ok = (scuEepromSize > 0) && readScuEepromBytes(scuEepromBuffer, scuEepromSize);
        JsonDocument res;
        res["type"] = isSuzuki ? "ymsz_suzuki_result" : "ymsz_yamaha_result";
        res["ok"] = ok;
        res["eeprom"] = "AT24C02";
        res["size"] = (int)scuEepromSize;
        res["keys"].to<JsonArray>();
        res["data_hex"] = ok ? encodeHex(scuEepromBuffer, scuEepromSize) : "";
        res["error"] = ok ? "" : "Gagal membaca EEPROM SCU";
        sendJson(res);
    }
    else if (cmd == "ymsz_delete_key") {
        int keyIdx = doc["key_idx"] | -1;
        bool ok = false;
        if (keyIdx >= 1 && keyIdx < 4 && scuEepromSize >= 64) {
            size_t offset = 48 + (keyIdx * 4);
            memset(&scuEepromBuffer[offset], 0xFF, 4);
            ok = writeScuEepromBytes(scuEepromBuffer, scuEepromSize);
        }
        JsonDocument res;
        res["type"] = "ymsz_delete_result";
        res["ok"] = ok;
        res["key_idx"] = keyIdx;
        res["error"] = ok ? "" : "Gagal menghapus key";
        sendJson(res);
    }
    else if (cmd == "ymsz_copy_read") {
        bool ok = (scuEepromSize > 0) && readScuEepromBytes(scuEepromBuffer, scuEepromSize);
        JsonDocument res;
        res["type"] = "ymsz_copy_read_result";
        res["ok"] = ok;
        res["size"] = (int)scuEepromSize;
        res["eeprom"] = "AT24C02";
        res["data_hex"] = ok ? encodeHex(scuEepromBuffer, scuEepromSize) : "";
        res["error"] = ok ? "" : "Gagal membaca backup SCU";
        sendJson(res);
    }
    else if (cmd == "ymsz_copy_write") {
        bool ok = (scuEepromSize > 0) && writeScuEepromBytes(scuEepromBuffer, scuEepromSize);
        JsonDocument res;
        res["type"] = "ymsz_copy_write_result";
        res["ok"] = ok;
        res["size"] = (int)scuEepromSize;
        res["mismatch"] = 0;
        res["error"] = ok ? "" : "Gagal menulis clone SCU";
        sendJson(res);
    }
    else if (cmd == "ymsz_file_write") {
        String b64 = doc["data"] | "";
        size_t len = decodeBase64(b64, scuEepromBuffer, sizeof(scuEepromBuffer));
        bool ok = (len > 0) && writeScuEepromBytes(scuEepromBuffer, len);
        JsonDocument res;
        res["type"] = "ymsz_file_write_result";
        res["ok"] = ok;
        res["size"] = (int)len;
        res["mismatch"] = 0;
        res["error"] = ok ? "" : "Gagal menulis file EEPROM";
        sendJson(res);
    }

    // 8. DIAGNOSTIK YAMAHA & PENYETELAN CO
    else if (cmd == "ymh_connect") {fpR60FiLabel="YAMAHA OBD1";const String hint=doc["protocolHint"] | "auto";fpYmhConnectCommand(hint.equalsIgnoreCase("fi"));}
    else if (cmd == "ymh_live_start") {
        fpR56ExpireHandoff();
        if(fpR56HandoffReady()){
            fpR51BootAck=false;fpYmhConnected=true;
            Serial.println("[R56 SYNC] LIVE_START consumed passive FI ACK; validate monitor before streaming");
        }
        JsonDocument res;res["type"]="ymh_live_result";res["ok"]=false;
        if(fpYmhConnected && !fpR6DiagActive && !fpR22CoPending && !isUploading && !fpWaitWrite && !fpRecoveryRequired && !fpAwaitReconnect && SerialBT.hasClient()){
            bool ready=true;if(fpYmhMode==FPYmhMode::FI){uint8_t f[5];ready=fpR5Refresh(f);}
            if(ready){ymhLiveInterval=constrain(doc["interval"]|100,50,1000);if(fpYmhMode!=FPYmhMode::FI&&ymhLiveInterval<100)ymhLiveInterval=100;fpR22LiveSeq=0;++fpR22LiveSession;ymhLiveActive=true;lastYmhLiveMs=millis()-ymhLiveInterval;res["interval"]=ymhLiveInterval;fpFiFailures=0;res["ok"]=true;res["rawOnly"]=fpYmhMode!=FPYmhMode::FI;res["sensorMapVerified"]=false;res["message"]="FI reference candidates / KWP raw only";}
            else{fpYmhStop();res["message"]="FI session lost; power cycle and reconnect";fpYmhStatus("ymh_disconnected");}
        }
        else {res["message"]="Connect Yamaha first or stop active DIAG/CO";if(!fpR6DiagActive&&!fpR22CoPending)fpYmhStatus("ymh_disconnected");}
        sendJson(res);
    }
    else if(cmd=="ymh_read_dtc"){
        fpR51BootAck=false;
        ymhLiveActive=false;JsonDocument res;res["type"]="ymh_dtc_result";res["ok"]=false;res["historyVerified"]=false;
        if(fpYmhConnected && fpYmhMode==FPYmhMode::KWP && !isUploading && !fpWaitWrite){uint8_t f[64];size_t n=0;if(fpYmhKwpReady()&&fpYmhKwpRead(0x18,0xFF,f,n)){res["ok"]=true;res["raw"]=encodeHex(f,n);res["rawOnly"]=true;}}
        if(fpYmhConnected && !fpR6DiagActive && fpYmhMode==FPYmhMode::FI && !isUploading && !fpWaitWrite)fpR5FiDtc(res);
        else res["message"]="Model-specific DTC decode/history not verified";
        sendJson(res);
    }
    else if (cmd == "ymh_co_set") {fpR22CoBlocked("set");}

    // 9. DIAGNOSTIK OBD2 GENERIK
    else if (cmd == "obd2_connect") {
        JsonDocument res;res["type"]="obd2_connect_result";res["ok"]=false;
        String proto=doc["protocol"].is<const char*>()?String(doc["protocol"].as<const char*>()):String(doc["protocol"]|0);
        String norm=proto;norm.toUpperCase();norm.replace(" ","");norm.replace("-","");norm.replace("_","");
        const bool canAuto=norm=="AUTO"||norm==""||norm=="0"||norm=="CAN";
        const bool can=canAuto||norm=="6"||norm=="7"||norm=="8"||norm=="9";
        const bool kwp=norm=="5"||norm=="KWP"||norm=="KLINE";
        const bool supported=can||kwp;
        if(!supported){res["error"]="Select AUTO, KWP fast init (5), or CAN 6-9";sendJson(res);return;}
        if(!fpR60DiagLink()||isUploading||fpWaitWrite||fpRecoveryRequired||fpAwaitReconnect||fpR6DiagActive||fpR6NeedsCycle||fpYmhConnected||fpR51BootAck||fpR22CoPending){res["error"]="ECU busy or Yamaha session active; stop and restore session first";sendJson(res);return;}
        if(fpR51ObdArmed){Serial.println("[R58 OBD2] Duplicate CONNECT; original deadline retained");return;}
        hondaLiveActive=false;hondaDiagSensorActive=false;ymhLiveActive=false;autoMapActive=false;
        detectedEcuId="";binUploadVerified=false;obdStop();
        fpR61Auto=canAuto&&norm!="CAN";fpR61OnlyKwp=kwp;fpR61Probe=0;
        fpR51ObdRate=(norm=="8"||norm=="9")?250:500;fpR51ObdExt=norm=="7"||norm=="9";
        fpR51ObdEpoch=fpBtEpoch.load(std::memory_order_relaxed);fpR51ObdNext=millis();fpR58ObdStarted=fpR51ObdNext;fpR51ObdArmed=true;
        fpR60View("YAMAHA OBD2","NYALAKAN KONTAK","WAIT ECU",30000);
        // OBD2 screen has its own connecting state; do not send Yamaha FI status.
        Serial.printf("[R61 OBD2] STANDBY %s; 30000 ms\n",fpR61Auto?"AUTO CAN/KWP":fpR61OnlyKwp?"KWP FAST INIT":"CAN");
    }
    else if (cmd == "obd2_live_start") {
        obdClearArmed=false;obd2LiveActive=false;
        if(obdLink==ObdLink::Off||!obdCanGuard()||!SerialBT.hasClient())return;
        // bitmap extensions are requested only when the ECU advertised them.
        obdSupported20=obdSupported40=0;
        if(obdPidSupported(0x20))obdSupported20=fpR56ReadBitmap(0x20);
        if(obdPidSupported(0x40))obdSupported40=fpR56ReadBitmap(0x40);
        obd2LiveInterval=constrain(doc["interval"]|200,150,2000);obd2LiveActive=obdHasLivePid();obdLiveMask=0;obdSlot=0;obdMisses=0;obdSampleSeq=0;++obdSession;
        Serial.printf("[R56 OBD2] live=%d bitmap00=%08lX bitmap20=%08lX bitmap40=%08lX\n",int(obd2LiveActive),(unsigned long)obdSupported,(unsigned long)obdSupported20,(unsigned long)obdSupported40);
    }
    else if (cmd == "obd2_live_stop") {obd2LiveActive=false;}
    else if (cmd == "ota_abort") {
        if (isUploading && isOtaUpload) abortUpload("OTA dibatalkan oleh aplikasi");else sendLog("Tidak ada OTA aktif");
    }
    else if (cmd == "obd2_clear_dtc") {
        if(obdClearArmed){fpR56ClearDtc();return;}
        if(fpR61ClearPending)return;
        if(!fpR59PanelReady.load()||!SerialBT.hasClient()||obdLink==ObdLink::Off||!obdCanGuard()){fpR56ClearDtc();return;}
        obdDtc();
        if(!obdDtcReadValid){fpR56ClearDtc();return;}
        if(!fpR61ReadCount){JsonDocument r;r["type"]="obd2_clear_result";r["ok"]=true;r["attempted"]=false;r["remaining"]=0;r["ack"]=false;r["message"]="No confirmed DTC; no clear sent";sendJson(r);return;}
        fpR61ClearPending=true;fpR61PendingAt=millis();fpR61PendingEpoch=fpBtEpoch.load(std::memory_order_relaxed);
        fpR60View("CLEAR DTC?","HOLD # 1.5 SEC","ENGINE OFF / * NO",30000);
    }
    else if (cmd == "obd2_get_vin") {obd2LiveActive=false;if(!isUploading)obdVin();else{JsonDocument r;r["type"]="obd2_vin_result";r["ok"]=false;r["error"]="Transfer active";sendJson(r);}}
    else if (cmd == "obd2_read_dtc") {obd2LiveActive=false;if(!isUploading)obdDtc();else{JsonDocument r;r["type"]="error";r["cmd"]="obd2_read_dtc";r["ok"]=false;r["message"]="Transfer active";sendJson(r);}}
    else if (cmd == "ymh_clear_dtc") {
        JsonDocument res;
        res["type"] = "error";
        res["cmd"] = cmd;
        res["ok"] = false;
        res["message"] = "Backend ECU belum tervalidasi";
        sendJson(res);
        fpYmhStatus("ymh_clear_dtc_failed");
    }
    else if (cmd == "ymh_co_enter") {fpR55CoEnter();}
    else if (cmd == "ymh_co_save") {fpR22CoBlocked("save");}
    else if (cmd == "ymh_diag_cmd") {
        if(fpR22CoPending){const String key=doc["cmd"]|"";Serial.printf("[R55 CO] APK button=%s; NO CO ADJUST/SAVE TX\n",key.c_str());fpR22CoBlocked(key.c_str());}
        else fpR6DiagButton(String(doc["cmd"] | ""));
    }
    else if (cmd == "ymh_diag_enter") {
        const String hint=doc["protocolHint"]|"fi";
        if(!hint.equalsIgnoreCase("fi")&&!hint.equalsIgnoreCase("obd1")){
            JsonDocument r;r["type"]="error";r["cmd"]=cmd;r["ok"]=false;r["message"]="Only FI DIAG is implemented; OBD2-specific DIAG unverified";sendJson(r);fpYmhStatus("ymh_diag_failed");return;
        }
        fpR6DiagEnter();
    }
    else if (cmd == "ymh_raw_cmd") {
        JsonDocument res;
        res["type"] = "error";
        res["cmd"] = cmd;
        res["ok"] = false;
        res["message"] = "Backend ECU belum tervalidasi";
        sendJson(res);
    }
    else if (cmd == "ymh_reset_isc") {
        JsonDocument res;
        res["type"] = "error";
        res["cmd"] = cmd;
        res["ok"] = false;
        res["message"] = "Backend ECU belum tervalidasi";
        sendJson(res);
        fpYmhStatus("ymh_reset_isc_failed");
    }

}

// ==========================================
// STREAMING TELEMETRI PERIODIK
// ==========================================
// V18: FLASHPRO Android EspBluetoothService.parseAndEmit expects
// diag_sensor (NOT diag_sensor_data) and DiagSensorFrame field names.
// Keep legacy telemetry fields for serial trace; never synthesize unsupported sensors.
static void fpPublishHondaSample(JsonDocument& doc, bool diagnostic, uint8_t table) {
    if (diagnostic) {
        doc["type"] = "diag_sensor";
        doc["tableType"] = table;
        doc["tps_deg"] = doc["tps"].as<float>();
        if (!doc["tpsVoltage"].isNull()) doc["tps_v"] = doc["tpsVoltage"].as<float>();
        if (!doc["ect"].isNull()) doc["ect_c"] = doc["ect"].as<float>();
        if (!doc["iat"].isNull()) doc["iat_c"] = doc["iat"].as<float>();
        if (!doc["map"].isNull()) doc["map_kpa"] = doc["map"].as<int>();
        if (!doc["batt"].isNull()) doc["bat"] = doc["batt"].as<float>();
        if (!doc["inj"].isNull()) doc["inj_ms"] = doc["inj"].as<float>() / 1000.0f;
        if (!doc["ign"].isNull()) doc["ign_deg"] = doc["ign"].as<float>();
    }
    sendJson(doc);
}

void handleTelemetryStreaming() {
    unsigned long now = millis();
    if(fpR50DiagArmed){fpR50DiagWaitTick();return;}
    if(fpR55CoProbe.active()){fpR55CoTick();return;}
    if(fpR22CoPending)return;
    if(fpR51ObdArmed){fpR51ObdTick();return;}
    // Generic boot ACK must never cause monitor traffic without explicit feature selection.
    if(fpR51BootAck){fpR56ExpireHandoff();return;}
    if(fpR6DiagActive){fpR6DiagTick();return;}
    if(fpYmhConnected){if(ymhLiveActive && now-lastYmhLiveMs>=ymhLiveInterval){lastYmhLiveMs=now;fpYmhLiveTick();}return;}
    if(obd2LiveActive&&obdLink!=ObdLink::Off){if(now-lastObd2LiveMs>=obd2LiveInterval){lastObd2LiveMs=now;obdLiveTick();}return;}

    if(obdLink!=ObdLink::Off)return; // R56: passive after STOP; no unsolicited ECU polling

    // Streaming Live Data Honda (Remap & Diagnostik)
    if ((hondaLiveActive && now - lastHondaLiveMs >= hondaLiveInterval) ||
        (hondaDiagSensorActive && now - lastHondaDiagMs >= hondaDiagInterval)) {
        
        if (hondaLiveActive) lastHondaLiveMs = now;
        if (hondaDiagSensorActive) lastHondaDiagMs = now;

        uint8_t table11[64];
        size_t tableLen = 0;
        const bool shLive = fpIsShindengenLive();
        bool hasRealData = !isSimulationMode && (shLive ? fpReadShLive(table11,tableLen) : hondaReadSensorTable11(table11, tableLen));

        JsonDocument doc;
        const bool diagnostic = hondaDiagSensorActive && !hondaLiveActive;
        doc["type"] = diagnostic ? "diag_sensor" : "live_data";

        if (hasRealData && tableLen == 24 && table11[3]==0x17) {
            FPShLive v{};
            if (!fpDecodeTable17(table11,tableLen,v)) return;
            doc["rpm"]=v.rpm;
            doc["tps"]=fpTable17Tps(v.tpsRaw);
            doc["tpsRaw"]=v.tpsRaw;
            doc["tpsVoltage"]=v.tpsVoltRaw*(5.0f/256.0f);
            if(v.tempRaw!=0xFF) doc["ect"]=float(v.tempRaw)-40.0f;
            if (diagnostic && table11[8]!=0xFF) doc["ect_v"]=table11[8]*(5.0f/256.0f);
            // Table 17 capture does not establish IAT/MAP; do not invent values.
            doc["iat"]=nullptr; doc["map"]=nullptr;
            doc["batt"]=v.battRaw/10.0f;
            doc["inj"]=uint32_t(v.injRaw)*4U; // candidate 1/250 ms per count -> us
            doc["ign"]=v.ignRaw*0.5f-64.0f;
            doc["sensorCalibrationVerified"]=false;
            doc["table"]=0x17; doc["raw17"]=encodeHex(table11,tableLen);
            doc["iatValid"]=false; doc["mapValid"]=false;
            // Publish main sample first; auxiliary polls cannot delay TPS UI.
            Serial.printf("[LIVE T17] RPM=%u TPS_RAW=%u TPS=%.1f BAT=%.1f\n",unsigned(v.rpm),unsigned(v.tpsRaw),fpTable17Tps(v.tpsRaw),v.battRaw/10.0f);
            fpPublishHondaSample(doc, diagnostic, 0x17);
        } else if (hasRealData && tableLen >= 18) {
            uint16_t rpm = (table11[4] << 8) | table11[5];
            float tps = table11[7] * 0.5f;
            float ect = (float)table11[9] - 40.0f;
            float iat = (float)table11[11] - 40.0f;
            uint8_t mapKpa = table11[12];
            float batt = table11[13] / 10.0f;
            uint16_t injUs = (table11[14] << 8) | table11[15];
            float ignAdv = ((float)table11[16] * 0.5f) - 64.0f;

            doc["rpm"] = rpm;
            doc["tps"] = tps;
            if (diagnostic && table11[6]!=0xFF) doc["tpsVoltage"] = table11[6]*(5.0f/256.0f);
            if (diagnostic && table11[8]!=0xFF) doc["ect_v"] = table11[8]*(5.0f/256.0f);
            doc["ect"] = ect;
            doc["iat"] = iat;
            doc["map"] = mapKpa;
            doc["batt"] = batt;
            doc["inj"] = injUs;
            doc["ign"] = ignAdv;
            doc["sensorCalibrationVerified"] = false;
            doc["raw11"] = encodeHex(table11, tableLen);
            uint8_t aux[64]; size_t auxLen = 0;
            // Only diagnostic streaming: leave remap live data timing unchanged.
            if (hondaDiagSensorActive && !hondaLiveActive) {
                bool aux20 = hondaReadAuxTable(0x20, aux, auxLen);
                doc["table20Valid"] = aux20;
                if (aux20) doc["raw20"] = encodeHex(aux, auxLen);
                bool auxD1 = hondaReadAuxTable(0xD1, aux, auxLen);
                doc["tableD1Valid"] = auxD1;
                if (auxD1) doc["rawD1"] = encodeHex(aux, auxLen);
            }
            fpPublishHondaSample(doc, diagnostic, table11[3]);
        } else if (isSimulationMode) {
            doc["rpm"] = 1450 + random(-30, 30);
            doc["tps"] = 0.0;
            doc["ect"] = 82.0;
            doc["iat"] = 34.0;
            doc["map"] = 32;
            doc["batt"] = 14.1;
            doc["inj"] = 2150;
            doc["ign"] = 12.5;
            fpPublishHondaSample(doc, diagnostic, 0);
        }
    }
}

// ==========================================
// SETUP & MAIN LOOP
// ==========================================
// Button actions reuse the existing JSON router. Fresh real Honda ID is
// mandatory, including when no Bluetooth client is connected.
static bool fpR59LocalAllowed(){
    return fpR59PanelReady.load()&&!SerialBT.hasClient()&&fpR47DiagnosticIdle()&&
           !fpR51BootAck&&!fpR22CoPending&&!fpR53OffDelay&&!fpR53SecondBoot;
}
static void fpButtonAction(uint8_t action){
    if(!fpR59LocalAllowed())return;
    const char* command=action==8?"connect_ecm":action==1?"diag_read_dtc":action==2?"diag_clear_dtc":"diag_reset_ecm";
    if(action!=1&&action!=2&&action!=4&&action!=8)return;
    if(fpR50DiagArmed||fpR51ObdArmed||isUploading||fpWaitWrite||fpAwaitReconnect||fpRecoveryRequired||obdLink!=ObdLink::Off||ymhLiveActive||fpYmhConnected||fpR6NeedsCycle||autoMapActive)return;
    Serial.printf("[BUTTON] %s\n",command);
    fpOledPhase(FPOledPhase::Detect);
    const String previous=detectedEcuId;
    String actual;
    bool ok=previous.length()>0&&!isSimulationMode&&hondaReadEcmId(actual);
    if(!ok)ok=hondaKlineWakeup()&&hondaReadEcmId(actual);
    HondaEcuInfo info;
    if(!ok||!lookupHondaEcu(actual,info)||(info.vendor!=1&&info.vendor!=2)){
        detectedEcuId="";isSimulationMode=false;hondaLiveActive=false;hondaDiagSensorActive=false;
        fpOledEcu(false,"","",false,false);
        Serial.println("[BUTTON BLOCKED] no known live Honda ECM ID");return;
    }
    detectedEcuId=actual;isSimulationMode=false;
    fpOledEcu(true,actual.c_str(),info.partNumber,false,false);
    if(action==8){fpR60View("HONDA","ECM CONNECTED",actual.c_str());return;}
    if(previous.length()&&!actual.equalsIgnoreCase(previous)){
        binUploadVerified=false;fpWaitWrite=false;hondaLiveActive=false;hondaDiagSensorActive=false;
        Serial.println("[BUTTON BLOCKED] ECU changed; press again to confirm new ECU");return;
    }
    if(!fpR59LocalAllowed()){Serial.println("[R59 BUTTON] session changed; no action");return;}
    fpLocalDiagSessionReady=true; // live ECM ID just validated; avoid redundant Keihin wakeup
    processCommand(String("{\"type\":\"")+command+"\"}");
    fpLocalDiagSessionReady=false;
}
// Local ownership is only entered through the physical buttons, never a JSON field.
static bool fpR60MenuAllowed(){return fpR59PanelReady.load()&&!SerialBT.hasClient()&&fpR44Idle()&&!isSimulationMode&&!fpR39Armed&&!hondaLiveActive&&!hondaDiagSensorActive&&!autoMapActive;}
static void fpR60EndLocal(){
    if(!fpR60Owner)return;
    const bool fi=fpR60Owner==1||fpR60Owner==4;
    if(fi){if(fpR53OffDelay||fpR53SecondBoot||fpR55CoProbe.active())fpR6NeedsCycle=true;fpYmhStop();fpR8Recording=false;YamahaKLineSerial.end();fpKlineIdlePins(KLINE_TX_PIN,KLINE_RX_PIN);}
    else{fpR51ObdCancel();obdStop();}
    fpR60Owner=0;fpR60ConfirmAt=0;fpButtons.cancel(millis());
}
static void fpR60StartLocal(uint8_t action){
    if(!fpR60MenuAllowed()||fpR60Owner)return;
    if(action<16){if(!fpR59LocalAllowed()){fpR60View("HONDA","ECU BUSY","POWER CYCLE IF DIAG");return;}fpR60ViewClear();fpButtonAction(action);return;}
    if(action==16||action==17){
        if(fpYmhConnected||fpR50DiagArmed||fpR51BootAck||fpR22CoPending||obdLink!=ObdLink::Off){fpR60View("YAMAHA OBD1","SESSION BUSY","STOP FIRST");return;}
        if(action==17&&!fpR55CoBenchEnabled){fpR60View("SETTING CO","PROTOCOL NOT VALID","BENCH PROBE ONLY");return;}
        fpR60Owner=action==16?1:4;fpR60OwnerEpoch=fpBtEpoch.load(std::memory_order_relaxed);
        if(action==16)fpR6DiagEnter();else fpR55CoEnter();
        if(!fpR50DiagArmed&&!fpR6DiagActive&&!fpR55CoProbe.active())fpR60EndLocal();return;
    }
    if(action==18||action==19){
        if(!fpR59LocalAllowed()){fpR60View("YAMAHA OBD2","ECU BUSY","POWER CYCLE IF DIAG");return;}
        fpR60Owner=action==18?2:3;fpR60OwnerEpoch=fpBtEpoch.load(std::memory_order_relaxed);
        fpR61Auto=true;fpR61OnlyKwp=false;fpR61Probe=0;fpR51ObdRate=500;fpR51ObdExt=false;fpR51ObdEpoch=fpR60OwnerEpoch;
        detectedEcuId="";binUploadVerified=false;obdStop();fpR51ObdNext=millis();fpR58ObdStarted=fpR51ObdNext;fpR51ObdArmed=true;
        fpR60View("YAMAHA OBD2","NYALAKAN KONTAK","WAIT ECU",30000);
    }
}
static bool fpR61KeepConfirmLink(){
 if(obdLink!=ObdLink::KWP||uint32_t(millis()-fpR61KwpAt)<1800U)return true;
 ObdPacket p{};return obdRequest(1,0,&p,1)&&p.len==6;
}
static void fpR60LocalTick(){
    if(!fpR60Owner)return;
    if(!fpR60LocalLink()||!fpR60MenuAllowed()){fpR60EndLocal();return;}
    if(fpR60Owner==1||fpR60Owner==4){
        if(fpR50DiagArmed)fpR50DiagWaitTick();else if(fpR55CoProbe.active())fpR55CoTick();else if(fpR6DiagActive)fpR6DiagTick();
        if(!fpR50DiagArmed&&!fpR55CoProbe.active()&&!fpR6DiagActive)fpR60EndLocal();return;
    }
    if(fpR51ObdArmed){fpR51ObdTick();if(fpR51ObdArmed)return;
        if(obdLink==ObdLink::Off){fpR60EndLocal();return;}
        fpR60View("OBD2 READ DTC","PROCESSING");obdDtc();
        if(fpR60Owner==3&&obdDtcReadValid&&fpR61ReadCount){fpR60ConfirmAt=millis();fpR60View("CLEAR DTC?","HOLD # 1.5 SEC","ENGINE OFF / * NO",30000);fpButtons.cancel(millis());return;}
        fpR60EndLocal();return;
    }
    if(fpR60Owner==3&&obdDtcReadValid){if(uint32_t(millis()-fpR60ConfirmAt)<30000U&&fpR61KeepConfirmLink())return;fpR60View("CLEAR DTC","CONFIRM TIMEOUT","NO CLEAR SENT");} // wait explicit physical confirmation, no automatic clear
    fpR60EndLocal();
}
static void fpButtonsPoll(bool transportIdle){
    if(fpR61ClearPending){
        const bool valid=fpR59PanelReady.load()&&SerialBT.hasClient()&&fpBtEpoch.load(std::memory_order_relaxed)==fpR61PendingEpoch&&obdCanGuard()&&obdDtcReadValid&&uint32_t(millis()-fpR61PendingAt)<30000U;
        if(!valid){fpR61ClearPending=false;obdClearArmed=false;obdDtcReadValid=false;fpButtons.cancel(millis());JsonDocument r;r["type"]="obd2_clear_result";r["ok"]=false;r["attempted"]=false;r["error"]="Confirmation timeout or link lost";sendJson(r);return;}
        if(!transportIdle){fpButtons.cancel(millis());return;}
        const uint8_t bits=(digitalRead(BTN_UP_PIN)==HIGH?1:0)|(digitalRead(BTN_DOWN_PIN)==HIGH?2:0)|(digitalRead(BTN_ENTER_PIN)==HIGH?4:0)|(digitalRead(BTN_BACK_PIN)==HIGH?8:0);
        const uint8_t key=fpButtons.sample(bits,millis(),true);
        if(key==8){fpR61ClearPending=false;obdDtcReadValid=false;fpButtons.cancel(millis());JsonDocument r;r["type"]="obd2_clear_result";r["ok"]=false;r["attempted"]=false;r["error"]="Cancelled";sendJson(r);return;}
        if(key==4&&fpButtons.lastHeld>=1500){fpR61ClearPending=false;fpButtons.cancel(millis());fpR56ClearArm();fpR56ClearDtc();return;}
        if(!fpR61KeepConfirmLink()){fpR61ClearPending=false;obdDtcReadValid=false;JsonDocument r;r["type"]="obd2_clear_result";r["ok"]=false;r["attempted"]=false;r["error"]="K-Line session lost; read again";sendJson(r);}
        return;
    }
    const bool allowed=transportIdle&&fpR60MenuAllowed();
    if(!allowed){fpButtons.cancel(millis());fpR59MenuClose();if(!fpR60LocalLink())fpR60EndLocal();return;}
    uint8_t bits=(digitalRead(BTN_UP_PIN)==HIGH?1:0)|(digitalRead(BTN_DOWN_PIN)==HIGH?2:0)|
                 (digitalRead(BTN_ENTER_PIN)==HIGH?4:0)|(digitalRead(BTN_BACK_PIN)==HIGH?8:0);
    const uint8_t key=fpButtons.sample(bits,millis(),true);
    if(!key)return;
    if(fpR60Owner){
        if(key==8){fpR60EndLocal();fpR60ViewClear();fpR59MenuSet(1,0);return;}
        if(fpR60Owner==1&&fpR6DiagActive){if(key==1)fpR6DiagButton("up");else if(key==2)fpR6DiagButton("down");else if(key==4)fpR6DiagButton("enter");return;}
        if(fpR60Owner==3&&!fpR51ObdArmed&&obdDtcReadValid&&key==4&&fpButtons.lastHeld>=1500&&uint32_t(millis()-fpR60ConfirmAt)<30000U){
            fpR60View("OBD2 CLEAR DTC","CHECK RPM / ACK");fpR56ClearArm();fpR56ClearDtc();fpR60EndLocal();return;
        }
        return;
    }
    uint8_t menu,selected;FPOledPhase phase;
    portENTER_CRITICAL(&fpOledMux);menu=fpOledState.menu;selected=fpOledState.selected;phase=fpOledState.phase;portEXIT_CRITICAL(&fpOledMux);
    if(phase==FPOledPhase::Recovery||phase==FPOledPhase::FinalAck||phase==FPOledPhase::Reconnected)return;
    if(!menu&&key==8){fpR60ViewClear();fpR59MenuSet(1,0);return;}
    if(key==4||key==8)fpR60ViewClear();
    const uint8_t action=fpR59MenuStep(menu,selected,key,fpButtons.lastHeld);
    fpR59MenuSet(menu,selected);
    if(action){fpR60StartLocal(action);fpButtons.cancel(millis());}
}

void setup() {
    Serial.begin(115200);
    fpKlineIdlePins(KLINE_TX_PIN,KLINE_RX_PIN);
    Serial.println("[BUILD PATCH] FLASHPRO R61 / OBD2 AUTO CAN/KWP / DTC READBACK; EXPERIMENTAL");
    {Preferences prefs;fpR44RegistryReady=prefs.begin("fp_recovery44",false);if(fpR44RegistryReady)prefs.end();}
    Serial.printf("[R44 RECOVERY REGISTRY] ready=%d auto=%d; registered bench tuples only\n",int(fpR44RegistryReady),int(fpR44AutoEnabled));
    Serial.printf("[R40 RECOVERY CONFIG] raw=%s original=%s; verify physical ECU and original backup before WRITE\n",FP_R40_RECOVERY_RAW,FP_R40_RECOVERY_ORIGINAL);
    Serial.printf("[K56 MULTIROM] bench enabled=%d; explicit WRITE required; hardware compatibility NOT VERIFIED\n", int(FP_K56_MULTIROM_BENCH));
    fpStackReport("BOOT");
    Serial.println("[INTERFACE] SS34 non-inverting, 10400 8N1; shared UART2");
    Serial.println("[BUILD] FLASHPRO R60 / R59 BASE / OLED + 4 KEYS / TX/RX LED GPIO4");
    Serial.printf("[UART MAP] Honda/Yamaha UART2 RX=%d TX=%d\n",KLINE_RX_PIN,KLINE_TX_PIN);
    pinMode(LED_STATUS_PIN, OUTPUT);
    digitalWrite(LED_STATUS_PIN, LOW);
    fpBtLedSet(false);
    fpLedActivityBegin();
    fpButtonsBegin();

    // 1. Baca ID pabrik sebelum Bluetooth diinisialisasi.
    initFactoryChipId();

    // 2. Inisialisasi Filesystem & I2C
    // No implicit format: partition migration may need explicit uploadfs.
    fpSpiffsMounted = SPIFFS.begin(false);
    if (!fpSpiffsMounted) {
        Serial.println("[ERR] SPIFFS mount failed; install partitions.csv and initialize via uploadfs (erases filesystem)");
    }
    fpStorageLog("BOOT");
    Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);
    fpOledBegin();

    // 3. Mulai Bluetooth Classic SPP
    if (!fpBtBegin()) {
        fpBtBondStart(false);
        Serial.println("[ERR] Gagal inisialisasi Bluetooth!");
    } else {
        Serial.println("[BT] Aktif dengan nama: " + String(BT_DEVICE_NAME));
        fpBtBondStart(true);
    }
}

// SPP is a byte stream: JSON can be split or concatenated without CR/LF.
struct FPJsonFramer {
    enum Result { Ignore, Append, Complete, Drop };
    unsigned depth = 0;
    bool quoted = false, escaped = false;
    void reset() { depth = 0; quoted = false; escaped = false; }
    Result feed(char c) {
        if (!depth) {
            if (c != '{') return Ignore;
            depth = 1;
            return Append;
        }
        if (quoted) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') quoted = false;
            return Append;
        }
        if (c == '"') quoted = true;
        else if (c == '{') {
            if (depth >= 32) { reset(); return Drop; }
            ++depth;
        } else if (c == '}') {
            if (--depth == 0) { reset(); return Complete; }
        } else if (c == '\n' || c == '\r') {
            // JSON line protocol: a newline before closing root is truncated.
            reset(); return Drop;
        }
        return Append;
    }
};

// Run only on explicit serial command after the operator has power-cycled ECU.
// No automatic selection, unlock, erase, resend, or alternate protocol probe.
static void fpR43InspectAfterCycle(){
 if(!fpRecoveryRequired || isUploading || fpAwaitReconnect){Serial.println("[R43 INSPECT] not in failed programming state");return;}
 String raw;bool ok=hondaKlineWakeup()&&hondaReadEcmId(raw);
 Serial.printf("[R43 INSPECT] link=%d raw=%s lastProfile=%s lastRaw=%s lastImage=%s ackedBlocks=%u ackedBytes=%u; WRITE LOCK RETAINED\n",int(ok),raw.c_str(),fpR43FailedProfile.c_str(),fpR43FailedRaw.c_str(),fpR43FailedImage.c_str(),fpR43FailedBlocks,fpR43FailedBytes);
 JsonDocument r;r["type"]="detect_result";r["success"]=ok;r["protocol"]="HONDA";
 r["rawId"]=raw;r["ecmId"]=raw;r["identityVerified"]=false;
 r["recoveryCandidate"]=ok;r["recoveryRequired"]=true;r["flashSupported"]=false;
 r["lastProfileId"]=fpR43FailedProfile;r["lastImageId"]=fpR43FailedImage;
 r["ackedBlocks"]=fpR43FailedBlocks;r["ackedBytes"]=fpR43FailedBytes;
 r["error"]=ok?"Read-only inspection; restart FLASHPRO after confirming ECU and backup":"No valid Honda response; inspect hardware";
 if(const FPProfile* p=fpProfile(fpR43FailedProfile)){
   r["model"]=String("RECOVERY CANDIDATE ")+p->model;r["candidateProfileId"]=p->id;
   r["candidateSizeKB"]=p->size/1024;r["candidateFlashBase"]=p->base;
 }
 if(SerialBT.hasClient())sendJson(r);
}
static void fpR39SelectSerial(const String& line){
 String arg=line.substring(16);arg.trim();int a=arg.indexOf(' '),b=a>=0?arg.indexOf(' ',a+1):-1;String err;
 bool ok=false;if(a>0 && b>a+1)ok=fpR39Select(arg.substring(0,a),arg.substring(a+1,b),arg.substring(b+1),true,err);
 else err="Usage: RECOVERY SELECT <originalID> <rawID> <originalBackupSHA256>";
 Serial.println(ok?"[R39 RECOVERY] selected; repeat ECU INFO in APK":"[R39 RECOVERY] "+err);
}
static void fpR44RegisterSerial(const String& line){
 String arg=line.substring(18);arg.trim();int a=arg.indexOf(' '),b=a>=0?arg.indexOf(' ',a+1):-1;String err;
 bool ok=false;if(a>0&&b>a+1)ok=fpR44Register(arg.substring(0,a),arg.substring(a+1,b),arg.substring(b+1),err);
 else err="Usage: RECOVERY REGISTER <originalID> <rawID> <originalBackupSHA256>";
 Serial.println(ok?"[R44 REGISTER] saved/known tuple; repeat INFO; no erase":"[R44 REGISTER] "+err);
}
void loop() {
    // R48: block at entry, including disconnected and early-return paths.
    // CONFIG_FREERTOS_HZ=1000 gives 1 ms; otherwise one actual RTOS tick.
    vTaskDelay(1);
    fpBtBondPoll();
    // Timeout keamanan jika upload BIN/OTA macet di tengah jalan (> 10 detik)
    if (isUploading && (millis() - lastUploadActivityMs > 10000)) {
        abortUpload("Timeout transfer data dari aplikasi");
    }

    if(Serial.available())fpButtons.cancel(millis());
    // Explicit local fallback if the Android app stops at upload_result.
    static String localLine;static bool localOverflow=false;
    for(unsigned budget=256;budget>0&&Serial.available();--budget){int localByte=Serial.read();if(localByte<0)break;char c=char(localByte);if(c=='\n'||c=='\r'){if(!localOverflow){localLine.trim();if(localLine=="RECOVERY INSPECT AFTER CYCLE"&&!isUploading){fpR43InspectAfterCycle();}else if(localLine.startsWith("RECOVERY REGISTER ")){fpR44RegisterSerial(localLine);}else if(localLine.startsWith("RECOVERY FORGET ")){fpR44Forget(localLine.substring(16));}else if(localLine=="RECOVERY AUTO OFF"){fpR44SetAuto(false);}else if(localLine=="RECOVERY AUTO ON"){fpR44SetAuto(true);}else if(localLine.startsWith("RECOVERY SELECT ")){fpR39SelectSerial(localLine);}else if(localLine=="RECOVERY CANCEL"&&!isUploading){fpR44AutoEnabled=false;fpR39Armed=false;fpR39FreshInfo=false;fpWaitWrite=false;binUploadVerified=false;detectedEcuId="";Serial.println("[R39 RECOVERY] cancelled; new INFO/upload required");}else if(localLine=="INFO"&&!isUploading){processCommand("{\"type\":\"cmd\",\"name\":\"INFO\"}");}else if(localLine=="BT RESET"&&!isUploading){Serial.println("[BT RESET] restarting SPP only; ECU state retained");fpBtBondReady=false;SerialBT.end();delay(300);bool ok=fpBtBegin();fpBtBondStart(ok);Serial.printf("[BT RESET] ok=%d\n",int(ok));fpBtEpoch.fetch_add(1,std::memory_order_relaxed);}else if(localLine=="YM CO PROBE ON"&&!isUploading){if(!fpR50DiagArmed&&!fpR51ObdArmed&&!fpR6DiagActive&&!fpYmhConnected&&!fpR22CoPending&&!fpWaitWrite&&!fpRecoveryRequired&&!fpAwaitReconnect&&!hondaLiveActive&&!hondaDiagSensorActive&&!autoMapActive&&obdLink==ObdLink::Off){fpR55CoBenchEnabled=true;Serial.println("[R55 CO] BENCH MENU PROBE ENABLED; ENGINE OFF; NO ADJUST/SAVE");}else Serial.println("[R55 CO] Stop sessions before enabling bench probe");}else if(localLine=="YM CO PROBE OFF"&&!isUploading){fpR55CoBenchEnabled=false;if(fpR22CoPending){fpYmhStop();fpR6NeedsCycle=true;fpR8Recording=false;fpYmhStatus("ymh_diag_stopped");}Serial.println("[R55 CO] BENCH MENU PROBE DISABLED");}else if(localLine=="YM CONNECT"&&!isUploading){processCommand("{\"type\":\"ymh_connect\"}");}else if(localLine=="YM LIVE"&&!isUploading){processCommand("{\"type\":\"ymh_live_start\"}");}else if(localLine=="YM STOP"&&!isUploading){processCommand("{\"type\":\"ymh_live_stop\"}");}else if(localLine=="YM DTC"&&!isUploading){processCommand("{\"type\":\"ymh_read_dtc\"}");}else if(localLine=="OBD CLEAR ARM"&&!isUploading){fpR56ClearArm();}else if(localLine=="OBD CLEAR DISARM"){obdClearArmed=false;Serial.println("[R56 CLEAR] disarmed");}else if(localLine=="OBD BENCH"&&!isUploading){if(fpR50DiagArmed||fpR51ObdArmed||fpR6DiagActive||fpR6NeedsCycle||fpYmhConnected||ymhLiveActive||hondaLiveActive||hondaDiagSensorActive||autoMapActive||obdLink!=ObdLink::Off||!obdCanGuard()){Serial.println("[R20 BENCH] blocked: active ECU session or recovery");}else{Serial.println("[R20 BENCH] isolated CAN only, no ECU; self reception test");bool ok=obdBenchTest();Serial.printf("[R20 BENCH] %s; ECU_CONNECTED=0\n",ok?"PASS":"FAIL");}}else if(localLine=="REV TEST"&&!isUploading){fpR4SelfTest();}else if(localLine.startsWith("REV ECU ")&&!isUploading){fpR4ShowHonda(localLine.substring(8));}else if(localLine.startsWith("YM CHECK ")&&!isUploading){String arg=localLine.substring(9);int split=arg.indexOf(' ');if(split>0){String ecu=arg.substring(0,split),sw=arg.substring(split+1);sw.trim();fpR4YamahaCheck(ecu,sw);}else Serial.println("Usage: YM CHECK <ECU> <SW>");}else if(localLine=="SPIFFS LIST"&&!isUploading){fpR42SpiffsList();}else if(localLine=="SPIFFS INFO"&&!isUploading){fpStorageLog("INFO");}else if(localLine=="BIN CHECK"&&!isUploading){processCommand("{\"type\":\"bin_check\"}");}else if(localLine=="SH CHECK"&&!isUploading){processCommand("{\"type\":\"sh_check\"}");}else if(localLine=="WRITE BENCH"&&!isUploading){processCommand("{\"type\":\"cmd\",\"name\":\"WRITE\"}");}}localLine="";localOverflow=false;}else if(!localOverflow){if(localLine.length()<128)localLine+=c;else localOverflow=true;}}
    static FPJsonFramer framer;
    static bool discardUntilEol = false;
    static uint32_t lastBtByte = 0;
    static bool previousClient = false;
    static uint32_t previousEpoch=0;
#if FP_BT_MODERN_API
    if (SerialBT.peerCount() > 1) {
        fpButtons.cancel(millis());
        fpR60EndLocal();
        Serial.println("[BT LINK] Multiple peers; disconnecting to protect single-client ECU session");
        SerialBT.disconnect();
        fpBtLinkChanged();
        if (isUploading) abortUpload("Multiple Bluetooth peers; repeat upload");
        fpR39Armed=false;fpR39FreshInfo=false;fpWaitWrite=false;binUploadVerified=false;detectedEcuId="";
        fpOledLink(false,fpRecoveryRequired,fpAwaitReconnect);
        hondaLiveActive=false;hondaDiagSensorActive=false;fpYmhStop();autoMapActive=false;fpR51ObdCancel();obdStop();
        framer.reset();rxBuffer="";discardUntilEol=false;
        while (SerialBT.available()) { if (SerialBT.read() < 0) break; fpBackgroundCooperate(); }
        return;
    }
#endif
    bool client = SerialBT.hasClient();
    uint32_t epoch=fpBtEpoch.load(std::memory_order_relaxed);
    if (client != previousClient || epoch != previousEpoch) {
        fpButtons.cancel(millis());
        Serial.printf("[BT LINK] client=%d\n", (int)client);
        framer.reset(); rxBuffer = ""; discardUntilEol = false;
        previousClient = client; previousEpoch=epoch;
        fpR60EndLocal();
        // Session boundaries must not carry partial uploads or stale streaming.
        hondaLiveActive=false;hondaDiagSensorActive=false;fpYmhStop();autoMapActive=false;fpR51ObdCancel();obdStop();
        if(isUploading)abortUpload("Bluetooth session changed; repeat upload");
        fpR39Armed=false;fpR39FreshInfo=false;fpWaitWrite=false;binUploadVerified=false;detectedEcuId="";
        fpOledLink(client,fpRecoveryRequired,fpAwaitReconnect);
        if(!client){
            esp_err_t rc=esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE,ESP_BT_GENERAL_DISCOVERABLE);
            Serial.printf("[BT REARM] discoverable/connectable rc=%d; ECU state retained\n",int(rc));
        }
    }
    // R48: bounded stream work per iteration. Framing state survives slices.
    for (unsigned budget=1024; budget>0 && SerialBT.available(); --budget) {
        int v = SerialBT.read();
        if (v < 0) break;
        fpLedActivity();
        char c = char(v);
        lastBtByte = millis();
        if (discardUntilEol) {
            if (c == '\n' || c == '\r') discardUntilEol = false;
            continue;
        }
        FPJsonFramer::Result r = framer.feed(c);
        if (r == FPJsonFramer::Ignore) continue;
        if (r == FPJsonFramer::Drop || rxBuffer.length() >= 16384) {
            Serial.println("[BT RX DROP] incomplete or oversized JSON");
            framer.reset(); rxBuffer = "";
            discardUntilEol = (c != '\n' && c != '\r');
            continue;
        }
        if (!rxBuffer.concat(c)) {
            framer.reset(); rxBuffer = ""; discardUntilEol = true;
            Serial.println("[BT RX DROP] no memory");
            continue;
        }
        if (r == FPJsonFramer::Complete) {
            if (!SerialBT.hasClient() || fpBtEpoch.load(std::memory_order_relaxed) != epoch
#if FP_BT_MODERN_API
                || SerialBT.peerCount() != 1
#endif
            ) {
                framer.reset();rxBuffer="";discardUntilEol=false;
                break; // let the next loop handle the link boundary before accepting a command
            }
            processCommand(rxBuffer); // existing deserializeJson rejects invalid objects
            rxBuffer = "";
        }
    }
    if ((framer.depth || discardUntilEol) && millis() - lastBtByte > 3000) {
        Serial.printf("[BT RX TIMEOUT] partial bytes=%u\n", (unsigned)rxBuffer.length());
        framer.reset(); rxBuffer = ""; discardUntilEol = false;
    }
    if (fpWaitWrite && millis() - fpWaitWriteSince >= 15000) {
        fpWaitWrite = false;
        Serial.println("[WRITE WAIT] BIN remains ready; tap WRITE in APK (no automatic erase)");
    }

    fpButtonsPoll(!framer.depth&&!discardUntilEol&&!SerialBT.available()&&!Serial.available()&&!localLine.length()&&!localOverflow&&fpBtEpoch.load(std::memory_order_relaxed)==epoch);

    if(fpR60Owner&&!SerialBT.hasClient()&&!Serial.available()&&!SerialBT.available()&&!localLine.length()&&!localOverflow)fpR60LocalTick();
    // Jalankan streaming sensor jika sedang aktif & tidak sedang upload file
    if (SerialBT.hasClient() && !isUploading && !fpAwaitReconnect && !fpRecoveryRequired &&
        !framer.depth && !discardUntilEol && !SerialBT.available() && !Serial.available() &&
        fpBtEpoch.load(std::memory_order_relaxed)==epoch) {
        handleTelemetryStreaming();
    }
}
