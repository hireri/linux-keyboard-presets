// Standalone out-of-process driver for ByteTech / Beiying Hall-Effect keyboards
// (AULA HERO 68 HE, etc., VID 372e:*, Report ID 9, 64-byte HID packets).
// Speaks newline-delimited JSON-RPC v1 over stdin/stdout.
#include "../common/driver_rpc.hpp"

#include <hidapi/hidapi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

using lk_rpc::Json;

namespace {

constexpr int kReportLen = 64;
constexpr int kMaxDataLen = 56;
constexpr std::array<int, 7> kPollingRates = {125, 250, 500, 1000, 2000, 4000, 8000};

inline void pushU16Be(std::vector<uint8_t> &out, uint16_t v) {
    out.push_back(uint8_t((v >> 8) & 0xFF));
    out.push_back(uint8_t(v & 0xFF));
}

inline uint16_t readU16Be(const std::vector<uint8_t> &d, size_t off) {
    return uint16_t((uint16_t(d[off]) << 8) | uint16_t(d[off + 1]));
}

uint8_t computeChecksum(const uint8_t *report64) {
    uint32_t sum = 0;
    for (int i = 0; i < 63; ++i) sum += report64[i];
    return uint8_t((0xFFu - (sum & 0xFFu)) & 0xFFu);
}

int effective0x82Len(uint8_t zone) {
    switch (zone) {
    case 0x01: return 6;
    case 0x02: return 2;
    case 0x03: return 26;
    case 0x04: return 56;
    case 0x06: return 1;
    case 0x08: return 1;
    case 0x09: return 18;
    default: return 0;
    }
}

struct DecodedReport {
    uint8_t command = 0, zone = 0, reserved = 0, total = 0, sequence = 0, dataLength = 0;
    std::vector<uint8_t> data;
    bool checksumValid = false;
};

class ByteTechHeDriver {
public:
    ByteTechHeDriver() {
        hid_init();
    }
    ~ByteTechHeDriver() {
        stopLiveTravel();
        hid_exit();
    }

    void loadPresetsFromRoots(const Json &params) {
        std::vector<std::filesystem::path> roots;
        const std::string single = params.get("presetDir").asString();
        if (!single.empty()) {
            lk_rpc::BoardPreset p;
            if (lk_rpc::loadPresetDir(single, p) && p.backend == "bytetech_he") {
                bool replaced = false;
                for (auto &cur : presets_) {
                    if (cur.id == p.id) { cur = p; replaced = true; break; }
                }
                if (!replaced) presets_.push_back(std::move(p));
            }
        }
        const Json &rootsArr = params.get("presetsRoots");
        if (rootsArr.isArray()) {
            std::set<std::string> seen;
            std::vector<lk_rpc::BoardPreset> fresh;
            for (const Json &r : rootsArr.arr) {
                const std::filesystem::path rootPath = r.asString();
                std::error_code ec;
                if (!std::filesystem::is_directory(rootPath, ec)) continue;
                for (const auto &entry : std::filesystem::directory_iterator(rootPath, ec)) {
                    if (!entry.is_directory(ec)) continue;
                    lk_rpc::BoardPreset p;
                    if (!lk_rpc::loadPresetDir(entry.path(), p)) continue;
                    if (p.backend != "bytetech_he") continue;
                    if (seen.count(p.id)) continue;
                    seen.insert(p.id);
                    fresh.push_back(std::move(p));
                }
            }
            if (!fresh.empty()) presets_ = std::move(fresh);
        }
    }

