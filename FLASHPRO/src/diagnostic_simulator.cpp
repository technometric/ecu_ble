#include <Arduino.h>
#include <ArduinoJson.h>
#include <BluetoothSerial.h>
#include <esp_mac.h>
#include <cmath>

namespace {
BluetoothSerial spp;
JsonDocument sensors;
char deviceId[13] = {};
bool streaming = false;
bool connected = false;
uint32_t sampleInterval = 200;
uint32_t lastSample = 0;

struct EcuProfile {
    const char* connector;
    const char* id;
    const char* part;
    const char* model;
    const char* mcu;
    const char* driver;
    uint16_t sizeKB;
    uint8_t vendor;
};

// One representative per Honda connector group in ECUPro Pin ECU.
// Identity, size and vendor come from the FLASHPRO profile database.
constexpr EcuProfile profiles[] = {
    {"39 pin / Vario 125–160", "0104D90F01", "30400-K2VG-N32", "VARIO 125", "RH850:v1", "SHINDENGENRH850", 256, 2},
    {"33 pin / Keihin tipe 1", "0101A10F01", "38770-K46-N01", "VARIO 110 | BeAT 110", "R8C", "KEIHINOTHER", 64, 1},
    {"39 pin / BeAT K1A – Genio K0J", "01037A0F01", "30400-K1AA-N01", "BeAT 110 K1A", "RH850:v1", "SHINDENGENRH850", 256, 2},
    {"33 pin / PCX–ADV 150", "0102C70F01", "30400-K97G-N01", "PCX 150", "V850", "SHINDENGENV850", 384, 2},
    {"39 pin / Scoopy – PCX – ADV 160", "0104130F01", "30400-K2F-N11", "SCOOPY 110", "RH850", "UNSUPPORTED", 256, 1},
    {"33 pin / Keihin tipe 2", "01027F0F01", "30400-K93-N01", "SCOOPY 110", "SPC560", "UNSUPPORTED", 256, 1},
    {"33 pin / Vario 125 KZR", "0101230F01", "30400-KZRA-601", "VARIO 125", "V850", "SHINDENGENV850", 384, 2},
    {"33 pin / Vario 125–150 (A)", "0103060F01", "30400-K59J-A71", "VARIO 150", "V850", "SHINDENGENV850", 384, 2},
    {"33 pin / Vario 125–150 (B)", "0102470F01", "30400-K60K-B21", "VARIO 125", "V850", "SHINDENGENV850", 256, 2}
};
constexpr unsigned profileCount = sizeof(profiles) / sizeof(profiles[0]);
unsigned profileIndex = 1;
bool infoRequired = false;

struct Dtc {
    uint8_t group;
    uint8_t detail;
    const char* code;
    const char* description;
};

constexpr Dtc faults[] = {
    {7, 2, "7-2", "ECT / EOT Sensor - Tegangan Tinggi"},
    {8, 1, "8-1", "TPS Sensor - Tegangan Rendah"},
    {12, 1, "12-1", "Injector - Malfungsi Rangkaian"}
};
constexpr unsigned faultCount = sizeof(faults) / sizeof(faults[0]);
constexpr unsigned allFaults = (1U << faultCount) - 1;
unsigned dtcMask = allFaults;

// Both links can fragment or concatenate JSON objects.
class JsonFrames {
public:
    void reset() {
        size = 0;
        depth = 0;
        quoted = false;
        escaped = false;
        discard = false;
    }

