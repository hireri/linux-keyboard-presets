// Standalone out-of-process driver for ByteTech / Beiying Hall-Effect keyboards
// (AULA HERO 68 HE, etc., VID 372e:*, Report ID 9, 64-byte HID packets).
// Speaks newline-delimited JSON-RPC v1 over stdin/stdout.
#include "../common/driver_rpc.hpp"

#include <hidapi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

using lk_rpc::Json;

namespace {

constexpr int kReportLen = 64;
constexpr int kMaxDataLen = 56;
// Report layout: [0]=report id, [1]=command, [2]=zone, [3]=reserved,
// [4]=packet count, [5]=sequence, [6]=data length, [7..62]=payload, [63]=checksum.
constexpr size_t kReportDataOffset = 7;
constexpr size_t kChecksumOffset = kReportLen - 1;
constexpr int kShortReportLen = kReportLen - 1;  // hidraw strips the report ID on reads
constexpr uint8_t kSinglePacketCount = 1;
constexpr uint8_t kFirstSequence = 0;
constexpr uint8_t kDefaultReportId = 0x09;
constexpr uint16_t kDefaultUsagePage = 0xFF60;
constexpr uint16_t kDefaultUsage = 0x0061;
constexpr int kDefaultTimeoutMs = 400;
constexpr int kReadAttempts = 6;
constexpr uint8_t kZoneMainLight = 0x01;
constexpr uint8_t kZoneLightBar = 0x06;
constexpr uint8_t kSubPollingRate = 0x17;
constexpr uint8_t kSubWinLock = 0x15;
constexpr uint8_t kSubMacMode = 0x11;
constexpr double kDefaultDistanceUnitMm = 0.01;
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
    for (size_t i = 0; i < kChecksumOffset; ++i) sum += report64[i];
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
    std::array<uint8_t, kReportLen> raw{};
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
        const std::string single = params.get("presetDir").asString();
        if (!single.empty()) {
            lk_rpc::BoardPreset p;
            if (lk_rpc::loadPresetDir(single, p) && p.backend == "bytetech_he") {
                upsertPreset(std::move(p));
            }
        }
        const Json &rootsArr = params.get("presetsRoots");
        if (rootsArr.isArray()) {
            std::vector<lk_rpc::BoardPreset> discovered = collectPresetsFromRoots(rootsArr);
            if (!discovered.empty()) presets_ = std::move(discovered);
        }
    }

    Json buildInfo() const {
        Json caps = activePreset_.capsObj.isObject() ? activePreset_.capsObj : Json::object();
        // Normalize capability key names for ProcessBackend
        Json normCaps = Json::object();
        normCaps["hasPerKeyRgb"] = caps.get("perKeyRgb").asBool(false);
        normCaps["hasEffects"] = caps.get("effects").asBool(true);
        normCaps["hasLightBar"] = caps.get("lightBar").asBool(false);
        normCaps["lightBarMaxBrightness"] = 4;
        normCaps["lightBarMaxSpeed"] = 5;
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
            Json rates = Json::array();
            for (int hz : kPollingRates) rates.push(hz);
            normCaps["pollingRates"] = std::move(rates);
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
            Json result = Json::object();
            result["connected"] = false;
            result["info"] = buildInfo();
            return result;
        }

        hid_device_info *head = hid_enumerate(0, 0);
        std::string foundPath;
        const lk_rpc::BoardPreset *matched = nullptr;
        for (hid_device_info *device = head; device && !matched; device = device->next) {
            if (!device->path) continue;
            for (const auto &preset : presets_) {
                if (device->vendor_id != preset.vid || device->product_id != preset.pid) continue;
                const uint16_t wantPage = preset.usagePage ? preset.usagePage : kDefaultUsagePage;
                const uint16_t wantUsage = preset.usage ? preset.usage : kDefaultUsage;
                if (device->usage_page == wantPage && device->usage == wantUsage) {
                    foundPath = device->path;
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

        Json result = Json::object();
        result["connected"] = connected_;
        result["info"] = buildInfo();
        return result;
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
        uint8_t red = 255, green = 255, blue = 255;
        const Json &color = params.get("color");
        if (color.isArray() && color.arr.size() >= 3) {
            red = uint8_t(color.arr[0].asInt());
            green = uint8_t(color.arr[1].asInt());
            blue = uint8_t(color.arr[2].asInt());
        }
        sendAndReceive(buildReport(0x04, kZoneMainLight, 0, {mode, mix, red, green, blue, bri, spd}), 0x04);
        return lk_rpc::okResult();
    }

    Json lightBarEffects() const {
        struct Eff { int id; const char *name; bool isOff, rainbow, spd; int prev; };
        static const Eff kSideEffs[] = {
            {0, "Off",            true,  false, false, 1},
            {1, "Flowing Stream", false, false, true,  5},
            {2, "Color Cycle",    false, true,  true,  4},
            {3, "Static",         false, false, false, 2},
            {4, "Breathing",      false, false, true,  3},
            {5, "Bounce",         false, false, true,  14},
        };
        Json arr = Json::array();
        for (const auto &e : kSideEffs) {
            Json o = Json::object();
            o["id"] = e.id;
            o["name"] = e.name;
            o["isOff"] = e.isOff;
            o["alwaysRainbow"] = e.rainbow;
            o["usesSpeed"] = e.spd;
            o["usesDirection"] = false;
            o["isReactive"] = false;
            o["preview"] = e.prev;
            arr.push(std::move(o));
        }
        return arr;
    }

    Json readLightBar() {
        const auto reply = sendAndReceive(buildReport(0x84, kZoneLightBar, 0, {}), 0x84);
        // Firmware may report dataLength=4 when mix==7, while still placing all 7 bytes at raw[7..13].
        const uint8_t mode = std::min<uint8_t>(reply.raw[kReportDataOffset + 0], 5);
        const bool colorful = (reply.raw[kReportDataOffset + 1] == 7);
        const uint8_t red = reply.raw[kReportDataOffset + 2];
        const uint8_t green = reply.raw[kReportDataOffset + 3];
        const uint8_t blue = reply.raw[kReportDataOffset + 4];
        const uint8_t bri = std::min<uint8_t>(reply.raw[kReportDataOffset + 5], 4);
        const uint8_t spd = std::min<uint8_t>(reply.raw[kReportDataOffset + 6], 4);
        Json color = Json::array();
        color.push(int(red));
        color.push(int(green));
        color.push(int(blue));
        Json result = Json::object();
        result["effectId"] = int(mode);
        result["color"] = std::move(color);
        result["brightness"] = int(bri);
        result["speed"] = int(spd) + 1;
        result["colorful"] = colorful;
        return result;
    }

    Json applyLightBar(const Json &params) {
        const uint8_t mode = uint8_t(std::clamp(params.get("effectId").asInt(0), 0, 5));
        const bool colorful = params.get("colorful").asBool(false);
        const uint8_t mix = colorful ? 7 : 0;
        const uint8_t bri = uint8_t(std::clamp(params.get("brightness").asInt(4), 0, 4));
        const uint8_t spd = uint8_t(std::clamp(params.get("speed").asInt(3) - 1, 0, 4));
        uint8_t red = 255, green = 255, blue = 255;
        const Json &color = params.get("color");
        if (color.isArray() && color.arr.size() >= 3) {
            red = uint8_t(color.arr[0].asInt());
            green = uint8_t(color.arr[1].asInt());
            blue = uint8_t(color.arr[2].asInt());
        }
        auto report = buildReport(0x04, kZoneLightBar, 0, {mode, mix, red, green, blue, bri, spd});
        if (colorful) {
            // Firmware quirk: zone 6 multicolor writes expect header dataLength=4
            // while keeping the full 7-byte payload in report[7..13].
            report[6] = 4;
            report[kChecksumOffset] = computeChecksum(report.data());
        }
        sendAndReceive(report, 0x04);
        return lk_rpc::okResult();
    }

    Json readActuation() {
        const auto &layout = activePreset_.layout;
        struct Act {
            double ap = 1.6; bool rt = false; double rtp = 0.2, rtr = 0.2, dzt = 0.1, dzb = 0.1; bool dze = false;
        };
        std::vector<Act> out(layout.size());
        if (!layout.empty()) {
            queryLayoutBatches(0x93, 0, 11, kDefaultTimeoutMs, [&](const std::vector<uint8_t> &data) {
                forEachKeyRecord(data, 5, [&](int idx, size_t pos) {
                    out[size_t(idx)].ap = unitsToMm(readU16Be(data, pos + 2));
                });
            });
            queryLayoutBatches(0x99, 0, 6, kDefaultTimeoutMs, [&](const std::vector<uint8_t> &data) {
                forEachKeyRecord(data, 8, [&](int idx, size_t pos) {
                    out[size_t(idx)].rt = (data[pos + 2] != 0);
                    out[size_t(idx)].rtr = unitsToMm(readU16Be(data, pos + 3));
                    out[size_t(idx)].rtp = unitsToMm(readU16Be(data, pos + 5));
                });
            });
            queryLayoutBatches(0x96, 0, 6, kDefaultTimeoutMs, [&](const std::vector<uint8_t> &data) {
                forEachKeyRecord(data, 8, [&](int idx, size_t pos) {
                    out[size_t(idx)].dzt = unitsToMm(readU16Be(data, pos + 2));
                    out[size_t(idx)].dzb = unitsToMm(readU16Be(data, pos + 4));
                    out[size_t(idx)].dze = (data[pos + 7] != 0);
                });
            });
        }
        Json keys = Json::array();
        for (const auto &key : out) {
            Json entry = Json::object();
            entry["actuationMm"] = key.ap;
            entry["rapidTrigger"] = key.rt;
            entry["rtPressMm"] = key.rtp;
            entry["rtReleaseMm"] = key.rtr;
            entry["deadzoneTopMm"] = key.dzt;
            entry["deadzoneBottomMm"] = key.dzb;
            entry["deadzoneEnabled"] = key.dze;
            keys.push(std::move(entry));
        }
        Json result = Json::object();
        result["keys"] = std::move(keys);
        return result;
    }

    Json applyActuation(const Json &params) {
        const auto &layout = activePreset_.layout;
        std::vector<int> targets;
        const Json &idxArr = params.get("keyIndices");
        if (idxArr.isArray()) {
            for (const Json &v : idxArr.arr) targets.push_back(v.asInt(-1));
        }
        if (targets.empty()) {
            for (size_t i = 0; i < layout.size(); ++i) targets.push_back(int(i));
        }
        const bool isGlobal = (targets.size() == layout.size());
        const Json &cfg = params.get("cfg");
        const double minMm = activePreset_.capsObj.get("minTravelMm").asDouble(0.1);
        const double maxMm = activePreset_.capsObj.get("maxTravelMm").asDouble(3.4);
        const uint16_t apUnits = mmToUnits(std::clamp(cfg.get("actuationMm").asDouble(1.6), minMm, maxMm));
        sendTargetBatches(targets, 11, 0x13, [&](std::vector<uint8_t> &data, uint16_t hwPos) {
            pushU16Be(data, hwPos);
            pushU16Be(data, apUnits);
            data.push_back(uint8_t(isGlobal ? 1 : 0));
        });
        const uint16_t relUnits = mmToUnits(std::max(0.01, cfg.get("rtReleaseMm").asDouble(0.2)));
        const uint16_t prsUnits = mmToUnits(std::max(0.01, cfg.get("rtPressMm").asDouble(0.2)));
        const bool rt = cfg.get("rapidTrigger").asBool(false);
        sendTargetBatches(targets, 6, 0x19, [&](std::vector<uint8_t> &data, uint16_t hwPos) {
            pushU16Be(data, hwPos);
            data.push_back(uint8_t(rt ? 1 : 0));
            pushU16Be(data, relUnits);
            pushU16Be(data, prsUnits);
            data.push_back(uint8_t(isGlobal ? 1 : 0));
        });
        const uint16_t topUnits = mmToUnits(std::max(0.0, cfg.get("deadzoneTopMm").asDouble(0.1)));
        const uint16_t botUnits = mmToUnits(std::max(0.0, cfg.get("deadzoneBottomMm").asDouble(0.1)));
        const bool dze = cfg.get("deadzoneEnabled").asBool(false);
        sendTargetBatches(targets, 6, 0x16, [&](std::vector<uint8_t> &data, uint16_t hwPos) {
            pushU16Be(data, hwPos);
            pushU16Be(data, topUnits);
            pushU16Be(data, botUnits);
            data.push_back(uint8_t(isGlobal ? 1 : 0));
            data.push_back(uint8_t(dze ? 1 : 0));
        });
        return lk_rpc::okResult();
    }

    Json pollLiveTravel() {
        const auto &layout = activePreset_.layout;
        std::vector<double> depths(layout.size(), 0.0);
        if (!layout.empty()) {
            if (!liveTravelActive_) {
                sendAndReceive(buildReport(0x98, 0, 0, {}), 0x98, 250);
                liveTravelActive_ = true;
            }
            queryLayoutBatches(0x98, 1, 9, 150, [&](const std::vector<uint8_t> &data) {
                forEachKeyRecord(data, 6, [&](int idx, size_t pos) {
                    depths[size_t(idx)] = unitsToMm(readU16Be(data, pos + 2));
                });
            });
        }
        Json arr = Json::array();
        for (double depth : depths) arr.push(depth);
        Json result = Json::object();
        result["travel"] = std::move(arr);
        return result;
    }

    Json stopLiveTravel() {
        if (liveTravelActive_) {
            liveTravelActive_ = false;
            try { sendAndReceive(buildReport(0x98, 2, 0, {}), 0x98, 200); } catch (...) {}
        }
        return lk_rpc::okResult();
    }

    Json readSocd() {
        Json pairs = Json::array();
        const auto listReport = sendAndReceive(buildReport(0x92, 0, 0, {}), 0x92);
        std::set<std::pair<int, int>> seen;
        for (size_t offset = 0; offset + 2 <= listReport.data.size(); offset += 2) {
            const uint16_t hwPos = readU16Be(listReport.data, offset);
            if (hwPos == 0) continue;
            std::vector<uint8_t> request;
            pushU16Be(request, hwPos);
            const auto pairReport = sendAndReceive(buildReport(0x92, 0, 0, request), 0x92);
            if (pairReport.reserved == 4 && pairReport.data.size() >= 6 && pairReport.data[0] == 2) {
                const int idxA = indexOfHwPos(readU16Be(pairReport.data, 1));
                const int idxB = indexOfHwPos(readU16Be(pairReport.data, 3));
                const int mode = int(pairReport.data[5]);
                if (idxA >= 0 && idxB >= 0) {
                    const auto canonical = std::make_pair(std::min(idxA, idxB), std::max(idxA, idxB));
                    if (seen.insert(canonical).second) {
                        Json pair = Json::object();
                        pair["keyA"] = idxA;
                        pair["keyB"] = idxB;
                        pair["mode"] = mode;
                        pairs.push(std::move(pair));
                    }
                }
            }
        }
        Json result = Json::object();
        result["pairs"] = std::move(pairs);
        return result;
    }

    Json setSocd(const Json &params) {
        const auto &layout = activePreset_.layout;
        const int keyA = params.get("keyA").asInt(-1);
        const int keyB = params.get("keyB").asInt(-1);
        const int mode = params.get("mode").asInt(1);
        if (keyA < 0 || size_t(keyA) >= layout.size() || keyB < 0 || size_t(keyB) >= layout.size() || keyA == keyB) {
            throw std::runtime_error("Invalid SOCD key pair");
        }
        std::vector<uint8_t> data;
        data.push_back(2);
        pushU16Be(data, uint16_t(layout[size_t(keyA)].hwPos));
        pushU16Be(data, uint16_t(layout[size_t(keyB)].hwPos));
        data.push_back(uint8_t(std::clamp(mode, 0, 3)));
        sendAndReceive(buildReport(0x12, 0, 4, data), 0x12);
        return lk_rpc::okResult();
    }

    Json removeSocd(const Json &params) {
        const auto &layout = activePreset_.layout;
        const int keyIndex = params.get("keyIndex").asInt(-1);
        if (keyIndex >= 0 && size_t(keyIndex) < layout.size()) {
            std::vector<uint8_t> data;
            pushU16Be(data, uint16_t(layout[size_t(keyIndex)].hwPos));
            data.push_back(0);
            sendAndReceive(buildReport(0x12, 0, 0, data), 0x12);
        }
        return lk_rpc::okResult();
    }

    Json readDeviceSettings() {
        int pollingRate = 1000, profile = 0;
        bool winLock = false, macMode = false;
        try {
            const auto reply = sendAndReceive(buildReport(0x84, kSubPollingRate, 0, {0}), 0x84);
            if (!reply.data.empty() && reply.data[0] < kPollingRates.size()) {
                pollingRate = kPollingRates[reply.data[0]];
            }
        } catch (...) {}
        try {
            const auto reply = sendAndReceive(buildReport(0x90, 0, 0, {0}), 0x90);
            if (!reply.data.empty()) profile = int(reply.data[0]);
        } catch (...) {}
        try {
            const auto reply = sendAndReceive(buildReport(0x84, kSubWinLock, 0, {}), 0x84);
            winLock = !reply.data.empty() && reply.data[0] != 0;
        } catch (...) {}
        try {
            const auto reply = sendAndReceive(buildReport(0x84, kSubMacMode, 0, {}), 0x84);
            macMode = !reply.data.empty() && reply.data[0] != 0;
        } catch (...) {}
        Json result = Json::object();
        result["pollingRate"] = pollingRate;
        result["activeProfile"] = profile;
        result["winLock"] = winLock;
        result["macMode"] = macMode;
        return result;
    }

    Json setPollingRate(const Json &params) {
        const int hz = params.get("hz").asInt(1000);
        const auto it = std::find(kPollingRates.begin(), kPollingRates.end(), hz);
        if (it == kPollingRates.end()) throw std::runtime_error("Unsupported polling rate");
        const uint8_t level = uint8_t(it - kPollingRates.begin());
        sendAndReceive(buildReport(0x04, kSubPollingRate, 0, {level}), 0x04);
        return lk_rpc::okResult();
    }

    Json setActiveProfile(const Json &params) {
        const uint8_t slot = uint8_t(std::clamp(params.get("slot").asInt(0), 0, 3));
        sendAndReceive(buildReport(0x10, 0, 0, {slot}), 0x10);
        return lk_rpc::okResult();
    }

    Json setWinLock(const Json &params) {
        sendAndReceive(buildReport(0x04, kSubWinLock, 0, {uint8_t(params.get("locked").asBool(false) ? 1 : 0)}), 0x04);
        return lk_rpc::okResult();
    }

    Json setMacMode(const Json &params) {
        sendAndReceive(buildReport(0x04, kSubMacMode, 0, {uint8_t(params.get("isMac").asBool(false) ? 1 : 0)}), 0x04);
        return lk_rpc::okResult();
    }

    const std::vector<lk_rpc::KeySpec> &layout() const { return activePreset_.layout; }

private:
    void upsertPreset(lk_rpc::BoardPreset p) {
        for (auto &cur : presets_) {
            if (cur.id == p.id) {
                cur = std::move(p);
                return;
            }
        }
        presets_.push_back(std::move(p));
    }

    static std::vector<lk_rpc::BoardPreset> collectPresetsFromRoots(const Json &rootsArr) {
        std::set<std::string> seen;
        std::vector<lk_rpc::BoardPreset> presets;
        for (const Json &rootJson : rootsArr.arr) {
            const std::filesystem::path rootPath = rootJson.asString();
            std::error_code ec;
            if (!std::filesystem::is_directory(rootPath, ec)) continue;
            for (const auto &entry : std::filesystem::directory_iterator(rootPath, ec)) {
                if (!entry.is_directory(ec)) continue;
                lk_rpc::BoardPreset preset;
                if (!lk_rpc::loadPresetDir(entry.path(), preset)) continue;
                if (preset.backend != "bytetech_he") continue;
                if (!seen.insert(preset.id).second) continue;
                presets.push_back(std::move(preset));
            }
        }
        return presets;
    }

    uint8_t activeReportId() const {
        return activePreset_.reportId ? activePreset_.reportId : kDefaultReportId;
    }

    template <typename ParseFn>
    void queryLayoutBatches(uint8_t command, uint8_t zone, size_t batchSize,
                            int timeoutMs, ParseFn parse) {
        const auto &layout = activePreset_.layout;
        for (size_t off = 0; off < layout.size(); off += batchSize) {
            std::vector<uint8_t> req;
            for (size_t i = off; i < std::min(layout.size(), off + batchSize); ++i) {
                pushU16Be(req, uint16_t(layout[i].hwPos));
            }
            const auto rep = sendAndReceive(buildReport(command, zone, 0, req), command, timeoutMs);
            parse(rep.data);
        }
    }

    // Calls handle(index, offset) for each <hwPos:u16, ...> record in a reply payload.
    template <typename HandleRecord>
    void forEachKeyRecord(const std::vector<uint8_t> &data, size_t recordSize,
                          HandleRecord handle) const {
        for (size_t pos = 0; pos + recordSize <= data.size(); pos += recordSize) {
            const int idx = indexOfHwPos(readU16Be(data, pos));
            if (idx >= 0) handle(idx, pos);
        }
    }

    template <typename AppendEntry>
    void sendTargetBatches(const std::vector<int> &targets, size_t batchSize,
                           uint8_t command, AppendEntry appendEntry) {
        const auto &layout = activePreset_.layout;
        for (size_t off = 0; off < targets.size(); off += batchSize) {
            std::vector<uint8_t> data;
            for (size_t i = off; i < std::min(targets.size(), off + batchSize); ++i) {
                const int idx = targets[i];
                if (idx < 0 || size_t(idx) >= layout.size()) continue;
                appendEntry(data, uint16_t(layout[size_t(idx)].hwPos));
            }
            if (!data.empty()) sendAndReceive(buildReport(command, 0, 0, data), command);
        }
    }

    std::vector<uint8_t> buildReport(uint8_t command, uint8_t zone, uint8_t reserved,
                                     const std::vector<uint8_t> &data) const {
        if (data.size() > size_t(kMaxDataLen)) throw std::runtime_error("ByteTech HE report payload exceeds 56 bytes");
        std::vector<uint8_t> r(kReportLen, 0);
        r[0] = activeReportId();
        r[1] = command;
        r[2] = zone;
        r[3] = reserved;
        r[4] = kSinglePacketCount;
        r[5] = kFirstSequence;
        r[6] = uint8_t(data.size());
        if (!data.empty()) std::memcpy(r.data() + kReportDataOffset, data.data(), data.size());
        r[kChecksumOffset] = computeChecksum(r.data());
        return r;
    }

    DecodedReport sendAndReceive(const std::vector<uint8_t> &outgoing,
                                 uint8_t expectedCmd, int timeoutMs = kDefaultTimeoutMs) {
        if (path_.empty()) throw std::runtime_error("ByteTech HE keyboard not connected");
        hid_device *raw = hid_open_path(path_.c_str());
        if (!raw) throw std::runtime_error("Cannot open ByteTech HE HID device (check udev permissions for 372e)");
        std::unique_ptr<hid_device, decltype(&hid_close)> h(raw, &hid_close);
        if (hid_write(h.get(), outgoing.data(), outgoing.size()) < 0) {
            throw std::runtime_error("ByteTech HE hid_write failed");
        }
        const uint8_t wantReportId = activeReportId();
        std::array<uint8_t, kReportLen> incoming{};
        for (int attempt = 0; attempt < kReadAttempts; ++attempt) {
            incoming.fill(0);
            const int bytesRead = hid_read_timeout(h.get(), incoming.data(), incoming.size(), timeoutMs);
            if (bytesRead <= 0) break;
            std::array<uint8_t, kReportLen> frame{};
            if (bytesRead == kShortReportLen) {
                frame[0] = wantReportId;
                std::memcpy(frame.data() + 1, incoming.data(), size_t(kShortReportLen));
            } else if (bytesRead >= kReportLen) {
                std::memcpy(frame.data(), incoming.data(), kReportLen);
            } else {
                continue;
            }
            if (frame[0] != wantReportId) continue;
            if (expectedCmd != 0 && frame[1] != expectedCmd) continue;
            DecodedReport decoded;
            decoded.command = frame[1]; decoded.zone = frame[2]; decoded.reserved = frame[3];
            decoded.total = frame[4]; decoded.sequence = frame[5]; decoded.dataLength = frame[6];
            int effectiveLen = decoded.dataLength;
            if (decoded.command == 0x82 && effectiveLen == 0) effectiveLen = effective0x82Len(decoded.zone);
            effectiveLen = std::min(effectiveLen, kMaxDataLen);
            decoded.data.assign(frame.begin() + kReportDataOffset,
                                frame.begin() + kReportDataOffset + effectiveLen);
            decoded.raw = frame;
            decoded.checksumValid = (frame[kChecksumOffset] == computeChecksum(frame.data()));
            return decoded;
        }
        throw std::runtime_error("ByteTech HE device did not reply");
    }

    void probePrecision() {
        distanceUnitMm_ = activePreset_.capsObj.get("stepMm").asDouble(kDefaultDistanceUnitMm);
        if (distanceUnitMm_ <= 0.0) distanceUnitMm_ = kDefaultDistanceUnitMm;
        try {
            const auto rep = sendAndReceive(buildReport(0x82, 0x08, 0, {}), 0x82, 250);
            if (!rep.data.empty()) {
                // 0x82 zone 0x08 reports the distance-unit multiplier in 1/1000 mm steps.
                const uint8_t multiplier = rep.data[0];
                if (multiplier == 5) distanceUnitMm_ = 0.005;
                else if (multiplier == 10) distanceUnitMm_ = 0.01;
                else if (multiplier == 1) distanceUnitMm_ = 0.001;
            }
        } catch (...) {}
    }

    uint16_t mmToUnits(double mm) const {
        const double unit = distanceUnitMm_ > 0.0 ? distanceUnitMm_ : kDefaultDistanceUnitMm;
        return uint16_t(std::clamp<long>(std::lround((mm * 1000.0) / (unit * 1000.0)), 0, 0xFFFF));
    }
    double unitsToMm(uint16_t units) const {
        const double unit = distanceUnitMm_ > 0.0 ? distanceUnitMm_ : kDefaultDistanceUnitMm;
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
    double distanceUnitMm_ = kDefaultDistanceUnitMm;
};

}  // namespace

int main() {
    ByteTechHeDriver drv;
    return lk_rpc::runServer("bytetech_he", [&](const std::string &method, const Json &params, bool &) -> Json {
        if (method == "probe")                return drv.probe(params);
        if (method == "layout")               return lk_rpc::serializeLayout(drv.layout());
        if (method == "effects")              return drv.effects();
        if (method == "apply_effect")         return drv.applyEffect(params);
        if (method == "light_bar_effects")    return drv.lightBarEffects();
        if (method == "read_light_bar")       return drv.readLightBar();
        if (method == "apply_light_bar")      return drv.applyLightBar(params);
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