    Json buildInfo() const {
        Json caps = activePreset_.capsObj.isObject() ? activePreset_.capsObj : Json::object();
        // Normalize capability key names for ProcessBackend
        Json normCaps = Json::object();
        normCaps["hasPerKeyRgb"] = caps.get("perKeyRgb").asBool(false);
        normCaps["hasEffects"] = caps.get("effects").asBool(true);
        normCaps["hasKeymap"] = caps.get("keymap").asBool(false);
        normCaps["hasReadBack"] = caps.get("readBack").asBool(false);
        normCaps["hasBattery"] = caps.get("battery").asBool(false);
        normCaps["hasActuation"] = caps.get("actuation").asBool(true);
        normCaps["hasRapidTrigger"] = caps.get("rapidTrigger").asBool(true);
        normCaps["hasDeadzone"] = caps.get("deadzone").asBool(true);
        normCaps["hasLiveTravel"] = caps.get("liveTravel").asBool(true);
        normCaps["hasSocd"] = caps.get("socd").asBool(true);
        normCaps["hasPollingRate"] = caps.get("pollingRate").asBool(true);
        normCaps["profileCount"] = caps.get("profiles").asInt(4);
        normCaps["minTravelMm"] = caps.get("minTravelMm").asDouble(0.1);
        normCaps["maxTravelMm"] = caps.get("maxTravelMm").asDouble(3.4);
        normCaps["travelStepMm"] = caps.get("stepMm").asDouble(0.01);
        normCaps["maxBrightness"] = 5;
        normCaps["maxSpeed"] = 5;
        if (caps.get("pollingRates").isArray()) {
            normCaps["pollingRates"] = caps.get("pollingRates");
        } else {
            Json pr = Json::array();
            for (int hz : kPollingRates) pr.push(hz);
            normCaps["pollingRates"] = std::move(pr);
        }

        Json info = Json::object();
        info["id"] = activePreset_.id;
        info["name"] = activePreset_.name.empty() ? "ByteTech HE Keyboard" : activePreset_.name;
        info["vid"] = int(activePreset_.vid);
        info["pid"] = int(activePreset_.pid);
        info["backend"] = "bytetech_he";
        info["transport"] = connected_ ? "wired" : "none";
        info["battery"] = -1;
        info["caps"] = std::move(normCaps);
        return info;
    }

    Json probe(const Json &params) {
        loadPresetsFromRoots(params);
        if (presets_.empty()) {
            connected_ = false;
            path_.clear();
            Json res = Json::object();
            res["connected"] = false;
            res["info"] = buildInfo();
            return res;
        }

        hid_device_info *head = hid_enumerate(0, 0);
        std::string foundPath;
        const lk_rpc::BoardPreset *matched = nullptr;
        for (hid_device_info *p = head; p && !matched; p = p->next) {
            if (!p->path) continue;
            for (const auto &preset : presets_) {
                if (p->vendor_id != preset.vid || p->product_id != preset.pid) continue;
                const uint16_t wantPage = preset.usagePage ? preset.usagePage : 0xFF60;
                const uint16_t wantUsage = preset.usage ? preset.usage : 0x0061;
                if (p->usage_page == wantPage && p->usage == wantUsage) {
                    foundPath = p->path;
                    matched = &preset;
                    break;
                }
            }
        }
        if (head) hid_free_enumeration(head);

        if (!matched) {
            connected_ = false;
            path_.clear();
            liveTravelActive_ = false;
        } else {
            const bool newlyConnected = (!connected_ || path_ != foundPath || activePreset_.id != matched->id);
            path_ = foundPath;
            activePreset_ = *matched;
            connected_ = true;
            if (newlyConnected) probePrecision();
        }

        Json res = Json::object();
        res["connected"] = connected_;
        res["info"] = buildInfo();
        return res;
    }

    Json effects() const {
        struct Eff { int id; const char *name; bool isOff, rainbow, spd, dir, react; int prev; };
        static const Eff kEffs[] = {
            {0,  "Off",             true,  false, false, false, false, 1},
            {1,  "Static",          false, false, false, false, false, 2},
            {2,  "Breathing",       false, false, true,  false, false, 3},
            {3,  "Rainbow",         false, true,  true,  false, false, 4},
            {4,  "Reactive",        false, false, true,  false, true,  8},
            {5,  "Starry",          false, false, true,  false, false, 6},
            {6,  "Ripple",          false, false, true,  false, false, 7},
            {7,  "Key Ripples",     false, false, true,  false, true,  9},
            {8,  "Raindrops",       false, false, true,  false, false, 10},
            {9,  "Snowflakes",      false, false, true,  false, true,  6},
            {10, "Continuous Flow", false, false, true,  false, false, 5},
            {11, "Windmill",        false, false, true,  false, false, 11},
            {12, "Follow Shadow",   false, false, true,  false, true,  12},
            {13, "Light Wave",      false, false, true,  false, false, 13},
            {14, "Scan",            false, false, true,  false, false, 14},
            {15, "Rotating Circle", false, true,  true,  false, false, 11},
            {16, "Waterfall",       false, true,  true,  false, false, 10},
            {17, "Bloom",           false, false, true,  false, false, 15},
            {18, "Spinning Storm",  false, false, true,  false, false, 11},
        };
        Json arr = Json::array();
        for (const auto &e : kEffs) {
            Json o = Json::object();
            o["id"] = e.id;
            o["name"] = e.name;
            o["isOff"] = e.isOff;
            o["alwaysRainbow"] = e.rainbow;
            o["usesSpeed"] = e.spd;
            o["usesDirection"] = e.dir;
            o["isReactive"] = e.react;
            o["preview"] = e.prev;
            arr.push(std::move(o));
        }
        return arr;
    }

