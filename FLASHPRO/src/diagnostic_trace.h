#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <esp_timer.h>

// All hooks execute in loop(). Buffer UART bytes until the read window closes.
class DiagnosticTrace {
public:
    enum class Bus : uint8_t { Honda, Yamaha };

    void setEnabled(bool enabled) {
        flushKline();
        enabled_ = enabled;
        watching_ = false;
        commandSeq_ = 0;
        JsonDocument event;
        event["enabled"] = enabled;
        write(event, "capture");
    }

    void endSession() {
        flushKline();
        watching_ = false;
        commandSeq_ = 0;
    }

    void command(const String& name, const String& json, bool fromSpp) {
        if (!enabled_) return;
        endSession();
        watching_ = name == "info" || name == "detect" || name.startsWith("diag_") ||
            name.startsWith("ymh_") || name.startsWith("obd2_") ||
            name == "live_start" || name == "live_stop";
        if (!watching_) return;
        JsonDocument event;
        event["payload"] = serialized(json);
        write(event, fromSpp ? "spp_rx" : "local_command");
        commandSeq_ = sequence_;
    }

    void reply(const String& json, size_t queued, size_t expected) {
        if (!watching_) return;
        flushKline();
        JsonDocument event;
        event["payload"] = serialized(json);
        event["queuedBytes"] = queued;
        event["expectedBytes"] = expected;
        write(event, "spp_tx");
    }

    bool watching() const { return watching_; }

    void transmitted(Bus bus, uint64_t txUs, const uint8_t* bytes, size_t sent) {
        receiving_ = false;
        if (count_ == capacity) {
            ++dropped_;
            return;
        }
        Frame& frame = frames_[count_++];
        frame.bus = bus;
        frame.txUs = txUs;
        frame.rxUs = 0;
        frame.txSize = min(sent, sizeof(frame.tx));
        frame.sent = sent;
        frame.received = 0;
        memcpy(frame.tx, bytes, frame.txSize);
        receiving_ = true;
    }

    void received(Bus bus, uint8_t byte) {
        if (!receiving_) return;
        Frame& frame = frames_[count_ - 1];
        if (frame.bus != bus) return;
        frame.rxUs = esp_timer_get_time();
        if (frame.received < sizeof(frame.rx)) frame.rx[frame.received] = byte;
        ++frame.received;
    }

    void flushKline() {
        receiving_ = false;
        for (size_t index = 0; index < count_; ++index) {
            const Frame& frame = frames_[index];
            JsonDocument event;
            event["bus"] = frame.bus == Bus::Honda ? "honda" : "yamaha";
            event["txUs"] = frame.txUs;
            if (frame.received) event["lastRxUs"] = frame.rxUs;
            event["txHex"] = hex(frame.tx, frame.txSize);
            event["rxHex"] = hex(frame.rx, min(frame.received, sizeof(frame.rx)));
            event["txBytes"] = frame.sent;
            event["rxBytes"] = frame.received;
            event["truncated"] = frame.sent > frame.txSize || frame.received > sizeof(frame.rx);
            write(event, "kline");
        }
        count_ = 0;
        if (dropped_) {
            JsonDocument event;
            event["droppedFrames"] = dropped_;
            write(event, "capture_drop");
            dropped_ = 0;
        }
    }

private:
    struct Frame {
        Bus bus;
        uint64_t txUs, rxUs;
        size_t txSize, sent, received;
        uint8_t tx[64], rx[256];
    };

    static constexpr size_t capacity = 24;
    Frame frames_[capacity];
    size_t count_ = 0;
    uint32_t dropped_ = 0, sequence_ = 0, commandSeq_ = 0;
    bool enabled_ = false, watching_ = false, receiving_ = false;

    static String hex(const uint8_t* bytes, size_t size) {
        constexpr char digits[] = "0123456789ABCDEF";
        String result;
        if (!result.reserve(size * 2)) return result;
        for (size_t i = 0; i < size; ++i) {
            result += digits[bytes[i] >> 4];
            result += digits[bytes[i] & 0x0F];
        }
        return result;
    }

    void write(JsonDocument& event, const char* kind) {
        event["kind"] = kind;
        event["seq"] = ++sequence_;
        event["us"] = uint64_t(esp_timer_get_time());
        if (commandSeq_) event["commandSeq"] = commandSeq_;
        String payload;
        serializeJson(event, payload);
        Serial.printf("TRACE %s\n", payload.c_str());
    }
};