    template<typename Handler>
    void poll(Stream& stream, Handler handler) {
        for (unsigned budget = 0; budget < sizeof(buffer) && stream.available(); ++budget) {
            const int data = stream.read();
            if (data < 0) return;
            const char ch = char(data);
            if (ch == '\r' || ch == '\n') {
                reset();
                continue;
            }
            if (discard || (!size && ch != '{')) continue;
            if (size == sizeof(buffer)) {
                discard = true;
                continue;
            }
            buffer[size++] = ch;
            if (quoted) {
                if (escaped) escaped = false;
                else if (ch == '\\') escaped = true;
                else if (ch == '"') quoted = false;
            } else if (ch == '"') quoted = true;
            else if (ch == '{') ++depth;
            else if (ch == '}' && --depth == 0) {
                JsonDocument doc;
                if (!deserializeJson(doc, buffer, size, DeserializationOption::NestingLimit(8))) {
                    handler(doc);
                }
                reset();
            }
        }
    }

private:
    char buffer[2048];
    size_t size = 0;
    unsigned depth = 0;
    bool quoted = false;
    bool escaped = false;
    bool discard = false;
};

JsonFrames usbFrames, sppFrames;

void writeJson(Print& transport, const JsonDocument& doc) {
    String line;
    serializeJson(doc, line);
    transport.println(line);
}

void state(bool includeProfiles = false) {
    JsonDocument reply;
    reply["type"] = "sim_state";
    reply["connected"] = connected;
    reply["streaming"] = streaming;
    reply["dtcMask"] = dtcMask;
    reply["profileIndex"] = profileIndex;
    reply["infoRequired"] = infoRequired;
    if (includeProfiles) {
        JsonArray catalog = reply["profiles"].to<JsonArray>();
        for (const auto& profile : profiles) {
            JsonObject item = catalog.add<JsonObject>();
            item["connector"] = profile.connector;
            item["model"] = profile.model;
            item["part"] = profile.part;
            item["id"] = profile.id;
        }
    }
    reply["values"] = sensors.as<JsonObjectConst>();
    writeJson(Serial, reply);
}

void setDefaults() {
    deserializeJson(sensors, R"json({
        "rpm":1500,"ign_deg":12.0,"inj_ms":2.5,"mode":0,"vss":0,"bat":14.0,
        "gear":"N","gearPos":"N","tps_deg":15.0,"tps_v":1.0,
        "ect_c":82.0,"ect_v":2.5,"iat_c":30.0,"iat_v":2.0,"map_kpa":35,"map_v":1.5,
        "o2_v":0.45,"o2_raw":0.5,"afr":14.7,"stf":1.0,
        "starter":"OFF","sideStand":"OFF","bankAngle":"OFF","fuelPump":"ON","fan":"OFF"
    })json");
}

void fromUsb(const JsonDocument& request) {
    const String command = request["type"] | "";
    if (command == "sim_set") {
        if (request["dtcMask"].is<unsigned>() && request["dtcMask"].as<unsigned>() <= allFaults) {
            dtcMask = request["dtcMask"].as<unsigned>();
        }
        JsonObject current = sensors.as<JsonObject>();
        for (JsonPairConst item : request["values"].as<JsonObjectConst>()) {
            const char* key = item.key().c_str();
            const JsonVariantConst value = item.value();
            if (current[key].is<const char*>()) {
                const char* status = value.as<const char*>();
                if (status && strlen(status) <= 16) current[key] = status;
            } else if (current[key].is<double>() && value.is<double>() && std::isfinite(value.as<double>())) {
                if (strcmp(key, "rpm") == 0 || strcmp(key, "mode") == 0 ||
                    strcmp(key, "vss") == 0 || strcmp(key, "map_kpa") == 0) {
                    if (value.is<int>()) current[key] = value.as<int>();
                } else current[key] = value.as<double>();
            }
        }
        state();
    } else if (command == "sim_profile") {
        const unsigned index = request["index"] | profileCount;
        if (!streaming && index < profileCount && index != profileIndex) {
            profileIndex = index;
            infoRequired = true;
        }
        state();
    } else if (command == "sim_get") state(true);
    else if (command == "sim_reset") {
        setDefaults();
        dtcMask = allFaults;
        state();
    }
}

void message(const char* type) {
    JsonDocument doc;
    doc["type"] = type;
    writeJson(spp, doc);
}

void sendDtc() {
    JsonDocument doc;
    doc["type"] = "diag_dtc_start";
    doc["ok"] = true;
    doc["vendor"] = "HONDA";
    doc["partial"] = false;
    doc["pagesValid"] = 6;
    doc["count"] = __builtin_popcount(dtcMask);
    writeJson(spp, doc);
    unsigned index = 0;
    for (unsigned i = 0; i < faultCount; ++i) {
        if (!(dtcMask & (1U << i))) continue;
        doc.clear();
        doc["type"] = "diag_dtc_item";
        doc["index"] = index++;
        doc["code"] = faults[i].code;
        doc["b1"] = faults[i].group;
        doc["b2"] = faults[i].detail;
        doc["desc"] = faults[i].description;
        writeJson(spp, doc);
    }
    message("diag_dtc_end");
}