    Json applyEffect(const Json &params) {
        const uint8_t mode = uint8_t(std::clamp(params.get("effectId").asInt(1), 0, 18));
        const uint8_t mix = params.get("colorful").asBool(false) ? 7 : 0;
        const uint8_t bri = uint8_t(std::clamp(params.get("brightness").asInt(5), 0, 5) * 4);
        const uint8_t spd = uint8_t(std::clamp(params.get("speed").asInt(3) - 1, 0, 4));
        uint8_t r = 255, g = 255, b = 255;
        const Json &col = params.get("color");
        if (col.isArray() && col.arr.size() >= 3) {
            r = uint8_t(col.arr[0].asInt());
            g = uint8_t(col.arr[1].asInt());
            b = uint8_t(col.arr[2].asInt());
        }
        sendAndReceive(buildReport(0x04, 1, 0, {mode, mix, r, g, b, bri, spd}), 0x04);
        Json res = Json::object();
        res["ok"] = true;
        return res;
    }

    Json readActuation() {
        const auto &L = activePreset_.layout;
        struct Act {
            double ap = 1.6; bool rt = false; double rtp = 0.2, rtr = 0.2, dzt = 0.1, dzb = 0.1; bool dze = false;
        };
        std::vector<Act> out(L.size());
        if (!L.empty()) {
            for (size_t off = 0; off < L.size(); off += 11) {
                std::vector<uint8_t> req;
                for (size_t i = off; i < std::min(L.size(), off + 11); ++i) pushU16Be(req, uint16_t(L[i].hwPos));
                const auto rep = sendAndReceive(buildReport(0x93, 0, 0, req), 0x93);
                for (size_t pos = 0; pos + 5 <= rep.data.size(); pos += 5) {
                    const int idx = indexOfHwPos(readU16Be(rep.data, pos));
                    if (idx >= 0) out[size_t(idx)].ap = unitsToMm(readU16Be(rep.data, pos + 2));
                }
            }
            for (size_t off = 0; off < L.size(); off += 6) {
                std::vector<uint8_t> req;
                for (size_t i = off; i < std::min(L.size(), off + 6); ++i) pushU16Be(req, uint16_t(L[i].hwPos));
                const auto rep = sendAndReceive(buildReport(0x99, 0, 0, req), 0x99);
                for (size_t pos = 0; pos + 8 <= rep.data.size(); pos += 8) {
                    const int idx = indexOfHwPos(readU16Be(rep.data, pos));
                    if (idx >= 0) {
                        out[size_t(idx)].rt = (rep.data[pos + 2] != 0);
                        out[size_t(idx)].rtr = unitsToMm(readU16Be(rep.data, pos + 3));
                        out[size_t(idx)].rtp = unitsToMm(readU16Be(rep.data, pos + 5));
                    }
                }
            }
            for (size_t off = 0; off < L.size(); off += 6) {
                std::vector<uint8_t> req;
                for (size_t i = off; i < std::min(L.size(), off + 6); ++i) pushU16Be(req, uint16_t(L[i].hwPos));
                const auto rep = sendAndReceive(buildReport(0x96, 0, 0, req), 0x96);
                for (size_t pos = 0; pos + 8 <= rep.data.size(); pos += 8) {
                    const int idx = indexOfHwPos(readU16Be(rep.data, pos));
                    if (idx >= 0) {
                        out[size_t(idx)].dzt = unitsToMm(readU16Be(rep.data, pos + 2));
                        out[size_t(idx)].dzb = unitsToMm(readU16Be(rep.data, pos + 4));
                        out[size_t(idx)].dze = (rep.data[pos + 7] != 0);
                    }
                }
            }
        }
        Json keys = Json::array();
        for (const auto &a : out) {
            Json o = Json::object();
            o["actuationMm"] = a.ap;
            o["rapidTrigger"] = a.rt;
            o["rtPressMm"] = a.rtp;
            o["rtReleaseMm"] = a.rtr;
            o["deadzoneTopMm"] = a.dzt;
            o["deadzoneBottomMm"] = a.dzb;
            o["deadzoneEnabled"] = a.dze;
            keys.push(std::move(o));
        }
        Json res = Json::object();
        res["keys"] = std::move(keys);
        return res;
    }

