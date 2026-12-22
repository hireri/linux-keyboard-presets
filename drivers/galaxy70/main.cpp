// Standalone out-of-process driver for Epomaker Galaxy 70 (05ac:024f).
// Speaks newline-delimited JSON-RPC v1 over stdin/stdout.
#include "../common/driver_rpc.hpp"
#include "driver.h"

#include <algorithm>
#include <array>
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
        const g70::hid::Link l = g70::hid::probe();
        link_ = l;
        bool connected = false;

        if (l == g70::hid::Link::Wired) {
            battery_ = -1;
            try {
                if (auto w = g70::Wired::open()) {
                    w->connect();
                    connected = true;
                }
            } catch (...) {
                link_ = g70::hid::Link::None;
            }
        } else if (l == g70::hid::Link::Dongle) {
            try {
                if (auto d = g70::Dongle::open()) {
                    if (auto b = d->battery()) {
                        battery_ = *b;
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

        Json res = Json::object();
        res["connected"] = connected;
        res["info"] = buildInfo();
        return res;
    }

    Json effects() const {
        Json arr = Json::array();
        for (const auto &e : g70::effects()) {
            Json o = Json::object();
            o["id"] = e.id;
            o["name"] = e.name;
            o["isOff"] = (e.id == 0);
            o["alwaysRainbow"] = (e.id == 6 || e.id == 8);
            o["usesSpeed"] = (e.id != 0 && e.id != 1);
            o["usesDirection"] = (e.id == 5 || e.id == 10 || e.id == 11 || e.id == 16 || e.id == 18);
            o["isReactive"] = (e.id == 2 || e.id == 3 || e.id == 13 || e.id == 14 || e.id == 15);
            // PreviewKind: 0 = None, 1 = Off, 2 = Solid
            o["preview"] = (e.id == 0) ? 1 : (e.id == 1 ? 2 : 0);
            arr.push(std::move(o));
        }
        return arr;
    }

    Json readBattery() {
        if (link_ == g70::hid::Link::Dongle) {
            if (auto d = g70::Dongle::open()) {
                if (auto b = d->battery()) battery_ = *b;
            }
        }
        Json res = Json::object();
        res["battery"] = battery_;
        return res;
    }

    Json applyPerKey(const Json &params) {
        const Json &colors = params.get("colors");
        const int brightness = params.get("brightness").asInt(5);
        std::map<int, g70::Rgb> slots;
        const size_t n = std::min(layout_.size(), colors.arr.size());
        for (size_t i = 0; i < n; ++i) {
            const Json &c = colors.arr[i];
            if (c.isArray() && c.arr.size() >= 3) {
                slots[layout_[i].slot] = {
                    uint8_t(c.arr[0].asInt()),
                    uint8_t(c.arr[1].asInt()),
                    uint8_t(c.arr[2].asInt())
                };
            }
        }
        if (auto w = g70::Wired::open()) {
            w->connect();
            w->applyPerKey(slots, brightness);
        } else if (auto d = g70::Dongle::open()) {
            d->applyPerKey(slots, brightness);
        } else {
            throw g70::DeviceError("Galaxy 70 not connected");
        }
        Json res = Json::object();
        res["ok"] = true;
        return res;
    }

    Json readPerKey() {
        auto w = g70::Wired::open();
        if (!w) throw g70::DeviceError("Per-key readback requires a USB cable");
        w->connect();
        const g70::Table tbl = w->readPerKeyTable();
        Json arr = Json::array();
        for (const auto &k : layout_) {
            const int s = k.slot;
            Json c = Json::array();
            if (s >= 0 && s < g70::kSlots) {
                c.push(int(tbl[size_t(s) * 4 + 1]));
                c.push(int(tbl[size_t(s) * 4 + 2]));
                c.push(int(tbl[size_t(s) * 4 + 3]));
            } else {
                c.push(0); c.push(0); c.push(0);
            }
            arr.push(std::move(c));
        }
        Json res = Json::object();
        res["colors"] = std::move(arr);
        return res;
    }

    Json applyEffect(const Json &params) {
        auto w = g70::Wired::open();
        if (!w) throw g70::DeviceError("Built-in effects require a USB cable");
        w->connect();
        const int effectId = params.get("effectId").asInt(1);
        const Json &col = params.get("color");
        g70::Rgb rgb{255, 255, 255};
        if (col.isArray() && col.arr.size() >= 3) {
            rgb = {uint8_t(col.arr[0].asInt()), uint8_t(col.arr[1].asInt()), uint8_t(col.arr[2].asInt())};
        }
        w->setEffect(effectId, rgb,
                     params.get("brightness").asInt(5),
                     params.get("speed").asInt(3),
                     params.get("direction").asInt(0),
                     params.get("colorful").asBool(false));
        Json res = Json::object();
        res["ok"] = true;
        return res;
    }

    const std::vector<lk_rpc::KeySpec> &layout() const { return layout_; }

private:
    g70::hid::Link link_ = g70::hid::Link::None;
    int battery_ = -1;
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
