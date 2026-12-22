// Standalone out-of-process driver for Epomaker Galaxy 70 (05ac:024f).
// Speaks newline-delimited JSON-RPC v1 over stdin/stdout.
#include "../common/driver_rpc.hpp"
#include "driver.h"

#include <algorithm>
#include <map>
#include <string>
#include <vector>

using lk_rpc::Json;

namespace {

class Galaxy70Driver {
public:
    Galaxy70Driver() {
        for (const auto &k : g70::layout()) {
            layout_.push_back({k.label, k.slot, 0, 0, k.x, k.y, k.w, 1.0, k.slot});
        }
    }

    void maybeLoadLayoutFromPreset(const Json &params) {
        const std::string presetDir = params.get("presetDir").asString();
        if (presetDir.empty() || presetDir == loadedPresetDir_) return;
        std::vector<lk_rpc::KeySpec> loaded;
        if (lk_rpc::loadLayoutJson(std::filesystem::path(presetDir) / "layout.json", loaded)) {
            layout_ = std::move(loaded);
            loadedPresetDir_ = presetDir;
        }
    }

    Json buildInfo() const {
        Json caps = Json::object();
        caps["hasPerKeyRgb"] = true;
        caps["hasEffects"] = true;
        caps["hasKeymap"] = false;
        caps["hasReadBack"] = (link_ != g70::hid::Link::Dongle);
        caps["hasBattery"] = (link_ == g70::hid::Link::Dongle);
        caps["maxBrightness"] = 5;
        caps["maxSpeed"] = 5;

        Json info = Json::object();
        info["id"] = "05ac_024f";
        info["name"] = "Epomaker Galaxy 70";
        info["vid"] = int(0x05ac);
        info["pid"] = int(0x024f);
        info["backend"] = "galaxy70";
        info["transport"] = (link_ == g70::hid::Link::Wired) ? "wired"
                          : (link_ == g70::hid::Link::Dongle) ? "dongle"
                          : "none";
        info["battery"] = battery_;
        info["caps"] = std::move(caps);
        return info;
    }

    Json probe(const Json &params) {
        maybeLoadLayoutFromPreset(params);
        const g70::hid::Link detectedLink = g70::hid::probe();
        link_ = detectedLink;
        bool connected = false;

        if (detectedLink == g70::hid::Link::Wired) {
            battery_ = -1;
            try {
                if (auto wired = g70::Wired::open()) {
                    wired->connect();
                    connected = true;
                }
            } catch (...) {
                link_ = g70::hid::Link::None;
            }
        } else if (detectedLink == g70::hid::Link::Dongle) {
            try {
                if (auto dongle = g70::Dongle::open()) {
                    if (auto percent = dongle->battery()) {
                        battery_ = *percent;
                        connected = true;
                    }
                }
            } catch (...) {
                link_ = g70::hid::Link::None;
                battery_ = -1;
            }
        } else {
            battery_ = -1;
        }

        if (!connected || detectedLink != g70::hid::Link::Dongle) {
            hasDongleCache_ = false;
        }

        Json result = Json::object();
        result["connected"] = connected;
        result["info"] = buildInfo();
        return result;
    }

    Json effects() const {
        Json arr = Json::array();
        for (const auto &effect : g70::effects()) {
            Json entry = Json::object();
            entry["id"] = effect.id;
            entry["name"] = effect.name;
            entry["isOff"] = (effect.id == 0);
            entry["alwaysRainbow"] = (effect.id == 6 || effect.id == 8);
            entry["usesSpeed"] = (effect.id != 0 && effect.id != 1);
            entry["usesDirection"] =
                (effect.id == 5 || effect.id == 10 || effect.id == 11 || effect.id == 16 || effect.id == 18);
            entry["isReactive"] =
                (effect.id == 2 || effect.id == 3 || effect.id == 13 || effect.id == 14 || effect.id == 15);
            // PreviewKind: 0 = None, 1 = Off, 2 = Solid
            entry["preview"] = (effect.id == 0) ? 1 : (effect.id == 1 ? 2 : 0);
            arr.push(std::move(entry));
        }
        return arr;
    }

    Json readBattery() {
        if (link_ == g70::hid::Link::Dongle) {
            if (auto dongle = g70::Dongle::open()) {
                if (auto percent = dongle->battery()) battery_ = *percent;
            }
        }
        Json result = Json::object();
        result["battery"] = battery_;
        return result;
    }