    Json applyActuation(const Json &params) {
        const auto &L = activePreset_.layout;
        std::vector<int> targets;
        const Json &idxArr = params.get("keyIndices");
        if (idxArr.isArray()) {
            for (const Json &v : idxArr.arr) targets.push_back(v.asInt(-1));
        }
        if (targets.empty()) {
            for (size_t i = 0; i < L.size(); ++i) targets.push_back(int(i));
        }
        const bool isGlobal = (targets.size() == L.size());
        const Json &cfg = params.get("cfg");
        const double minMm = activePreset_.capsObj.get("minTravelMm").asDouble(0.1);
        const double maxMm = activePreset_.capsObj.get("maxTravelMm").asDouble(3.4);
        const uint16_t apUnits = mmToUnits(std::clamp(cfg.get("actuationMm").asDouble(1.6), minMm, maxMm));
        for (size_t off = 0; off < targets.size(); off += 11) {
            std::vector<uint8_t> data;
            for (size_t i = off; i < std::min(targets.size(), off + 11); ++i) {
                const int idx = targets[i];
                if (idx < 0 || size_t(idx) >= L.size()) continue;
                pushU16Be(data, uint16_t(L[size_t(idx)].hwPos));
                pushU16Be(data, apUnits);
                data.push_back(uint8_t(isGlobal ? 1 : 0));
            }
            if (!data.empty()) sendAndReceive(buildReport(0x13, 0, 0, data), 0x13);
        }
        const uint16_t relUnits = mmToUnits(std::max(0.01, cfg.get("rtReleaseMm").asDouble(0.2)));
        const uint16_t prsUnits = mmToUnits(std::max(0.01, cfg.get("rtPressMm").asDouble(0.2)));
        const bool rt = cfg.get("rapidTrigger").asBool(false);
        for (size_t off = 0; off < targets.size(); off += 6) {
            std::vector<uint8_t> data;
            for (size_t i = off; i < std::min(targets.size(), off + 6); ++i) {
                const int idx = targets[i];
                if (idx < 0 || size_t(idx) >= L.size()) continue;
                pushU16Be(data, uint16_t(L[size_t(idx)].hwPos));
                data.push_back(uint8_t(rt ? 1 : 0));
                pushU16Be(data, relUnits);
                pushU16Be(data, prsUnits);
                data.push_back(uint8_t(isGlobal ? 1 : 0));
            }
            if (!data.empty()) sendAndReceive(buildReport(0x19, 0, 0, data), 0x19);
        }
        const uint16_t topUnits = mmToUnits(std::max(0.0, cfg.get("deadzoneTopMm").asDouble(0.1)));
        const uint16_t botUnits = mmToUnits(std::max(0.0, cfg.get("deadzoneBottomMm").asDouble(0.1)));
        const bool dze = cfg.get("deadzoneEnabled").asBool(false);
        for (size_t off = 0; off < targets.size(); off += 6) {
            std::vector<uint8_t> data;
            for (size_t i = off; i < std::min(targets.size(), off + 6); ++i) {
                const int idx = targets[i];
                if (idx < 0 || size_t(idx) >= L.size()) continue;
                pushU16Be(data, uint16_t(L[size_t(idx)].hwPos));
                pushU16Be(data, topUnits);
                pushU16Be(data, botUnits);
                data.push_back(uint8_t(isGlobal ? 1 : 0));
                data.push_back(uint8_t(dze ? 1 : 0));
            }
            if (!data.empty()) sendAndReceive(buildReport(0x16, 0, 0, data), 0x16);
        }
        Json res = Json::object();
        res["ok"] = true;
        return res;
    }