void fromApp(const JsonDocument& request) {
    String command = request["type"] | "";
    if (command.equalsIgnoreCase("cmd")) command = request["name"] | "";
    command.trim();
    command.toLowerCase();
    JsonDocument reply;
    if (command == "get_device_id" || command == "bind_device") {
        reply["type"] = command == "get_device_id" ? "device_id" : "bind_result";
        reply["ok"] = deviceId[0] != '\0';
        reply["id"] = deviceId;
        reply["version"] = "0.0.2.9";
    } else if (command == "get_features") {
        reply["type"] = "features";
        reply["honda_diag"] = true;
        reply["yamaha_diag"] = false;
        reply["remap"] = false;
        reply["smartkey"] = false;
    } else if (command == "info" || command == "detect") {
        const auto& profile = profiles[profileIndex];
        reply["type"] = "detect_result";
        reply["success"] = true;
        reply["ecmId"] = profile.id;
        reply["rawId"] = profile.id;
        reply["part"] = profile.part;
        reply["model"] = profile.model;
        reply["sizeKB"] = profile.sizeKB;
        reply["vendor"] = profile.vendor;
        reply["flashCount"] = 0;
        reply["flashCountValid"] = true;
        reply["flashDriver"] = profile.driver;
        reply["flashSupported"] = false;
        reply["mcu"] = profile.mcu;
        infoRequired = false;
        state();
    } else if (command == "diag_sensor_start") {
        if (infoRequired) {
            reply["type"] = "error";
            reply["cmd"] = "diag_sensor_start";
            reply["ok"] = false;
            reply["message"] = "Profil simulator berubah. Jalankan Info ECU lagi.";
            writeJson(spp, reply);
            return;
        }
        sampleInterval = constrain(request["interval"] | 200, 200, 5000);
        lastSample = millis() - sampleInterval;
        streaming = true;
        state();
        return;
    } else if (command == "diag_sensor_stop" || command == "live_stop") {
        streaming = false;
        state();
        if (command == "diag_sensor_stop") message("diag_sensor_stopped");
        return;
    } else if (command == "diag_read_dtc") {
        sendDtc();
        return;
    } else if (command == "diag_clear_dtc" || command == "diag_reset_ecm") {
        const bool clear = command == "diag_clear_dtc";
        if (clear) dtcMask = 0;
        reply["type"] = clear ? "diag_clear_result" : "diag_reset_result";
        reply["ok"] = true;
        reply["ack"] = true;
        reply["status"] = 0;
        if (clear) {
            reply["readbackValid"] = true;
            reply["allObservedPagesEmpty"] = true;
            reply["remainingDtc"] = 0;
        } else {
            reply["adaptationVerified"] = false;
            reply["note"] = "Reset ECM simulasi";
        }
        writeJson(spp, reply);
        sendDtc();
        state();
        return;
    } else {
        reply["type"] = "error";
        reply["cmd"] = command;
        reply["ok"] = false;
        reply["message"] = "Simulator hanya menyediakan diagnostik Honda";
    }
    writeJson(spp, reply);
}
} // namespace

void setup() {
    Serial.begin(115200);
    uint8_t mac[6];
    if (esp_efuse_mac_get_default(mac) == ESP_OK) {
        snprintf(deviceId, sizeof(deviceId), "%02X%02X%02X%02X%02X%02X",
            unsigned(mac[0]), unsigned(mac[1]), unsigned(mac[2]),
            unsigned(mac[3]), unsigned(mac[4]), unsigned(mac[5]));
    }
    setDefaults();
    const bool started = spp.begin("FLASHPRO");
    Serial.println(started ? "[SIM] FLASHPRO SPP siap" : "[SIM] SPP gagal");
    state();
}

void loop() {
    const bool client = spp.hasClient();
    if (client != connected) {
        connected = client;
        streaming = false;
        sppFrames.reset();
        state();
    }
    usbFrames.poll(Serial, fromUsb);
    if (connected) sppFrames.poll(spp, fromApp);
    const uint32_t now = millis();
    if (streaming && now - lastSample >= sampleInterval) {
        lastSample = now;
        JsonDocument sample = sensors;
        sample["type"] = "diag_sensor";
        sample["tableType"] = 0x11;
        writeJson(spp, sample);
    }
    delay(2);
}