    Json applyPerKey(const Json &params) {
        const Json &colors = params.get("colors");
        const int brightness = params.get("brightness").asInt(5);
        std::map<int, g70::Rgb> slots;
        const size_t keyCount = std::min(layout_.size(), colors.arr.size());
        for (size_t keyIndex = 0; keyIndex < keyCount; ++keyIndex) {
            const Json &color = colors.arr[keyIndex];
            if (color.isArray() && color.arr.size() >= 3) {
                slots[layout_[keyIndex].slot] = {
                    uint8_t(color.arr[0].asInt()),
                    uint8_t(color.arr[1].asInt()),
                    uint8_t(color.arr[2].asInt())
                };
            }
        }
        if (auto wired = g70::Wired::open()) {
            hasDongleCache_ = false;
            wired->connect();
            wired->applyPerKey(slots, brightness);
        } else if (auto dongle = g70::Dongle::open()) {
            try {
                dongle->applyPerKey(slots, brightness,
                                    hasDongleCache_ ? &lastDongleSlots_ : nullptr,
                                    lastDongleBrightness_);
                lastDongleSlots_ = slots;
                lastDongleBrightness_ = brightness;
                hasDongleCache_ = true;
            } catch (...) {
                hasDongleCache_ = false;
                throw;
            }
        } else {
            hasDongleCache_ = false;
            throw g70::DeviceError("Galaxy 70 not connected");
        }
        return lk_rpc::okResult();
    }

    Json readPerKey() {
        auto wired = g70::Wired::open();
        if (!wired) throw g70::DeviceError("Per-key readback requires a USB cable");
        wired->connect();
        const g70::Table table = wired->readPerKeyTable();
        Json colors = Json::array();
        for (const auto &key : layout_) {
            const int slot = key.slot;
            Json rgb = Json::array();
            if (slot >= 0 && slot < g70::kSlots) {
                rgb.push(int(table[size_t(slot) * 4 + 1]));
                rgb.push(int(table[size_t(slot) * 4 + 2]));
                rgb.push(int(table[size_t(slot) * 4 + 3]));
            } else {
                rgb.push(0); rgb.push(0); rgb.push(0);
            }
            colors.push(std::move(rgb));
        }
        Json result = Json::object();
        result["colors"] = std::move(colors);
        return result;
    }

    Json applyEffect(const Json &params) {
        hasDongleCache_ = false;
        auto wired = g70::Wired::open();
        if (!wired) throw g70::DeviceError("Built-in effects require a USB cable");
        wired->connect();
        const int effectId = params.get("effectId").asInt(1);
        const Json &color = params.get("color");
        g70::Rgb rgb{255, 255, 255};
        if (color.isArray() && color.arr.size() >= 3) {
            rgb = {uint8_t(color.arr[0].asInt()), uint8_t(color.arr[1].asInt()), uint8_t(color.arr[2].asInt())};
        }
        wired->setEffect(effectId, rgb,
                         params.get("brightness").asInt(5),
                         params.get("speed").asInt(3),
                         params.get("direction").asInt(0),
                         params.get("colorful").asBool(false));
        return lk_rpc::okResult();
    }

    const std::vector<lk_rpc::KeySpec> &layout() const { return layout_; }

private:
    g70::hid::Link link_ = g70::hid::Link::None;
    int battery_ = -1;
    bool hasDongleCache_ = false;
    std::map<int, g70::Rgb> lastDongleSlots_;
    int lastDongleBrightness_ = -1;
    std::string loadedPresetDir_;
    std::vector<lk_rpc::KeySpec> layout_;
};

}  // namespace

int main() {
    Galaxy70Driver drv;
    return lk_rpc::runServer("galaxy70", [&](const std::string &method, const Json &params, bool &) -> Json {
        if (method == "probe")         return drv.probe(params);
        if (method == "layout")        return lk_rpc::serializeLayout(drv.layout());
        if (method == "effects")       return drv.effects();
        if (method == "read_battery")  return drv.readBattery();
        if (method == "apply_per_key") return drv.applyPerKey(params);
        if (method == "read_per_key")  return drv.readPerKey();
        if (method == "apply_effect")  return drv.applyEffect(params);
        throw std::runtime_error("Unsupported method: " + method);
    });
}