    Json pollLiveTravel() {
        const auto &L = activePreset_.layout;
        std::vector<double> depths(L.size(), 0.0);
        if (!L.empty()) {
            if (!liveTravelActive_) {
                sendAndReceive(buildReport(0x98, 0, 0, {}), 0x98, 250);
                liveTravelActive_ = true;
            }
            for (size_t off = 0; off < L.size(); off += 9) {
                std::vector<uint8_t> req;
                for (size_t i = off; i < std::min(L.size(), off + 9); ++i) pushU16Be(req, uint16_t(L[i].hwPos));
                const auto rep = sendAndReceive(buildReport(0x98, 1, 0, req), 0x98, 150);
                for (size_t pos = 0; pos + 6 <= rep.data.size(); pos += 6) {
                    const int idx = indexOfHwPos(readU16Be(rep.data, pos));
                    if (idx >= 0) depths[size_t(idx)] = unitsToMm(readU16Be(rep.data, pos + 2));
                }
            }
        }
        Json arr = Json::array();
        for (double d : depths) arr.push(d);
        Json res = Json::object();
        res["travel"] = std::move(arr);
        return res;
    }

    Json stopLiveTravel() {
        if (liveTravelActive_) {
            liveTravelActive_ = false;
            try { sendAndReceive(buildReport(0x98, 2, 0, {}), 0x98, 200); } catch (...) {}
        }
        Json res = Json::object();
        res["ok"] = true;
        return res;
    }

    Json readSocd() {
        Json pairs = Json::array();
        const auto listRep = sendAndReceive(buildReport(0x92, 0, 0, {}), 0x92);
        std::set<std::pair<int, int>> seen;
        for (size_t off = 0; off + 2 <= listRep.data.size(); off += 2) {
            const uint16_t pos = readU16Be(listRep.data, off);
            if (pos == 0) continue;
            std::vector<uint8_t> req;
            pushU16Be(req, pos);
            const auto rep = sendAndReceive(buildReport(0x92, 0, 0, req), 0x92);
            if (rep.reserved == 4 && rep.data.size() >= 6 && rep.data[0] == 2) {
                const int idxA = indexOfHwPos(readU16Be(rep.data, 1));
                const int idxB = indexOfHwPos(readU16Be(rep.data, 3));
                const int mode = int(rep.data[5]);
                if (idxA >= 0 && idxB >= 0) {
                    const auto canon = std::make_pair(std::min(idxA, idxB), std::max(idxA, idxB));
                    if (!seen.count(canon)) {
                        seen.insert(canon);
                        Json p = Json::object();
                        p["keyA"] = idxA;
                        p["keyB"] = idxB;
                        p["mode"] = mode;
                        pairs.push(std::move(p));
                    }
                }
            }
        }
        Json res = Json::object();
        res["pairs"] = std::move(pairs);
        return res;
    }

    Json setSocd(const Json &params) {
        const auto &L = activePreset_.layout;
        const int keyA = params.get("keyA").asInt(-1);
        const int keyB = params.get("keyB").asInt(-1);
        const int mode = params.get("mode").asInt(1);
        if (keyA < 0 || size_t(keyA) >= L.size() || keyB < 0 || size_t(keyB) >= L.size() || keyA == keyB) {
            throw std::runtime_error("Invalid SOCD key pair");
        }
        std::vector<uint8_t> data;
        data.push_back(2);
        pushU16Be(data, uint16_t(L[size_t(keyA)].hwPos));
        pushU16Be(data, uint16_t(L[size_t(keyB)].hwPos));
        data.push_back(uint8_t(std::clamp(mode, 0, 3)));
        sendAndReceive(buildReport(0x12, 0, 4, data), 0x12);
        Json res = Json::object();
        res["ok"] = true;
        return res;
    }

    Json removeSocd(const Json &params) {
        const auto &L = activePreset_.layout;
        const int keyIndex = params.get("keyIndex").asInt(-1);
        if (keyIndex >= 0 && size_t(keyIndex) < L.size()) {
            std::vector<uint8_t> data;
            pushU16Be(data, uint16_t(L[size_t(keyIndex)].hwPos));
            data.push_back(0);
            sendAndReceive(buildReport(0x12, 0, 0, data), 0x12);
        }
        Json res = Json::object();
        res["ok"] = true;
        return res;
    }

    Json readDeviceSettings() {
        int pollingRate = 1000, profile = 0;
        bool winLock = false, macMode = false;
        try {
            const auto rep = sendAndReceive(buildReport(0x84, 0x17, 0, {0}), 0x84);
            if (!rep.data.empty() && rep.data[0] < kPollingRates.size()) pollingRate = kPollingRates[rep.data[0]];
        } catch (...) {}
        try {
            const auto rep = sendAndReceive(buildReport(0x90, 0, 0, {0}), 0x90);
            if (!rep.data.empty()) profile = int(rep.data[0]);
        } catch (...) {}
        try {
            const auto rep = sendAndReceive(buildReport(0x84, 21, 0, {}), 0x84);
            winLock = !rep.data.empty() && rep.data[0] != 0;
        } catch (...) {}
        try {
            const auto rep = sendAndReceive(buildReport(0x84, 17, 0, {}), 0x84);
            macMode = !rep.data.empty() && rep.data[0] != 0;
        } catch (...) {}
        Json res = Json::object();
        res["pollingRate"] = pollingRate;
        res["activeProfile"] = profile;
        res["winLock"] = winLock;
        res["macMode"] = macMode;
        return res;
    }

    Json setPollingRate(const Json &params) {
        const int hz = params.get("hz").asInt(1000);
        int level = -1;
        for (size_t i = 0; i < kPollingRates.size(); ++i) {
            if (kPollingRates[i] == hz) { level = int(i); break; }
        }
        if (level < 0) throw std::runtime_error("Unsupported polling rate");
        sendAndReceive(buildReport(0x04, 0x17, 0, {uint8_t(level)}), 0x04);
        Json res = Json::object();
        res["ok"] = true;
        return res;
    }

    Json setActiveProfile(const Json &params) {
        const uint8_t s = uint8_t(std::clamp(params.get("slot").asInt(0), 0, 3));
        sendAndReceive(buildReport(0x10, 0, 0, {s}), 0x10);
        Json res = Json::object();
        res["ok"] = true;
        return res;
    }

    Json setWinLock(const Json &params) {
        sendAndReceive(buildReport(0x04, 21, 0, {uint8_t(params.get("locked").asBool(false) ? 1 : 0)}), 0x04);
        Json res = Json::object();
        res["ok"] = true;
        return res;
    }

    Json setMacMode(const Json &params) {
        sendAndReceive(buildReport(0x04, 17, 0, {uint8_t(params.get("isMac").asBool(false) ? 1 : 0)}), 0x04);
        Json res = Json::object();
        res["ok"] = true;
        return res;
    }

    const std::vector<lk_rpc::KeySpec> &layout() const { return activePreset_.layout; }

private:
    std::vector<uint8_t> buildReport(uint8_t command, uint8_t zone, uint8_t reserved,
                                     const std::vector<uint8_t> &data) const {
        if (data.size() > size_t(kMaxDataLen)) throw std::runtime_error("ByteTech HE report payload exceeds 56 bytes");
        const uint8_t reportId = activePreset_.reportId ? activePreset_.reportId : 0x09;
        std::vector<uint8_t> r(kReportLen, 0);
        r[0] = reportId;
        r[1] = command;
        r[2] = zone;
        r[3] = reserved;
        r[4] = 1;
        r[5] = 0;
        r[6] = uint8_t(data.size());
        if (!data.empty()) std::memcpy(r.data() + 7, data.data(), data.size());
        r[63] = computeChecksum(r.data());
        return r;
    }

    DecodedReport sendAndReceive(const std::vector<uint8_t> &report, uint8_t expectedCmd, int timeoutMs = 400) {
        if (path_.empty()) throw std::runtime_error("ByteTech HE keyboard not connected");
        hid_device *h = hid_open_path(path_.c_str());
        if (!h) throw std::runtime_error("Cannot open ByteTech HE HID device (check udev permissions for 372e)");
        if (hid_write(h, report.data(), report.size()) < 0) {
            hid_close(h);
            throw std::runtime_error("ByteTech HE hid_write failed");
        }
        const uint8_t wantReportId = activePreset_.reportId ? activePreset_.reportId : 0x09;
        std::array<uint8_t, kReportLen> buf{};
        for (int attempt = 0; attempt < 6; ++attempt) {
            buf.fill(0);
            const int rd = hid_read_timeout(h, buf.data(), buf.size(), timeoutMs);
            if (rd <= 0) break;
            std::array<uint8_t, kReportLen> full{};
            if (rd == 63) { full[0] = wantReportId; std::memcpy(full.data() + 1, buf.data(), 63); }
            else if (rd >= kReportLen) { std::memcpy(full.data(), buf.data(), kReportLen); }
            else continue;
            if (full[0] != wantReportId) continue;
            if (expectedCmd != 0 && full[1] != expectedCmd) continue;
            DecodedReport dec;
            dec.command = full[1]; dec.zone = full[2]; dec.reserved = full[3];
            dec.total = full[4]; dec.sequence = full[5]; dec.dataLength = full[6];
            int effLen = dec.dataLength;
            if (dec.command == 0x82 && effLen == 0) effLen = effective0x82Len(dec.zone);
            effLen = std::min(effLen, kMaxDataLen);
            dec.data.assign(full.begin() + 7, full.begin() + 7 + effLen);
            dec.checksumValid = (full[63] == computeChecksum(full.data()));
            hid_close(h);
            return dec;
        }
        hid_close(h);
        throw std::runtime_error("ByteTech HE device did not reply");
    }

    void probePrecision() {
        distanceUnitMm_ = activePreset_.capsObj.get("stepMm").asDouble(0.01);
        if (distanceUnitMm_ <= 0.0) distanceUnitMm_ = 0.01;
        try {
            const auto rep = sendAndReceive(buildReport(0x82, 0x08, 0, {}), 0x82, 250);
            if (!rep.data.empty()) {
                const uint8_t mult = rep.data[0];
                if (mult == 5) distanceUnitMm_ = 0.005;
                else if (mult == 10) distanceUnitMm_ = 0.01;
                else if (mult == 1) distanceUnitMm_ = 0.001;
            }
        } catch (...) {}
    }

    uint16_t mmToUnits(double mm) const {
        const double unit = distanceUnitMm_ > 0.0 ? distanceUnitMm_ : 0.01;
        return uint16_t(std::clamp<long>(std::lround((mm * 1000.0) / (unit * 1000.0)), 0, 0xFFFF));
    }
    double unitsToMm(uint16_t units) const {
        const double unit = distanceUnitMm_ > 0.0 ? distanceUnitMm_ : 0.01;
        return double(units) * unit;
    }
    int indexOfHwPos(int hwPos) const {
        for (size_t i = 0; i < activePreset_.layout.size(); ++i) {
            if (activePreset_.layout[i].hwPos == hwPos) return int(i);
        }
        return -1;
    }

    std::vector<lk_rpc::BoardPreset> presets_;
    lk_rpc::BoardPreset activePreset_;
    std::string path_;
    bool connected_ = false;
    bool liveTravelActive_ = false;
    double distanceUnitMm_ = 0.01;
};

}  // namespace

int main() {
    ByteTechHeDriver drv;
    return lk_rpc::runServer("bytetech_he", [&](const std::string &method, const Json &params, bool &) -> Json {
        if (method == "probe")                return drv.probe(params);
        if (method == "layout")               return lk_rpc::serializeLayout(drv.layout());
        if (method == "effects")              return drv.effects();
        if (method == "apply_effect")         return drv.applyEffect(params);
        if (method == "read_actuation")       return drv.readActuation();
        if (method == "apply_actuation")      return drv.applyActuation(params);
        if (method == "poll_live_travel")     return drv.pollLiveTravel();
        if (method == "stop_live_travel")     return drv.stopLiveTravel();
        if (method == "read_socd")            return drv.readSocd();
        if (method == "set_socd")             return drv.setSocd(params);
        if (method == "remove_socd")          return drv.removeSocd(params);
        if (method == "read_device_settings") return drv.readDeviceSettings();
        if (method == "set_polling_rate")     return drv.setPollingRate(params);
        if (method == "set_active_profile")   return drv.setActiveProfile(params);
        if (method == "set_win_lock")         return drv.setWinLock(params);
        if (method == "set_mac_mode")         return drv.setMacMode(params);
        throw std::runtime_error("Unsupported method: " + method);
    });
}
