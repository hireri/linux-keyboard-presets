// Standalone out-of-process driver for Logitech HID++ 2.0 keyboards
// (Wired USB, Lightspeed, Logi Bolt, Unifying receivers, and Bluetooth HID++ — VID 0x046d).
//
// Protocol references: Solaar (HID++ 2.0 features), OpenRGB & g810-led (G-series RGB),
// and libratbag (onboard profiles).
//
// Supported HID++ 2.0 features (dynamically discovered via IRoot 0x0000):
//   0x0003 Device FW / Model ID (WPID resolution for wireless receivers)
//   0x0005 Device Name & Type (filters keyboards/numpads, ignores mice/headsets)
//   0x1000 Battery Status, 0x1001 Battery Voltage, 0x1004 Unified Battery
//   0x1982 Backlight v2 & 0x1983 Backlight v3 (MX Keys / MX Mechanical white backlight)
//   0x4521 Disable Keys & 0x4522 Disable Keys by Usage (Game Mode / Win Lock)
//   0x4531 Multiplatform (Windows / macOS OS layout mode)
//   0x8060 Report Rate & 0x8061 Extended Adjustable Report Rate (125..8000 Hz)
//   0x8070 Color LED Effects & 0x8071 Lightsync RGB Effects (incl. G213 5-zone mapping)
//   0x8080 Per-Key Lighting v1 (G810/G910/G Pro/G513) & 0x8081 Per-Key v2 (G815/G915/G515/Pro X TKL)
//   0x8100 Onboard Profiles (profile count & active profile switching)
//
// Speaks newline-delimited JSON-RPC v1 over stdin/stdout.
#include "../common/driver_rpc.hpp"

#include <hidapi/hidapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

using lk_rpc::Json;

namespace {

// --------------------------------------------------------------------------- Logitech constants
constexpr uint16_t kLogitechVid = 0x046d;
constexpr uint16_t kHidppUsagePage = 0xFF00;
constexpr uint16_t kHidppUsagePageAlt = 0xFF43;  // Some Bolt / BT HID++ descriptors
constexpr uint16_t kUsageShort = 0x0001;
constexpr uint16_t kUsageLong = 0x0002;
constexpr uint16_t kUsageVeryLong = 0x0004;

constexpr uint8_t kReportShort = 0x10;
constexpr uint8_t kReportLong = 0x11;
constexpr uint8_t kReportVeryLong = 0x12;

constexpr size_t kLenShort = 7;
constexpr size_t kLenLong = 20;
constexpr size_t kLenVeryLong = 64;

constexpr uint8_t kDevWired = 0xFF;
constexpr uint8_t kSwId = 0x0A;  // Non-zero software ID to match our replies
constexpr int kDefaultTimeoutMs = 500;

// Standard HID++ 2.0 Feature IDs (from Solaar / Logitech HID++ 2.0 spec)
constexpr uint16_t kFeatDeviceFw = 0x0003;
constexpr uint16_t kFeatDeviceName = 0x0005;
constexpr uint16_t kFeatBatteryStatus = 0x1000;
constexpr uint16_t kFeatBatteryVoltage = 0x1001;
constexpr uint16_t kFeatUnifiedBattery = 0x1004;
constexpr uint16_t kFeatBacklightV2 = 0x1982;
constexpr uint16_t kFeatBacklightV3 = 0x1983;
constexpr uint16_t kFeatDisableKeys = 0x4521;
constexpr uint16_t kFeatDisableKeysByUsage = 0x4522;
constexpr uint16_t kFeatMultiplatform = 0x4531;
constexpr uint16_t kFeatReportRate = 0x8060;
constexpr uint16_t kFeatExtReportRate = 0x8061;
constexpr uint16_t kFeatColorLedEffects = 0x8070;
constexpr uint16_t kFeatRgbEffects = 0x8071;
constexpr uint16_t kFeatPerKeyV1 = 0x8080;
constexpr uint16_t kFeatPerKeyV2 = 0x8081;
constexpr uint16_t kFeatOnboardProfiles = 0x8100;

// Device types returned by 0x0005 func 2 (getDeviceType)
constexpr uint8_t kDevTypeKeyboard = 0x00;
constexpr uint8_t kDevTypeNumpad = 0x02;

// Known Logitech wireless receiver PIDs (from Solaar base_usb.py)
bool isReceiverPid(uint16_t pid) {
    switch (pid) {
    case 0xc52b:  // Unifying
    case 0xc52f:  // Nano
    case 0xc531:  // Nano
    case 0xc532:  // Unifying
    case 0xc534:  // Nano
    case 0xc537:  // Nano
    case 0xc539:  // Lightspeed (G900 / G903 / G Pro)
    case 0xc53a:  // Lightspeed (Powerplay)
    case 0xc53d:  // Lightspeed (G613)
    case 0xc53f:  // Lightspeed (G915 / G915 TKL / G Pro Wireless)
    case 0xc541:  // Lightspeed (G915 TKL / G733)
    case 0xc545:  // Lightspeed (G715 / G502 X / G Pro X TKL)
    case 0xc547:  // Lightspeed (G Pro X 2 / G515 / G915 X)
    case 0xc548:  // Logi Bolt
        return true;
    default:
        return false;
    }
}

bool isG213Pid(uint16_t pid) {
    return pid == 0xc336;
}

// Legacy wired Logitech G-series direct HID++ protocol parameters (from g810-led / OpenRGB).
// These boards expose vendor usage page 0xFF43 (interface 1) and may not answer HID++ 2.0 IRoot::ping,
// instead using fixed feature indices for per-key (0x12 .. 3c + commit 0x11 .. 5d) and effects (0x11 .. 3d).
struct LegacyGSeriesSpec {
    uint16_t pid;
    const char *name;
    uint8_t perKeyFeat;   // e.g. 0x0f (G910) or 0x0c (G810/G Pro/G513)
    uint8_t fxFeat;       // e.g. 0x10 (G910) or 0x0d (G810/G Pro/G513)
    uint8_t commitByte;   // 0x5d (G910) or 0x5d / 0x7b
    bool hasPerKey;
};

const LegacyGSeriesSpec *findLegacyGSeries(uint16_t pid) {
    static const std::array<LegacyGSeriesSpec, 10> kSpecs = {{
        {0xc32b, "Logitech G910 Orion Spark",    0x0f, 0x10, 0x5d, true},
        {0xc335, "Logitech G910 Orion Spectrum", 0x0f, 0x10, 0x5d, true},
        {0xc330, "Logitech G410 Atlas Spectrum", 0x0c, 0x0d, 0x5d, true},
        {0xc331, "Logitech G810 Orion Spectrum", 0x0c, 0x0d, 0x5d, true},
        {0xc337, "Logitech G810 Orion Spectrum", 0x0c, 0x0d, 0x5d, true},
        {0xc333, "Logitech G610 Orion",          0x0c, 0x0d, 0x5d, true},
        {0xc338, "Logitech G610 Orion",          0x0c, 0x0d, 0x5d, true},
        {0xc339, "Logitech G Pro",               0x0c, 0x0d, 0x5d, true},
        {0xc33c, "Logitech G513 Carbon",         0x0c, 0x0d, 0x5d, true},
        {0xc342, "Logitech G512",                0x0c, 0x0d, 0x5d, true},
    }};
    for (const auto &s : kSpecs) {
        if (s.pid == pid) return &s;
    }
    return nullptr;
}

std::string formatId(uint16_t vid, uint16_t pid) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04x_%04x", unsigned(vid), unsigned(pid));
    return std::string(buf);
}

std::string hidppErrorName(uint8_t code) {
    switch (code) {
    case 0x01: return "Unknown";
    case 0x02: return "InvalidArgument";
    case 0x03: return "OutOfRange";
    case 0x04: return "HwError";
    case 0x05: return "NotAllowed";
    case 0x06: return "InvalidFeatureIndex";
    case 0x07: return "InvalidFunctionId";
    case 0x08: return "Busy";
    case 0x09: return "Unsupported";
    default: {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "0x%02x", unsigned(code));
        return std::string(buf);
    }
    }
}

// Approximate Li-Ion / NiMH voltage (mV) -> percentage curve (matches Solaar 0x1001)
int voltageMvToPercent(int mv) {
    // Typical single-cell Li-Ion rechargeable (3500..4186 mV)
    if (mv >= 3400) {
        static const std::array<std::pair<int, int>, 11> kLiIon = {{
            {4186, 100}, {4067, 90}, {3989, 80}, {3922, 70}, {3859, 60},
            {3811, 50},  {3778, 40}, {3751, 30}, {3717, 20}, {3671, 10}, {3500, 0}
        }};
        for (size_t i = 0; i + 1 < kLiIon.size(); ++i) {
            if (mv >= kLiIon[i].first) return kLiIon[i].second;
            if (mv >= kLiIon[i + 1].first) {
                const double t = double(mv - kLiIon[i + 1].first) /
                                 double(kLiIon[i].first - kLiIon[i + 1].first);
                return int(std::lround(kLiIon[i + 1].second + t * (kLiIon[i].second - kLiIon[i + 1].second)));
            }
        }
        return 0;
    }
    // 2x AA/AAA alkaline/NiMH (2000..3000 mV)
    if (mv >= 1900) {
        const double pct = double(mv - 2000) / 1000.0 * 100.0;
        return std::clamp(int(std::lround(pct)), 0, 100);
    }
    return -1;
}

// --------------------------------------------------------------------------- Default ANSI TKL layout
// Standard USB HID keyboard usage IDs are stored in `hwPos` so per-key RGB
// (0x8081 / 0x8080) works even when no board-specific preset is installed.
std::vector<lk_rpc::KeySpec> buildDefaultTklLayout() {
    struct K { const char *label; double x; double y; double w; int hid; };
    static const std::vector<K> kKeys = {
        {"Esc",  0.0, 0.0, 1.0,  0x29},
        {"F1",   2.0, 0.0, 1.0,  0x3A}, {"F2",  3.0, 0.0, 1.0, 0x3B},
        {"F3",   4.0, 0.0, 1.0,  0x3C}, {"F4",  5.0, 0.0, 1.0, 0x3D},
        {"F5",   6.5, 0.0, 1.0,  0x3E}, {"F6",  7.5, 0.0, 1.0, 0x3F},
        {"F7",   8.5, 0.0, 1.0,  0x40}, {"F8",  9.5, 0.0, 1.0, 0x41},
        {"F9",  11.0, 0.0, 1.0,  0x42}, {"F10", 12.0, 0.0, 1.0, 0x43},
        {"F11", 13.0, 0.0, 1.0,  0x44}, {"F12", 14.0, 0.0, 1.0, 0x45},
        {"PrtSc", 15.25, 0.0, 1.0, 0x46}, {"ScrLk", 16.25, 0.0, 1.0, 0x47}, {"Pause", 17.25, 0.0, 1.0, 0x48},

        {"`", 0.0, 1.25, 1.0, 0x35}, {"1", 1.0, 1.25, 1.0, 0x1E}, {"2", 2.0, 1.25, 1.0, 0x1F},
        {"3", 3.0, 1.25, 1.0, 0x20}, {"4", 4.0, 1.25, 1.0, 0x21}, {"5", 5.0, 1.25, 1.0, 0x22},
        {"6", 6.0, 1.25, 1.0, 0x23}, {"7", 7.0, 1.25, 1.0, 0x24}, {"8", 8.0, 1.25, 1.0, 0x25},
        {"9", 9.0, 1.25, 1.0, 0x26}, {"0", 10.0, 1.25, 1.0, 0x27}, {"-", 11.0, 1.25, 1.0, 0x2D},
        {"=", 12.0, 1.25, 1.0, 0x2E}, {"Bksp", 13.0, 1.25, 2.0, 0x2A},
        {"Ins", 15.25, 1.25, 1.0, 0x49}, {"Home", 16.25, 1.25, 1.0, 0x4A}, {"PgUp", 17.25, 1.25, 1.0, 0x4B},

        {"Tab", 0.0, 2.25, 1.5, 0x2B}, {"Q", 1.5, 2.25, 1.0, 0x14}, {"W", 2.5, 2.25, 1.0, 0x1A},
        {"E", 3.5, 2.25, 1.0, 0x08}, {"R", 4.5, 2.25, 1.0, 0x15}, {"T", 5.5, 2.25, 1.0, 0x17},
        {"Y", 6.5, 2.25, 1.0, 0x1C}, {"U", 7.5, 2.25, 1.0, 0x18}, {"I", 8.5, 2.25, 1.0, 0x0C},
        {"O", 9.5, 2.25, 1.0, 0x12}, {"P", 10.5, 2.25, 1.0, 0x13}, {"[", 11.5, 2.25, 1.0, 0x2F},
        {"]", 12.5, 2.25, 1.0, 0x30}, {"\\", 13.5, 2.25, 1.5, 0x31},
        {"Del", 15.25, 2.25, 1.0, 0x4C}, {"End", 16.25, 2.25, 1.0, 0x4D}, {"PgDn", 17.25, 2.25, 1.0, 0x4E},

        {"Caps", 0.0, 3.25, 1.75, 0x39}, {"A", 1.75, 3.25, 1.0, 0x04}, {"S", 2.75, 3.25, 1.0, 0x16},
        {"D", 3.75, 3.25, 1.0, 0x07}, {"F", 4.75, 3.25, 1.0, 0x09}, {"G", 5.75, 3.25, 1.0, 0x0A},
        {"H", 6.75, 3.25, 1.0, 0x0B}, {"J", 7.75, 3.25, 1.0, 0x0D}, {"K", 8.75, 3.25, 1.0, 0x0E},
        {"L", 9.75, 3.25, 1.0, 0x0F}, {";", 10.75, 3.25, 1.0, 0x33}, {"'", 11.75, 3.25, 1.0, 0x34},
        {"Enter", 12.75, 3.25, 2.25, 0x28},

        {"LShift", 0.0, 4.25, 2.25, 0xE1}, {"Z", 2.25, 4.25, 1.0, 0x1D}, {"X", 3.25, 4.25, 1.0, 0x1B},
        {"C", 4.25, 4.25, 1.0, 0x06}, {"V", 5.25, 4.25, 1.0, 0x19}, {"B", 6.25, 4.25, 1.0, 0x05},
        {"N", 7.25, 4.25, 1.0, 0x11}, {"M", 8.25, 4.25, 1.0, 0x10}, {",", 9.25, 4.25, 1.0, 0x36},
        {".", 10.25, 4.25, 1.0, 0x37}, {"/", 11.25, 4.25, 1.0, 0x38}, {"RShift", 12.25, 4.25, 2.75, 0xE5},
        {"Up", 16.25, 4.25, 1.0, 0x52},

        {"LCtrl", 0.0, 5.25, 1.25, 0xE0}, {"Win", 1.25, 5.25, 1.25, 0xE3}, {"LAlt", 2.5, 5.25, 1.25, 0xE2},
        {"Space", 3.75, 5.25, 6.25, 0x2C},
        {"RAlt", 10.0, 5.25, 1.25, 0xE6}, {"Fn", 11.25, 5.25, 1.25, 0xE7},
        {"Menu", 12.5, 5.25, 1.25, 0x65}, {"RCtrl", 13.75, 5.25, 1.25, 0xE4},
        {"Left", 15.25, 5.25, 1.0, 0x50}, {"Down", 16.25, 5.25, 1.0, 0x51}, {"Right", 17.25, 5.25, 1.0, 0x4F},
    };
    std::vector<lk_rpc::KeySpec> out;
    out.reserve(kKeys.size());
    int slot = 1;
    for (const auto &k : kKeys) {
        lk_rpc::KeySpec ks;
        ks.label = k.label;
        ks.slot = slot++;
        ks.x = k.x;
        ks.y = k.y;
        ks.w = k.w;
        ks.h = 1.0;
        ks.hwPos = k.hid;
        out.push_back(std::move(ks));
    }
    return out;
}

// --------------------------------------------------------------------------- HID++ 2.0 session
struct FeatureInfo {
    uint8_t index = 0;
    uint8_t type = 0;
    uint8_t version = 0;
    bool present() const { return index != 0; }
};

class HidppSession {
public:
    HidppSession() = default;
    ~HidppSession() { close(); }

    HidppSession(const HidppSession &) = delete;
    HidppSession &operator=(const HidppSession &) = delete;

    bool openPath(const std::string &path, bool supportsVeryLong) {
        close();
        dev_ = hid_open_path(path.c_str());
        if (!dev_) return false;
        path_ = path;
        supportsVeryLong_ = supportsVeryLong;
        return true;
    }

    void close() {
        if (dev_) {
            hid_close(dev_);
            dev_ = nullptr;
        }
        path_.clear();
    }

    bool isOpen() const { return dev_ != nullptr; }
    bool supportsVeryLong() const { return supportsVeryLong_; }
    const std::string &path() const { return path_; }

    // Send a raw 20-byte (0x11) or 64-byte (0x12) packet for legacy G-series (G910/G810/G Pro/G513)
    // and drain any immediate ACK packet without requiring a matching swId.
    bool sendRaw(const std::vector<uint8_t> &pkt, int ackTimeoutMs = 60) {
        if (!dev_ || pkt.empty()) return false;
        const int written = hid_write(dev_, pkt.data(), pkt.size());
        if (written < 0) return false;
        if (ackTimeoutMs > 0) {
            std::array<uint8_t, 64> buf{};
            hid_read_timeout(dev_, buf.data(), buf.size(), ackTimeoutMs);
        }
        return true;
    }

    // Send a 20-byte (0x11) or 64-byte (0x12) HID++ 2.0 report and wait for matching response.
    // Returns payload starting at byte 4, or std::nullopt on error/timeout.
    std::optional<std::vector<uint8_t>> request(uint8_t devIdx, uint8_t featIdx, uint8_t funcId,
                                                const std::vector<uint8_t> &params = {},
                                                int timeoutMs = kDefaultTimeoutMs,
                                                std::string *errOut = nullptr,
                                                bool forceVeryLong = false) {
        if (!dev_) {
            if (errOut) *errOut = "HID device not open";
            return std::nullopt;
        }

        const bool useVeryLong = (forceVeryLong || params.size() > 16) && supportsVeryLong_;
        const size_t reportLen = useVeryLong ? kLenVeryLong : kLenLong;
        std::vector<uint8_t> pkt(reportLen, 0);
        pkt[0] = useVeryLong ? kReportVeryLong : kReportLong;
        pkt[1] = devIdx;
        pkt[2] = featIdx;
        pkt[3] = uint8_t(((funcId & 0x0F) << 4) | (kSwId & 0x0F));
        const size_t copyLen = std::min(params.size(), reportLen - 4);
        if (copyLen > 0) std::memcpy(pkt.data() + 4, params.data(), copyLen);

        int written = hid_write(dev_, pkt.data(), pkt.size());
        if (written < 0 && !useVeryLong && params.size() <= 3) {
            // Fallback to 7-byte short report on short-only endpoints
            std::array<uint8_t, kLenShort> shortPkt{};
            shortPkt[0] = kReportShort;
            shortPkt[1] = devIdx;
            shortPkt[2] = featIdx;
            shortPkt[3] = pkt[3];
            for (size_t i = 0; i < params.size(); ++i) shortPkt[4 + i] = params[i];
            written = hid_write(dev_, shortPkt.data(), shortPkt.size());
        }
        if (written < 0) {
            if (errOut) *errOut = "hid_write failed";
            return std::nullopt;
        }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        std::array<uint8_t, 64> buf{};

        while (true) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                if (errOut) *errOut = "HID++ timeout";
                return std::nullopt;
            }
            const int remMs = int(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            const int n = hid_read_timeout(dev_, buf.data(), buf.size(), std::max(1, remMs));
            if (n < 0) {
                if (errOut) *errOut = "hid_read failed";
                return std::nullopt;
            }
            if (n == 0 || n < 7) continue;

            const uint8_t rId = buf[0];
            if (rId != kReportShort && rId != kReportLong && rId != kReportVeryLong) continue;
            if (buf[1] != devIdx) continue;

            // HID++ 2.0 error frame
            if (buf[2] == 0xFF && buf[3] == featIdx && buf[4] == pkt[3]) {
                if (errOut) *errOut = "HID++ 2.0 error: " + hidppErrorName(buf[5]);
                return std::nullopt;
            }
            // HID++ 1.0 error frame
            if (buf[2] == 0x8F && buf[3] == featIdx && buf[4] == pkt[3]) {
                if (errOut) *errOut = "HID++ 1.0 error: " + hidppErrorName(buf[5]);
                return std::nullopt;
            }

            if (buf[2] == featIdx && buf[3] == pkt[3]) {
                return std::vector<uint8_t>(buf.begin() + 4, buf.begin() + n);
            }
        }
    }

    int ping(uint8_t devIdx, int timeoutMs = 200) {
        auto resp = request(devIdx, 0x00, 0x01, {0x00, 0x00, 0xAA}, timeoutMs);
        if (!resp || resp->size() < 3) return 0;
        if ((*resp)[2] != 0xAA) return 0;
        return int((*resp)[0]);
    }

    FeatureInfo getFeature(uint8_t devIdx, uint16_t featureId) {
        FeatureInfo fi;
        auto resp = request(devIdx, 0x00, 0x00,
                            {uint8_t((featureId >> 8) & 0xFF), uint8_t(featureId & 0xFF), 0x00},
                            300);
        if (!resp || resp->size() < 3) return fi;
        fi.index = (*resp)[0];
        fi.type = (*resp)[1];
        fi.version = (*resp)[2];
        return fi;
    }

private:
    hid_device *dev_ = nullptr;
    std::string path_;
    bool supportsVeryLong_ = false;
};

// --------------------------------------------------------------------------- Logitech HID++ Driver
class LogitechHidppDriver {
public:
    LogitechHidppDriver() {
        hid_init();
        layout_ = buildDefaultTklLayout();
    }
    ~LogitechHidppDriver() {
        session_.close();
        hid_exit();
    }

    void loadPresetsFromRoots(const Json &params) {
        const std::string single = params.get("presetDir").asString();
        if (!single.empty()) {
            lk_rpc::BoardPreset p;
            if (lk_rpc::loadPresetDir(single, p) && p.backend == "logitech_hidpp") {
                upsertPreset(std::move(p));
            }
        }
        const Json &rootsArr = params.get("presetsRoots");
        if (rootsArr.isArray()) {
            std::vector<lk_rpc::BoardPreset> discovered = collectPresetsFromRoots(rootsArr);
            for (auto &p : discovered) upsertPreset(std::move(p));
        }
    }

    Json probe(const Json &params) {
        loadPresetsFromRoots(params);

        // Quick verify if already connected
        if (session_.isOpen()) {
            if (legacySpec_) {
                // Verify the USB PID is still present without re-opening
                bool stillPresent = false;
                hid_device_info *h = hid_enumerate(kLogitechVid, usbPid_);
                if (h) { stillPresent = true; hid_free_enumeration(h); }
                if (stillPresent) return probeResult(true);
            } else if (session_.ping(devIdx_, 150) >= 2) {
                if (hasBatteryFeature()) {
                    int b = queryBatteryInternal();
                    if (b >= 0) battery_ = b;
                }
                return probeResult(true);
            }
        }

        // Reset and enumerate Logitech HID++ endpoints (USB, Receivers, Bluetooth)
        session_.close();
        connected_ = false;
        legacySpec_ = nullptr;
        features_.clear();
        pollingRates_.clear();
        profileCount_ = 0;
        battery_ = -1;
        osIndexWindows_ = -1;
        osIndexMac_ = -1;
        backlightMaxLevel_ = 7;

        struct Candidate {
            std::string path;
            uint16_t pid = 0;
            uint16_t usagePage = 0;
            uint16_t usage = 0;
            int interfaceNumber = -1;
            bool isBluetooth = false;
            int score = 0;
        };

        std::vector<Candidate> candidates;
        hid_device_info *head = hid_enumerate(kLogitechVid, 0x0000);
        for (hid_device_info *cur = head; cur; cur = cur->next) {
            if (!cur->path) continue;
            const bool isBt = (cur->interface_number == -1);
            const bool vendorHidpp =
                (cur->usage_page == kHidppUsagePage || cur->usage_page == kHidppUsagePageAlt);
            const bool legacyG = (findLegacyGSeries(cur->product_id) != nullptr && cur->interface_number == 1);

            // Accept vendor HID++ pages (USB/receiver/BT), legacy G-series iface 1, or BlueZ HID++ nodes
            if (!vendorHidpp && !legacyG && !isBt) continue;

            int score = 0;
            if (vendorHidpp) {
                if (cur->usage == kUsageVeryLong || cur->usage == 0x0602 || cur->usage == 0x0604) score = 40;
                else if (cur->usage == kUsageLong || cur->usage == 0x0202) score = 30;
                else if (cur->usage == kUsageShort) score = 15;
                else score = 10;
            } else if (legacyG) {
                score = 25;
            } else {
                // Bluetooth fallback (Linux hidraw sometimes reports usage_page 0/1 on BT)
                score = 5;
            }

            Candidate c;
            c.path = cur->path;
            c.pid = cur->product_id;
            c.usagePage = cur->usage_page;
            c.usage = cur->usage;
            c.interfaceNumber = cur->interface_number;
            c.isBluetooth = isBt;
            c.score = score;
            candidates.push_back(std::move(c));
        }
        if (head) hid_free_enumeration(head);

        // Prefer wired keyboards first, then receivers, then Bluetooth; higher-capability reports first
        std::sort(candidates.begin(), candidates.end(), [](const Candidate &a, const Candidate &b) {
            const int aTier = a.isBluetooth ? 2 : (isReceiverPid(a.pid) ? 1 : 0);
            const int bTier = b.isBluetooth ? 2 : (isReceiverPid(b.pid) ? 1 : 0);
            if (aTier != bTier) return aTier < bTier;
            if (a.pid != b.pid) return a.pid < b.pid;
            return a.score > b.score;
        });

        std::set<std::string> triedPaths;
        for (const auto &cand : candidates) {
            const bool hasVeryLong =
                (cand.usage == kUsageVeryLong || cand.usage == 0x0602 || cand.usage == 0x0604 ||
                 findLegacyGSeries(cand.pid) != nullptr);
            if (triedPaths.count(cand.path)) continue;

            if (!session_.openPath(cand.path, hasVeryLong)) continue;
            triedPaths.insert(cand.path);

            const bool receiver = isReceiverPid(cand.pid) && !cand.isBluetooth;
            std::vector<uint8_t> indicesToTry;
            if (receiver) {
                indicesToTry = {1, 2, 3, 4, 5, 6};
            } else {
                indicesToTry = {kDevWired, 0x00, 1, 2};
            }

            for (uint8_t idx : indicesToTry) {
                if (session_.ping(idx, 180) < 2) continue;

                // Filter by device type if 0x0005 is present (skip mice, headsets, etc.)
                FeatureInfo fName = session_.getFeature(idx, kFeatDeviceName);
                uint8_t devType = kDevTypeKeyboard;
                if (fName.present()) {
                    auto typeResp = session_.request(idx, fName.index, 2, {}, 250);
                    if (typeResp && !typeResp->empty()) {
                        devType = (*typeResp)[0];
                    }
                    if (devType != kDevTypeKeyboard && devType != kDevTypeNumpad) {
                        continue;
                    }
                } else if (receiver) {
                    continue;
                }

                // Found a Logitech HID++ 2.0 keyboard!
                devIdx_ = idx;
                usbPid_ = cand.pid;
                wirelessPid_ = cand.pid;
                transport_ = cand.isBluetooth ? "bluetooth" : (receiver ? "dongle" : "wired");
                deviceName_ = queryDeviceName(fName);
                discoverFeatures();
                queryModelId();
                selectPresetForDevice();
                if (hasBatteryFeature()) {
                    battery_ = queryBatteryInternal();
                }
                connected_ = true;
                return probeResult(true);
            }

            // Fallback for wired legacy G-series (G910, G810, G610, G410, G Pro, G512/G513)
            // which use fixed direct HID++ RGB packets on interface 1 without answering IRoot::ping
            if (cand.interfaceNumber == 1) {
                if (const LegacyGSeriesSpec *leg = findLegacyGSeries(cand.pid)) {
                    legacySpec_ = leg;
                    devIdx_ = kDevWired;
                    usbPid_ = cand.pid;
                    wirelessPid_ = cand.pid;
                    transport_ = "wired";
                    deviceName_ = leg->name;
                    selectPresetForDevice();
                    connected_ = true;
                    return probeResult(true);
                }
            }

            session_.close();
        }

        return probeResult(false);
    }

    Json effects() const {
        // PreviewKind enum values (see keyboard_device.h):
        // 1=Off, 2=Solid, 3=ReactiveKey, 5=Twinkle, 8=Breathing,
        // 9=SpectrumCycle, 10=RippleOut, 11=ScrollingWave
        struct E {
            int id;
            const char *name;
            bool isOff;
            bool alwaysRainbow;
            bool usesSpeed;
            bool usesDirection;
            bool isReactive;
            int preview;
        };

        // White-only MX / Office keyboards (0x1982 / 0x1983 without RGB)
        if (!legacySpec_ && !hasRgbFeature() && hasBacklightFeature()) {
            static const std::vector<E> kMxEffects = {
                {0, "Off",       true,  false, false, false, false, 1},
                {1, "Static",    false, false, false, false, false, 2},
                {2, "Breathing", false, false, false, false, false, 8},
                {3, "Contrast",  false, false, false, false, false, 2},
                {4, "Reaction",  false, false, false, false, true,  3},
                {5, "Random",    false, false, false, false, false, 5},
                {6, "Waves",     false, false, false, false, false, 11},
            };
            Json arr = Json::array();
            for (const auto &e : kMxEffects) {
                Json o = Json::object();
                o["id"] = e.id;
                o["name"] = e.name;
                o["isOff"] = e.isOff;
                o["alwaysRainbow"] = e.alwaysRainbow;
                o["usesSpeed"] = e.usesSpeed;
                o["usesDirection"] = e.usesDirection;
                o["isReactive"] = e.isReactive;
                o["preview"] = e.preview;
                arr.push(std::move(o));
            }
            return arr;
        }

        // 0x8070 (G910/G810/G Pro/G513) supports Off, Solid, Breathing, Color Cycle, Wave.
        // 0x8071 (Lightsync v2: G915/G815/G515/Pro X TKL) also supports Starlight, Echo Press, Ripple.
        static const std::vector<E> kRgb8070Effects = {
            {0, "Off",         true,  false, false, false, false, 1},
            {1, "Solid",       false, false, false, false, false, 2},
            {2, "Breathing",   false, false, true,  false, false, 8},
            {3, "Color Cycle", false, true,  true,  false, false, 9},
            {4, "Wave",        false, true,  true,  true,  false, 11},
        };
        static const std::vector<E> kRgb8071Effects = {
            {0, "Off",         true,  false, false, false, false, 1},
            {1, "Solid",       false, false, false, false, false, 2},
            {2, "Breathing",   false, false, true,  false, false, 8},
            {3, "Color Cycle", false, true,  true,  false, false, 9},
            {4, "Wave",        false, true,  true,  true,  false, 11},
            {5, "Starlight",   false, false, true,  false, false, 5},
            {6, "Echo Press",  false, false, true,  false, true,  3},
            {7, "Ripple",      false, false, true,  false, true,  10},
        };
        const auto &srcEffects = hasFeature(kFeatRgbEffects) ? kRgb8071Effects : kRgb8070Effects;
        Json arr = Json::array();
        for (const auto &e : srcEffects) {
            Json o = Json::object();
            o["id"] = e.id;
            o["name"] = e.name;
            o["isOff"] = e.isOff;
            o["alwaysRainbow"] = e.alwaysRainbow;
            o["usesSpeed"] = e.usesSpeed;
            o["usesDirection"] = e.usesDirection;
            o["isReactive"] = e.isReactive;
            o["preview"] = e.preview;
            arr.push(std::move(o));
        }
        return arr;
    }

    Json readBattery() {
        if (connected_ && hasBatteryFeature()) {
            const int b = queryBatteryInternal();
            if (b >= 0) battery_ = b;
        }
        Json r = Json::object();
        r["battery"] = battery_;
        return r;
    }

    Json applyPerKey(const Json &params) {
        ensureConnected();
        const Json &colors = params.get("colors");
        if (!colors.isArray()) throw std::runtime_error("Missing colors array");
        const int brightness = std::clamp(params.get("brightness").asInt(5), 0, 5);
        const double scale = double(brightness) / 5.0;

        struct KeyColor {
            uint8_t keyId;
            uint8_t r, g, b;
            double x;
        };
        std::vector<KeyColor> entries;
        const size_t n = std::min(layout_.size(), colors.arr.size());
        entries.reserve(n);
        uint32_t sumR = 0, sumG = 0, sumB = 0;

        for (size_t i = 0; i < n; ++i) {
            const Json &c = colors.arr[i];
            if (!c.isArray() || c.arr.size() < 3) continue;
            const uint8_t r = uint8_t(std::lround(std::clamp(c.arr[0].asInt(0), 0, 255) * scale));
            const uint8_t g = uint8_t(std::lround(std::clamp(c.arr[1].asInt(0), 0, 255) * scale));
            const uint8_t b = uint8_t(std::lround(std::clamp(c.arr[2].asInt(0), 0, 255) * scale));
            sumR += r;
            sumG += g;
            sumB += b;
            const int hidId = layout_[i].hwPos;
            if (hidId > 0 && hidId <= 0xFE) {
                entries.push_back({uint8_t(hidId), r, g, b, layout_[i].x});
            }
        }

        if (legacySpec_) {
            applyLegacyPerKey(entries);
            return lk_rpc::okResult();
        }

        if (hasFeature(kFeatPerKeyV2)) {
            enableSoftwareLightingControl(true);
            applyPerKeyV2(entries);
            return lk_rpc::okResult();
        }
        if (hasFeature(kFeatPerKeyV1)) {
            enableSoftwareLightingControl(true);
            applyPerKeyV1(entries);
            return lk_rpc::okResult();
        }

        // G213 Prodigy 5-zone horizontal RGB mapping via 0x8070
        if (isG213Pid(wirelessPid_) && hasFeature(kFeatColorLedEffects) && !entries.empty()) {
            enableSoftwareLightingControl(false);
            applyFiveZoneRgb(entries);
            return lk_rpc::okResult();
        }

        // Fallback: average color via 0x8071 / 0x8070 solid effect
        // (sumR/G/B are already scaled by brightness, so pass brightness=5 to avoid double scaling)
        if (n > 0 && hasRgbFeature()) {
            enableSoftwareLightingControl(false);
            const uint8_t avgR = uint8_t(sumR / n);
            const uint8_t avgG = uint8_t(sumG / n);
            const uint8_t avgB = uint8_t(sumB / n);
            applyEffectInternal(1, avgR, avgG, avgB, 5, 3, 0);
            return lk_rpc::okResult();
        }

        throw std::runtime_error("Keyboard does not expose per-key RGB over HID++");
    }

    Json applyEffect(const Json &params) {
        ensureConnected();
        const int effectId = params.get("effectId").asInt(1);
        const Json &color = params.get("color");
        uint8_t r = 255, g = 255, b = 255;
        if (color.isArray() && color.arr.size() >= 3) {
            r = uint8_t(std::clamp(color.arr[0].asInt(255), 0, 255));
            g = uint8_t(std::clamp(color.arr[1].asInt(255), 0, 255));
            b = uint8_t(std::clamp(color.arr[2].asInt(255), 0, 255));
        }
        const int brightness = std::clamp(params.get("brightness").asInt(5), 0, 5);
        const int speed = std::clamp(params.get("speed").asInt(3), 1, 5);
        const int direction = params.get("direction").asInt(0);

        if (legacySpec_) {
            applyLegacyEffect(effectId, r, g, b, brightness, speed, direction);
            return lk_rpc::okResult();
        }

        if (!hasRgbFeature() && hasBacklightFeature()) {
            applyMxBacklight(effectId, brightness);
            return lk_rpc::okResult();
        }

        enableSoftwareLightingControl(false);
        applyEffectInternal(effectId, r, g, b, brightness, speed, direction);
        return lk_rpc::okResult();
    }

    Json readDeviceSettings() {
        Json r = Json::object();
        r["pollingRate"] = queryPollingRate();
        r["activeProfile"] = queryActiveProfile();
        r["winLock"] = queryWinLock();
        r["macMode"] = queryMacMode();
        return r;
    }

    Json setPollingRate(const Json &params) {
        ensureConnected();
        const int hz = params.get("hz").asInt(1000);
        if (hz <= 0) throw std::runtime_error("Invalid polling rate");

        if (hasFeature(kFeatExtReportRate)) {
            const uint8_t idx = hzToExtReportRateIndex(hz);
            std::string err;
            if (!session_.request(devIdx_, featIdx(kFeatExtReportRate), 2, {idx}, 400, &err)) {
                throw std::runtime_error("Failed to set extended report rate: " + err);
            }
            return lk_rpc::okResult();
        }
        if (hasFeature(kFeatReportRate)) {
            const uint8_t ms = uint8_t(std::clamp(1000 / hz, 1, 8));
            std::string err;
            if (!session_.request(devIdx_, featIdx(kFeatReportRate), 2, {ms}, 400, &err)) {
                throw std::runtime_error("Failed to set report rate: " + err);
            }
            return lk_rpc::okResult();
        }
        throw std::runtime_error("Keyboard does not support polling rate configuration");
    }

    Json setActiveProfile(const Json &params) {
        ensureConnected();
        if (!hasFeature(kFeatOnboardProfiles)) {
            throw std::runtime_error("Keyboard does not support onboard profiles");
        }
        const int slot = std::max(0, params.get("slot").asInt(0));
        const uint16_t profileId = uint16_t(slot + 1);
        const uint8_t fIdx = featIdx(kFeatOnboardProfiles);

        // Ensure onboard mode is active (mode = 1)
        session_.request(devIdx_, fIdx, 1, {0x01}, 300);

        std::string err;
        if (!session_.request(devIdx_, fIdx, 3,
                              {uint8_t((profileId >> 8) & 0xFF), uint8_t(profileId & 0xFF)},
                              400, &err)) {
            throw std::runtime_error("Failed to switch onboard profile: " + err);
        }
        return lk_rpc::okResult();
    }

    Json setWinLock(const Json &params) {
        ensureConnected();
        const bool locked = params.get("locked").asBool(false);

        if (hasFeature(kFeatDisableKeys)) {
            const uint8_t fIdx = featIdx(kFeatDisableKeys);
            uint8_t mask = 0;
            if (auto cur = session_.request(devIdx_, fIdx, 1, {}, 300); cur && !cur->empty()) {
                mask = (*cur)[0];
            }
            constexpr uint8_t kWinKeyBit = 0x10;
            if (locked) mask |= kWinKeyBit;
            else mask &= uint8_t(~kWinKeyBit);

            std::string err;
            if (!session_.request(devIdx_, fIdx, 2, {mask}, 400, &err)) {
                throw std::runtime_error("Failed to update Win Lock: " + err);
            }
            winLockCached_ = locked;
            return lk_rpc::okResult();
        }

        if (hasFeature(kFeatDisableKeysByUsage)) {
            const uint8_t fIdx = featIdx(kFeatDisableKeysByUsage);
            const uint8_t funcId = locked ? 1 : 2;  // 1=disableKeys, 2=enableKeys
            std::string err;
            if (!session_.request(devIdx_, fIdx, funcId, {0xE3, 0xE7}, 400, &err)) {
                throw std::runtime_error("Failed to update Win Lock (by usage): " + err);
            }
            winLockCached_ = locked;
            return lk_rpc::okResult();
        }

        throw std::runtime_error("Keyboard does not support Game Mode / Win Lock");
    }

    Json setMacMode(const Json &params) {
        ensureConnected();
        const bool isMac = params.get("isMac").asBool(false);
        if (!hasFeature(kFeatMultiplatform)) {
            return lk_rpc::okResult();
        }
        const int targetIdx = isMac ? osIndexMac_ : osIndexWindows_;
        if (targetIdx < 0) {
            return lk_rpc::okResult();
        }
        const uint8_t fIdx = featIdx(kFeatMultiplatform);
        // 0x4531 func 3: setHostPlatform(hostIndex=0xFF current, platformIndex)
        std::string err;
        if (!session_.request(devIdx_, fIdx, 3, {0xFF, uint8_t(targetIdx)}, 400, &err)) {
            throw std::runtime_error("Failed to switch OS platform: " + err);
        }
        macModeCached_ = isMac;
        return lk_rpc::okResult();
    }

    static std::string toHexBytes(const std::vector<uint8_t> &v) {
        std::string s;
        for (size_t i = 0; i < v.size(); ++i) {
            char b[4];
            std::snprintf(b, sizeof(b), i ? " %02x" : "%02x", unsigned(v[i]));
            s += b;
        }
        return s;
    }

    // Comprehensive HID++ 2.0 diagnostic dump: enumerates EVERY feature via IFeatureSet (0x0001)
    // and queries 0x8070 / 0x8071 / 0x8080 / 0x8081 / 0x8060 / 0x4522 descriptors.
    Json diagnose() {
        ensureConnected();
        Json out = Json::object();
        out["info"] = buildInfo();
        out["legacyMode"] = (legacySpec_ != nullptr);
        out["supportsVeryLong"] = session_.supportsVeryLong();
        out["path"] = session_.path();

        // Enumerate full feature table via IFeatureSet (0x0001)
        Json allFeats = Json::array();
        FeatureInfo fSet = session_.getFeature(devIdx_, 0x0001);
        if (fSet.present()) {
            auto cntResp = session_.request(devIdx_, fSet.index, 0, {}, 300);
            const int count = (cntResp && !cntResp->empty()) ? int((*cntResp)[0]) : 0;
            for (int i = 0; i <= count && i < 64; ++i) {
                auto fi = session_.request(devIdx_, fSet.index, 1, {uint8_t(i)}, 250);
                if (!fi || fi->size() < 3) continue;
                const uint16_t fid = uint16_t((uint16_t((*fi)[0]) << 8) | (*fi)[1]);
                char hex[8];
                std::snprintf(hex, sizeof(hex), "0x%04x", unsigned(fid));
                Json entry = Json::object();
                entry["index"] = i;
                entry["id"] = std::string(hex);
                entry["type"] = int((*fi)[2]);
                if (fi->size() >= 4) entry["version"] = int((*fi)[3]);
                allFeats.push(std::move(entry));
            }
        }
        out["allFeatures"] = std::move(allFeats);

        // Dump 0x8070 (COLOR_LED_EFFECTS) info & all zones
        if (hasFeature(kFeatColorLedEffects)) {
            const uint8_t fIdx = featIdx(kFeatColorLedEffects);
            Json d8070 = Json::object();
            if (auto r0 = session_.request(devIdx_, fIdx, 0, {}, 300)) {
                d8070["func0_getInfo"] = toHexBytes(*r0);
                const int zCount = r0->empty() ? 0 : std::min(int((*r0)[0]), 8);
                Json zones = Json::array();
                for (int z = 0; z < zCount; ++z) {
                    Json zo = Json::object();
                    zo["zone"] = z;
                    if (auto rz = session_.request(devIdx_, fIdx, 1, {uint8_t(z)}, 250)) {
                        zo["func1_getZoneInfo"] = toHexBytes(*rz);
                        const int effCnt = (rz->size() >= 4) ? std::min(int((*rz)[3]), 16) : 0;
                        Json effs = Json::array();
                        for (int e = 0; e < effCnt; ++e) {
                            if (auto re = session_.request(devIdx_, fIdx, 2, {uint8_t(z), uint8_t(e)}, 250)) {
                                effs.push(toHexBytes(*re));
                            }
                        }
                        zo["func2_effects"] = std::move(effs);
                    }
                    zones.push(std::move(zo));
                }
                d8070["zones"] = std::move(zones);
            }
            if (auto r7 = session_.request(devIdx_, fIdx, 7, {}, 250)) {
                d8070["func7_swControl"] = toHexBytes(*r7);
            }
            out["feat_0x8070"] = std::move(d8070);
        }

        // Dump 0x8071 (RGB_EFFECTS) info
        if (hasFeature(kFeatRgbEffects)) {
            const uint8_t fIdx = featIdx(kFeatRgbEffects);
            Json d8071 = Json::object();
            if (auto r0 = session_.request(devIdx_, fIdx, 0, {}, 300)) {
                d8071["func0_getInfo"] = toHexBytes(*r0);
            }
            out["feat_0x8071"] = std::move(d8071);
        }

        // Dump 0x8080 (PER_KEY_LIGHTING v1) info
        if (hasFeature(kFeatPerKeyV1)) {
            const uint8_t fIdx = featIdx(kFeatPerKeyV1);
            Json d8080 = Json::object();
            if (auto r0 = session_.request(devIdx_, fIdx, 0, {}, 300)) {
                d8080["func0_getInfo"] = toHexBytes(*r0);
            }
            out["feat_0x8080"] = std::move(d8080);
        }

        // Dump 0x8081 (PER_KEY_LIGHTING v2) info
        if (hasFeature(kFeatPerKeyV2)) {
            const uint8_t fIdx = featIdx(kFeatPerKeyV2);
            Json d8081 = Json::object();
            if (auto r0 = session_.request(devIdx_, fIdx, 0, {}, 300)) {
                d8081["func0_getInfo"] = toHexBytes(*r0);
            }
            out["feat_0x8081"] = std::move(d8081);
        }

        return out;
    }

    Json debugFeatures() const {
        Json o = Json::object();
        o["legacyMode"] = (legacySpec_ != nullptr);
        o["supportsVeryLong"] = session_.supportsVeryLong();
        Json f = Json::object();
        for (const auto &kv : features_) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "0x%04x", unsigned(kv.first));
            Json fi = Json::object();
            fi["index"] = int(kv.second.index);
            fi["version"] = int(kv.second.version);
            f[buf] = std::move(fi);
        }
        o["features"] = std::move(f);
        return o;
    }

    const std::vector<lk_rpc::KeySpec> &layout() const { return layout_; }

private:
    void ensureConnected() const {
        if (!connected_ || !session_.isOpen()) {
            throw std::runtime_error("Logitech keyboard not connected");
        }
    }

    bool hasFeature(uint16_t fid) const {
        auto it = features_.find(fid);
        return it != features_.end() && it->second.present();
    }

    uint8_t featIdx(uint16_t fid) const {
        auto it = features_.find(fid);
        return (it != features_.end()) ? it->second.index : 0;
    }

    bool hasBatteryFeature() const {
        return hasFeature(kFeatUnifiedBattery) ||
               hasFeature(kFeatBatteryStatus) ||
               hasFeature(kFeatBatteryVoltage);
    }

    bool hasRgbFeature() const {
        return hasFeature(kFeatRgbEffects) || hasFeature(kFeatColorLedEffects);
    }

    bool hasBacklightFeature() const {
        return hasFeature(kFeatBacklightV2) || hasFeature(kFeatBacklightV3);
    }

    void upsertPreset(lk_rpc::BoardPreset p) {
        for (auto &existing : presets_) {
            if (existing.id == p.id) {
                existing = std::move(p);
                return;
            }
        }
        presets_.push_back(std::move(p));
    }

    static std::vector<lk_rpc::BoardPreset> collectPresetsFromRoots(const Json &rootsArr) {
        std::vector<lk_rpc::BoardPreset> out;
        std::set<std::string> seen;
        for (const Json &rv : rootsArr.arr) {
            const std::string rootStr = rv.asString();
            if (rootStr.empty()) continue;
            std::error_code ec;
            const std::filesystem::path root(rootStr);
            if (!std::filesystem::is_directory(root, ec)) continue;
            for (const auto &entry : std::filesystem::directory_iterator(root, ec)) {
                if (!entry.is_directory(ec)) continue;
                lk_rpc::BoardPreset p;
                if (lk_rpc::loadPresetDir(entry.path(), p) && p.backend == "logitech_hidpp") {
                    if (seen.insert(p.id).second) out.push_back(std::move(p));
                }
            }
        }
        return out;
    }

    std::string queryDeviceName(const FeatureInfo &fName) {
        if (!fName.present()) return "Logitech Keyboard";
        auto countResp = session_.request(devIdx_, fName.index, 0, {}, 250);
        if (!countResp || countResp->empty()) return "Logitech Keyboard";
        const size_t totalLen = (*countResp)[0];
        if (totalLen == 0 || totalLen > 128) return "Logitech Keyboard";

        std::string name;
        name.reserve(totalLen);
        while (name.size() < totalLen) {
            const size_t prevSize = name.size();
            auto chunk = session_.request(devIdx_, fName.index, 1, {uint8_t(name.size())}, 250);
            if (!chunk || chunk->empty()) break;
            const size_t take = std::min(chunk->size(), totalLen - name.size());
            bool hitNull = false;
            for (size_t i = 0; i < take; ++i) {
                const char c = char((*chunk)[i]);
                if (c == '\0') {
                    hitNull = true;
                    break;
                }
                name.push_back(c);
            }
            if (hitNull || name.size() == prevSize) break;
        }
        return name.empty() ? "Logitech Keyboard" : name;
    }

    void discoverFeatures() {
        static const std::array<uint16_t, 16> kWanted = {
            kFeatDeviceFw,
            kFeatDeviceName,
            kFeatBatteryStatus,
            kFeatBatteryVoltage,
            kFeatUnifiedBattery,
            kFeatBacklightV2,
            kFeatBacklightV3,
            kFeatDisableKeys,
            kFeatDisableKeysByUsage,
            kFeatMultiplatform,
            kFeatReportRate,
            kFeatExtReportRate,
            kFeatColorLedEffects,
            kFeatRgbEffects,
            kFeatPerKeyV1,
            kFeatPerKeyV2,
        };
        for (uint16_t fid : kWanted) {
            FeatureInfo fi = session_.getFeature(devIdx_, fid);
            if (fi.present()) features_[fid] = fi;
        }

        // Onboard profiles
        FeatureInfo fProf = session_.getFeature(devIdx_, kFeatOnboardProfiles);
        if (fProf.present()) {
            features_[kFeatOnboardProfiles] = fProf;
            auto desc = session_.request(devIdx_, fProf.index, 0, {}, 300);
            if (desc && desc->size() >= 8) {
                const int cnt = int((*desc)[7]);
                if (cnt > 0 && cnt <= 8) profileCount_ = cnt;
            }
            if (profileCount_ == 0) profileCount_ = 3;
        }

        // Multiplatform OS descriptors (0x4531, Solaar)
        if (hasFeature(kFeatMultiplatform)) {
            const uint8_t fIdx = featIdx(kFeatMultiplatform);
            auto info = session_.request(devIdx_, fIdx, 0, {}, 300);
            if (info && info->size() >= 4) {
                const int numDescriptors = std::min(int((*info)[3]), 8);
                for (int i = 0; i < numDescriptors; ++i) {
                    auto desc = session_.request(devIdx_, fIdx, 1, {uint8_t(i)}, 250);
                    if (!desc || desc->size() < 4) continue;
                    const uint8_t platIdx = (*desc)[0];
                    const uint16_t osMask = uint16_t((uint16_t((*desc)[2]) << 8) | (*desc)[3]);
                    // Bit 0..3 = Windows/WinEmb/Linux/Chrome, Bit 4..5 = macOS/iOS
                    if ((osMask & 0x0003) != 0 && osIndexWindows_ < 0) osIndexWindows_ = platIdx;
                    if ((osMask & 0x0010) != 0 && osIndexMac_ < 0) osIndexMac_ = platIdx;
                }
            }
        }

        // Backlight v2 level count (0x1982 func 0)
        if (hasFeature(kFeatBacklightV2)) {
            auto cfg = session_.request(devIdx_, featIdx(kFeatBacklightV2), 0, {}, 250);
            if (cfg && cfg->size() >= 4 && (*cfg)[3] > 0) {
                backlightMaxLevel_ = std::clamp(int((*cfg)[3]) - 1, 1, 16);
            }
        }

        // Supported polling rates
        if (hasFeature(kFeatExtReportRate)) {
            auto cap = session_.request(devIdx_, featIdx(kFeatExtReportRate), 0, {}, 300);
            if (cap && cap->size() >= 2) {
                const uint16_t mask = uint16_t((uint16_t((*cap)[0]) << 8) | (*cap)[1]);
                static const std::array<std::pair<int, int>, 7> kBits = {{
                    {0, 125}, {1, 250}, {2, 500}, {3, 1000}, {4, 2000}, {5, 4000}, {6, 8000}
                }};
                for (auto [bit, hz] : kBits) {
                    if (mask & (1u << bit)) pollingRates_.push_back(hz);
                }
            }
            if (pollingRates_.empty()) pollingRates_ = {125, 250, 500, 1000};
        } else if (hasFeature(kFeatReportRate)) {
            auto list = session_.request(devIdx_, featIdx(kFeatReportRate), 0, {}, 300);
            if (list && !list->empty()) {
                const uint8_t mask = (*list)[0];
                if (mask & 0x80) pollingRates_.push_back(125);
                if (mask & 0x08) pollingRates_.push_back(250);
                if (mask & 0x02) pollingRates_.push_back(500);
                if (mask & 0x01) pollingRates_.push_back(1000);
            }
            if (pollingRates_.empty()) pollingRates_ = {125, 250, 500, 1000};
        }
    }

    void queryModelId() {
        if (!hasFeature(kFeatDeviceFw)) return;
        auto resp = session_.request(devIdx_, featIdx(kFeatDeviceFw), 0, {}, 300);
        if (!resp || resp->size() < 13) return;
        const uint16_t wpid = uint16_t((uint16_t((*resp)[7]) << 8) | (*resp)[8]);
        if (wpid != 0 && wpid != 0xFFFF && isReceiverPid(usbPid_)) {
            wirelessPid_ = wpid;
        }
    }

    void selectPresetForDevice() {
        const std::string targetId = formatId(kLogitechVid, wirelessPid_);
        const std::string usbId = formatId(kLogitechVid, usbPid_);
        for (const auto &p : presets_) {
            if (p.id == targetId || p.id == usbId) {
                activePreset_ = p;
                if (!p.layout.empty()) layout_ = p.layout;
                if (!p.name.empty() && deviceName_ == "Logitech Keyboard") {
                    deviceName_ = p.name;
                }
                return;
            }
        }
        activePreset_ = {};
        layout_ = buildDefaultTklLayout();
    }

    int queryBatteryInternal() {
        if (hasFeature(kFeatUnifiedBattery)) {
            auto resp = session_.request(devIdx_, featIdx(kFeatUnifiedBattery), 1, {}, 300);
            if (resp && !resp->empty()) {
                const int soc = int((*resp)[0]);
                if (soc >= 0 && soc <= 100) return soc;
            }
        }
        if (hasFeature(kFeatBatteryStatus)) {
            auto resp = session_.request(devIdx_, featIdx(kFeatBatteryStatus), 0, {}, 300);
            if (resp && !resp->empty()) {
                const int pct = int((*resp)[0]);
                if (pct >= 0 && pct <= 100) return pct;
            }
        }
        if (hasFeature(kFeatBatteryVoltage)) {
            auto resp = session_.request(devIdx_, featIdx(kFeatBatteryVoltage), 0, {}, 300);
            if (resp && resp->size() >= 2) {
                const int mv = int((uint16_t((*resp)[0]) << 8) | (*resp)[1]);
                const int pct = voltageMvToPercent(mv);
                if (pct >= 0) return pct;
            }
        }
        return -1;
    }

    int queryPollingRate() {
        if (!connected_) return 1000;
        if (hasFeature(kFeatExtReportRate)) {
            auto resp = session_.request(devIdx_, featIdx(kFeatExtReportRate), 1, {}, 300);
            if (resp && !resp->empty()) return extReportRateIndexToHz((*resp)[0]);
        }
        if (hasFeature(kFeatReportRate)) {
            auto resp = session_.request(devIdx_, featIdx(kFeatReportRate), 1, {}, 300);
            if (resp && !resp->empty() && (*resp)[0] > 0) return 1000 / int((*resp)[0]);
        }
        return 1000;
    }

    int queryActiveProfile() {
        if (!connected_ || !hasFeature(kFeatOnboardProfiles)) return 0;
        auto resp = session_.request(devIdx_, featIdx(kFeatOnboardProfiles), 4, {}, 300);
        if (resp && resp->size() >= 2) {
            const uint16_t pid = uint16_t((uint16_t((*resp)[0]) << 8) | (*resp)[1]);
            if (pid >= 1 && pid <= 8) return int(pid - 1);
        }
        return 0;
    }

    bool queryWinLock() {
        if (!connected_) return false;
        if (hasFeature(kFeatDisableKeys)) {
            auto resp = session_.request(devIdx_, featIdx(kFeatDisableKeys), 1, {}, 300);
            if (resp && !resp->empty()) {
                winLockCached_ = (((*resp)[0] & 0x10) != 0);
                return winLockCached_;
            }
        }
        return winLockCached_;
    }

    bool queryMacMode() {
        if (!connected_ || !hasFeature(kFeatMultiplatform) || osIndexMac_ < 0) return macModeCached_;
        // 0x4531 func 2: getHostPlatform(hostIndex=0xFF current) -> [hostIdx, ..., platformIdx]
        auto resp = session_.request(devIdx_, featIdx(kFeatMultiplatform), 2, {0xFF}, 300);
        if (resp && resp->size() >= 3) {
            macModeCached_ = (int((*resp)[2]) == osIndexMac_);
        }
        return macModeCached_;
    }

    static uint8_t hzToExtReportRateIndex(int hz) {
        if (hz >= 8000) return 6;
        if (hz >= 4000) return 5;
        if (hz >= 2000) return 4;
        if (hz >= 1000) return 3;
        if (hz >= 500)  return 2;
        if (hz >= 250)  return 1;
        return 0;
    }

    static int extReportRateIndexToHz(uint8_t idx) {
        switch (idx) {
        case 0: return 125;
        case 1: return 250;
        case 2: return 500;
        case 3: return 1000;
        case 4: return 2000;
        case 5: return 4000;
        case 6: return 8000;
        default: return 1000;
        }
    }

    void enableSoftwareLightingControl(bool enable) {
        if (hasFeature(kFeatRgbEffects)) {
            session_.request(devIdx_, featIdx(kFeatRgbEffects), 7,
                             {uint8_t(enable ? 0x01 : 0x00), 0x01}, 250);
        } else if (hasFeature(kFeatColorLedEffects)) {
            session_.request(devIdx_, featIdx(kFeatColorLedEffects), 8,
                             {uint8_t(enable ? 0x01 : 0x00)}, 250);
        }
    }

    // MX Mechanical / MX Keys white backlighting (Solaar 0x1982 / 0x1983)
    void applyMxBacklight(int effectId, int brightness) {
        const bool enabled = (effectId != 0 && brightness > 0);
        const uint8_t level = enabled
            ? uint8_t(std::clamp(int(std::lround(double(brightness) / 5.0 * backlightMaxLevel_)), 1, backlightMaxLevel_))
            : uint8_t(0);

        if (hasFeature(kFeatBacklightV2)) {
            const uint8_t fIdx = featIdx(kFeatBacklightV2);
            // func 1: setBacklightConfig(enabled, options=0x03 manual, effect, level)
            // Effects on MX Mechanical (0x1982 v3): 0=Static, 1=Breathing, 2=Contrast, 3=Reaction, 4=Random, 5=Waves
            const uint8_t mxEff = uint8_t(std::clamp(effectId - 1, 0, 5));
            std::string err;
            if (!session_.request(devIdx_, fIdx, 1,
                                  {uint8_t(enabled ? 0x01 : 0x00), 0x03, mxEff, level},
                                  350, &err)) {
                // Older 0x1982 v0..v2 only takes [enabled, options] + func 3 setLevel
                std::string fallbackErr;
                if (!session_.request(devIdx_, fIdx, 1, {uint8_t(enabled ? 0x01 : 0x00), 0x03}, 300, &fallbackErr)) {
                    throw std::runtime_error("Failed to update MX backlight: " + fallbackErr);
                }
                if (enabled && !session_.request(devIdx_, fIdx, 3, {level}, 300, &fallbackErr)) {
                    throw std::runtime_error("Failed to set MX backlight level: " + fallbackErr);
                }
            }
            return;
        }

        if (hasFeature(kFeatBacklightV3)) {
            const uint8_t fIdx = featIdx(kFeatBacklightV3);
            const uint8_t mxEff = uint8_t(std::clamp(effectId - 1, 0, 5));
            std::string err;
            if (!session_.request(devIdx_, fIdx, 1,
                                  {uint8_t(enabled ? 0x01 : 0x00), 0x03, mxEff, level},
                                  350, &err)) {
                std::string fallbackErr;
                if (!session_.request(devIdx_, fIdx, 1,
                                      {uint8_t(enabled ? 0x01 : 0x00), 0x03, mxEff},
                                      350, &fallbackErr)) {
                    throw std::runtime_error("Failed to update MX backlight (v3): " + fallbackErr);
                }
                if (enabled) {
                    session_.request(devIdx_, fIdx, 3, {level}, 300);
                }
            }
            return;
        }
    }

    void applyEffectInternal(int effectId, uint8_t r, uint8_t g, uint8_t b,
                             int brightness, int speed, int direction) {
        const uint8_t pct = uint8_t(std::clamp(brightness * 20, 0, 100));
        static const std::array<uint16_t, 5> kPeriodsMs = {8000, 5000, 3000, 1800, 900};
        const uint16_t period = kPeriodsMs[size_t(std::clamp(speed - 1, 0, 4))];
        const uint8_t pHi = uint8_t((period >> 8) & 0xFF);
        const uint8_t pLo = uint8_t(period & 0xFF);

        const double scale = double(brightness) / 5.0;
        const uint8_t sr = uint8_t(std::lround(r * scale));
        const uint8_t sg = uint8_t(std::lround(g * scale));
        const uint8_t sb = uint8_t(std::lround(b * scale));

        if (hasFeature(kFeatRgbEffects)) {
            const uint8_t fIdx = featIdx(kFeatRgbEffects);
            int clusterCount = 1;
            if (auto info = session_.request(devIdx_, fIdx, 0, {}, 250); info && !info->empty()) {
                clusterCount = std::clamp(int((*info)[0]), 1, 2);
            }
            for (int cluster = 0; cluster < clusterCount; ++cluster) {
                std::vector<uint8_t> p(16, 0);
                p[0] = uint8_t(cluster);
                switch (effectId) {
                case 0:  // Off
                    p[1] = 0x00;
                    break;
                case 1:  // Solid / Fixed
                    p[1] = 0x01;
                    p[2] = sr; p[3] = sg; p[4] = sb;
                    break;
                case 2:  // Breathing
                    p[1] = 0x02;
                    p[2] = r; p[3] = g; p[4] = b;
                    p[5] = pHi; p[6] = pLo;
                    p[7] = 0x00;
                    p[8] = pct;
                    break;
                case 3:  // Color Cycle
                    p[1] = 0x03;
                    p[7] = pHi; p[8] = pLo;
                    p[9] = pct;
                    break;
                case 4:  // Wave
                    p[1] = 0x04;
                    p[7] = pLo;
                    p[8] = uint8_t(direction == 0 ? 0x01 : 0x06);
                    p[9] = pct;
                    p[10] = pHi;
                    break;
                case 5:  // Starlight
                    p[1] = 0x05;
                    p[2] = r; p[3] = g; p[4] = b;
                    p[5] = uint8_t(r / 4); p[6] = uint8_t(g / 4); p[7] = uint8_t(b / 4);
                    p[8] = pHi; p[9] = pLo;
                    break;
                case 6:  // Echo Press (Reactive)
                    p[1] = 0x06;
                    p[2] = r; p[3] = g; p[4] = b;
                    p[5] = 0x00; p[6] = 0x00; p[7] = 0x00;
                    p[8] = pHi; p[9] = pLo;
                    break;
                case 7:  // Ripple
                default:
                    p[1] = 0x07;
                    p[2] = r; p[3] = g; p[4] = b;
                    p[5] = pHi; p[6] = pLo;
                    p[7] = pct;
                    break;
                }
                p[14] = 0x01;  // Persistent flag on supported 0x8071 firmware
                std::string err;
                if (!session_.request(devIdx_, fIdx, 1, p, 350, &err) && cluster == 0) {
                    throw std::runtime_error("Failed to apply Lightsync RGB effect: " + err);
                }
            }
            return;
        }

        if (hasFeature(kFeatColorLedEffects)) {
            const uint8_t fIdx = featIdx(kFeatColorLedEffects);
            // Smooth hardware periods matching Logitech G Hub / g810-led (speed 1=slowest .. 5=fastest)
            static const std::array<uint16_t, 5> kSlowPeriodsMs = {16000, 11000, 7000, 4000, 2000};
            static const std::array<uint16_t, 5> kWavePeriodsMs = {8000, 5500, 3500, 2000, 1000};
            const size_t spIdx = size_t(std::clamp(speed - 1, 0, 4));
            const uint16_t slowPeriod = kSlowPeriodsMs[spIdx];
            const uint16_t wavePeriod = kWavePeriodsMs[spIdx];
            const uint8_t spHi = uint8_t((slowPeriod >> 8) & 0xFF);
            const uint8_t spLo = uint8_t(slowPeriod & 0xFF);
            const uint8_t wpHi = uint8_t((wavePeriod >> 8) & 0xFF);
            const uint8_t wpLo = uint8_t(wavePeriod & 0xFF);

            // Query zone count from 0x8070 func 0 (default 2: keys + logo).
            // On G213 Prodigy, zone 0 controls all 5 key zones together; writing zones 1..5
            // afterwards would clobber Wave with Color Cycle.
            int zoneCount = 1;
            if (!isG213Pid(wirelessPid_)) {
                zoneCount = 2;
                if (auto zInfo = session_.request(devIdx_, fIdx, 0, {}, 250); zInfo && !zInfo->empty()) {
                    zoneCount = std::clamp(int((*zInfo)[0]), 1, 6);
                }
            }
            // Apply to all zones (0 = keys, 1 = G-logo/badge, ...)
            for (int zone = 0; zone < zoneCount; ++zone) {
                // Logo/secondary zones on G910/G810 only support effects 0..3 (no Wave),
                // so map Wave -> Color Cycle on secondary zones so logo stays synced.
                const int zoneEff = (zone > 0 && effectId >= 4) ? 3 : effectId;
                std::vector<uint8_t> p(16, 0);
                p[0] = uint8_t(zone);
                switch (zoneEff) {
                case 0:  // Off
                    p[1] = 0x00;
                    break;
                case 1:  // Solid / Fixed
                    p[1] = 0x01;
                    p[2] = sr; p[3] = sg; p[4] = sb;
                    break;
                case 2:  // Breathing (index 2 -> 0x000A on 0x8070 v3)
                    p[1] = 0x02;
                    p[2] = r; p[3] = g; p[4] = b;
                    p[5] = spHi; p[6] = spLo;
                    p[7] = 0x00;  // Smooth sine waveform
                    p[8] = pct;
                    break;
                case 3:  // Color Cycle (index 3 -> 0x0003)
                    p[1] = 0x03;
                    p[7] = spHi; p[8] = spLo;
                    p[9] = pct;
                    break;
                case 4:  // Wave (index 4 -> 0x0004: p[8]=periodLo, p[9]=dir, p[10]=intensity, p[11]=periodHi)
                default:
                    p[1] = 0x04;
                    p[8] = wpLo;
                    p[9] = uint8_t(direction == 0 ? 0x01 : 0x06);  // 0x01=Horizontal L->R, 0x06=R->L
                    p[10] = pct;
                    p[11] = wpHi;
                    break;
                }
                std::string err;
                if (!session_.request(devIdx_, fIdx, 3, p, 350, &err) && zone == 0) {
                    throw std::runtime_error("Failed to apply LED effect: " + err);
                }
            }
            // On G910/G810 (0x8080), the G-logo (0x01) and model nameplate (0x02) live in
            // group 0x10; explicitly set them for Off/Solid so they always match.
            if (hasFeature(kFeatPerKeyV1) && (effectId == 0 || effectId == 1)) {
                const uint8_t lr = (effectId == 0) ? 0 : sr;
                const uint8_t lg = (effectId == 0) ? 0 : sg;
                const uint8_t lb = (effectId == 0) ? 0 : sb;
                const uint8_t fPk = featIdx(kFeatPerKeyV1);
                std::vector<uint8_t> logoPayload = {
                    0x00, 0x10, 0x00, 0x02,
                    0x01, lr, lg, lb,
                    0x02, lr, lg, lb,
                };
                session_.request(devIdx_, fPk, 3, logoPayload, 250, nullptr, true);
                session_.request(devIdx_, fPk, 5, {0x00}, 250);
            }
            return;
        }

        throw std::runtime_error("Keyboard does not expose lighting control over HID++");
    }

    // G213 Prodigy: average per-key colors into 5 horizontal zones (zones 1..5 in 0x8070)
    template <typename EntryVec>
    void applyFiveZoneRgb(const EntryVec &entries) {
        double maxX = 1.0;
        for (const auto &e : entries) maxX = std::max(maxX, e.x);
        std::array<uint32_t, 5> sr{}, sg{}, sb{}, cnt{};
        for (const auto &e : entries) {
            const size_t z = std::min<size_t>(4, size_t((e.x / (maxX + 0.001)) * 5.0));
            sr[z] += e.r; sg[z] += e.g; sb[z] += e.b; cnt[z]++;
        }
        const uint8_t fIdx = featIdx(kFeatColorLedEffects);
        for (size_t z = 0; z < 5; ++z) {
            const uint8_t r = cnt[z] ? uint8_t(sr[z] / cnt[z]) : 0;
            const uint8_t g = cnt[z] ? uint8_t(sg[z] / cnt[z]) : 0;
            const uint8_t b = cnt[z] ? uint8_t(sb[z] / cnt[z]) : 0;
            std::vector<uint8_t> p(16, 0);
            p[0] = uint8_t(z + 1);  // G213 zones are 1..5
            p[1] = 0x01;            // Fixed
            p[2] = r; p[3] = g; p[4] = b;
            std::string err;
            if (!session_.request(devIdx_, fIdx, 3, p, 250, &err)) {
                throw std::runtime_error("Failed to apply 5-zone RGB: " + err);
            }
        }
    }

    template <typename EntryVec>
    void applyPerKeyV2(const EntryVec &entries) {
        const uint8_t fIdx = featIdx(kFeatPerKeyV2);
        const size_t keysPerPkt = session_.supportsVeryLong() ? 13 : 4;

        for (size_t i = 0; i < entries.size(); i += keysPerPkt) {
            const size_t batch = std::min(keysPerPkt, entries.size() - i);
            std::vector<uint8_t> payload;
            payload.reserve(keysPerPkt * 4);
            for (size_t j = 0; j < batch; ++j) {
                const auto &e = entries[i + j];
                payload.push_back(e.keyId);
                payload.push_back(e.r);
                payload.push_back(e.g);
                payload.push_back(e.b);
            }
            if (batch < keysPerPkt) payload.push_back(0xFF);
            std::string err;
            if (!session_.request(devIdx_, fIdx, 1, payload, 250, &err)) {
                throw std::runtime_error("Failed to write per-key RGB (v2): " + err);
            }
        }

        std::string commitErr;
        if (!session_.request(devIdx_, fIdx, 6, {0x00}, 300, &commitErr)) {
            if (!session_.request(devIdx_, fIdx, 4, {0x00}, 300, &commitErr)) {
                throw std::runtime_error("Failed to commit per-key RGB (v2): " + commitErr);
            }
        }
    }

    template <typename EntryVec>
    void applyPerKeyV1(const EntryVec &entries) {
        // HID++ 2.0 0x8080 (G910 / G810 / G610 / G410 / G Pro / G512 / G513):
        //   func 3 (0x3x) with 64-byte 0x12 report: [0x00, group, 0x00, count, (keyId, r, g, b)...]
        //   func 5 (0x5x) with 20-byte 0x11 report: commit frame
        const uint8_t fIdx = featIdx(kFeatPerKeyV1);
        std::vector<std::array<uint8_t, 4>> stdKeys, gKeys;
        for (const auto &e : entries) {
            if (e.keyId >= 180 && e.keyId <= 188) {
                gKeys.push_back({uint8_t(e.keyId - 179), e.r, e.g, e.b});
            } else {
                stdKeys.push_back({e.keyId, e.r, e.g, e.b});
            }
        }

        auto sendGroup = [&](uint8_t group, const std::vector<std::array<uint8_t, 4>> &list) {
            const size_t keysPerPkt = session_.supportsVeryLong() ? 13 : 3;
            for (size_t i = 0; i < list.size(); i += keysPerPkt) {
                const size_t batch = std::min(keysPerPkt, list.size() - i);
                std::vector<uint8_t> payload;
                payload.reserve(4 + batch * 4);
                payload.push_back(0x00);
                payload.push_back(group);
                payload.push_back(0x00);
                payload.push_back(uint8_t(batch));
                for (size_t j = 0; j < batch; ++j) {
                    payload.push_back(list[i + j][0]);
                    payload.push_back(list[i + j][1]);
                    payload.push_back(list[i + j][2]);
                    payload.push_back(list[i + j][3]);
                }
                std::string err;
                if (!session_.request(devIdx_, fIdx, 3, payload, 250, &err, true)) {
                    throw std::runtime_error("Failed to write per-key RGB (v1): " + err);
                }
            }
        };

        sendGroup(0x01, stdKeys);
        if (!gKeys.empty()) sendGroup(0x04, gKeys);

        // Also color logo & nameplate (group 0x10: 0x01 = G logo, 0x02 = G910 badge) with average color
        if (!entries.empty()) {
            uint32_t ar = 0, ag = 0, ab = 0;
            for (const auto &e : entries) { ar += e.r; ag += e.g; ab += e.b; }
            const uint8_t lr = uint8_t(ar / entries.size());
            const uint8_t lg = uint8_t(ag / entries.size());
            const uint8_t lb = uint8_t(ab / entries.size());
            sendGroup(0x10, {{0x01, lr, lg, lb}, {0x02, lr, lg, lb}});
        }

        // Commit frame (func 5 on 0x8080)
        std::string commitErr;
        if (!session_.request(devIdx_, fIdx, 5, {0x00}, 300, &commitErr)) {
            throw std::runtime_error("Failed to commit per-key RGB (v1): " + commitErr);
        }
    }

    // Legacy G-series (G910 / G810 / G610 / G410 / G Pro / G512 / G513) direct per-key RGB
    // Matches g810-led: 64-byte 0x12 [0x12, 0xff, feat, 0x3c, 0x00, group, 0x00, count, (key,r,g,b)...]
    // followed by 20-byte commit [0x11, 0xff, feat, commitByte, 0x00...]
    template <typename EntryVec>
    void applyLegacyPerKey(const EntryVec &entries) {
        if (!legacySpec_) return;
        const uint8_t feat = legacySpec_->perKeyFeat;
        // Split standard keys (group 0x01) and G-keys (group 0x04, keyId 0xB4..0xBC -> 0x01..0x09)
        std::vector<std::array<uint8_t, 4>> stdKeys, gKeys;
        for (const auto &e : entries) {
            if (e.keyId >= 180 && e.keyId <= 188) {
                gKeys.push_back({uint8_t(e.keyId - 179), e.r, e.g, e.b});
            } else {
                stdKeys.push_back({e.keyId, e.r, e.g, e.b});
            }
        }

        auto sendGroup = [&](uint8_t group, const std::vector<std::array<uint8_t, 4>> &list) {
            constexpr size_t kPerPkt = 13;
            for (size_t i = 0; i < list.size(); i += kPerPkt) {
                const size_t batch = std::min(kPerPkt, list.size() - i);
                std::vector<uint8_t> pkt(kLenVeryLong, 0);
                pkt[0] = kReportVeryLong;
                pkt[1] = kDevWired;
                pkt[2] = feat;
                pkt[3] = 0x3c;
                pkt[4] = 0x00;
                pkt[5] = group;
                pkt[6] = 0x00;
                pkt[7] = uint8_t(batch);
                for (size_t j = 0; j < batch; ++j) {
                    pkt[8 + j * 4 + 0] = list[i + j][0];
                    pkt[8 + j * 4 + 1] = list[i + j][1];
                    pkt[8 + j * 4 + 2] = list[i + j][2];
                    pkt[8 + j * 4 + 3] = list[i + j][3];
                }
                session_.sendRaw(pkt, 30);
            }
        };

        sendGroup(0x01, stdKeys);
        if (!gKeys.empty()) sendGroup(0x04, gKeys);

        // Commit frame
        std::vector<uint8_t> commit(kLenLong, 0);
        commit[0] = kReportLong;
        commit[1] = kDevWired;
        commit[2] = feat;
        commit[3] = legacySpec_->commitByte;
        session_.sendRaw(commit, 50);
    }

    void applyLegacyEffect(int effectId, uint8_t r, uint8_t g, uint8_t b,
                           int brightness, int speed, int direction) {
        if (!legacySpec_) return;
        const double scale = double(brightness) / 5.0;
        const uint8_t sr = uint8_t(std::lround(r * scale));
        const uint8_t sg = uint8_t(std::lround(g * scale));
        const uint8_t sb = uint8_t(std::lround(b * scale));
        const uint8_t pct = uint8_t(std::clamp(brightness * 20, 0, 100));
        static const std::array<uint16_t, 5> kPeriodsMs = {8000, 5000, 3000, 1800, 900};
        const uint16_t period = kPeriodsMs[size_t(std::clamp(speed - 1, 0, 4))];
        const uint8_t pHi = uint8_t((period >> 8) & 0xFF);
        const uint8_t pLo = uint8_t(period & 0xFF);

        std::vector<uint8_t> pkt(kLenLong, 0);
        pkt[0] = kReportLong;
        pkt[1] = kDevWired;
        pkt[2] = legacySpec_->fxFeat;
        pkt[3] = 0x3d;
        pkt[4] = 0x00;  // Zone 0 (all keys)
        switch (effectId) {
        case 0:  // Off
            pkt[5] = 0x00;
            break;
        case 1:  // Solid
            pkt[5] = 0x01;
            pkt[6] = sr; pkt[7] = sg; pkt[8] = sb;
            break;
        case 2:  // Breathing
            pkt[5] = 0x02;
            pkt[6] = r; pkt[7] = g; pkt[8] = b;
            pkt[9] = pHi; pkt[10] = pLo;
            pkt[11] = 0x00;
            pkt[12] = pct;
            break;
        case 3:  // Color Cycle
            pkt[5] = 0x03;
            pkt[11] = pHi; pkt[12] = pLo;
            pkt[13] = pct;
            break;
        case 4:  // Wave (matches 0x8070: p[8]=periodLo, p[9]=dir, p[10]=intensity, p[11]=periodHi)
        default:
            pkt[5] = 0x04;
            pkt[12] = pLo;
            pkt[13] = uint8_t(direction == 0 ? 0x01 : 0x06);
            pkt[14] = pct;
            pkt[15] = pHi;
            break;
        }
        if (!session_.sendRaw(pkt, 80)) {
            throw std::runtime_error("Failed to send legacy G-series effect packet");
        }
    }

    Json buildInfo() const {
        Json caps = Json::object();
        const bool hasRgb = hasRgbFeature() || (legacySpec_ != nullptr);
        const bool hasBacklight = hasBacklightFeature();
        const bool hasPerKey = hasFeature(kFeatPerKeyV2) || hasFeature(kFeatPerKeyV1) ||
                               (legacySpec_ != nullptr && legacySpec_->hasPerKey) || hasRgb;
        caps["hasPerKeyRgb"] = hasPerKey;
        caps["hasEffects"] = hasRgb || hasBacklight;
        caps["hasKeymap"] = false;
        caps["hasReadBack"] = false;
        caps["hasBattery"] = hasBatteryFeature();
        caps["maxBrightness"] = 5;
        caps["maxSpeed"] = 5;
        caps["hasActuation"] = false;
        caps["hasRapidTrigger"] = false;
        caps["hasDeadzone"] = false;
        caps["hasLiveTravel"] = false;
        caps["hasSocd"] = false;
        caps["hasPollingRate"] = !pollingRates_.empty();
        caps["profileCount"] = profileCount_;
        Json rates = Json::array();
        for (int hz : pollingRates_) rates.push(hz);
        caps["pollingRates"] = std::move(rates);

        Json info = Json::object();
        info["id"] = connected_ ? formatId(kLogitechVid, wirelessPid_) : "046d_0000";
        info["name"] = connected_ ? deviceName_ : "Logitech HID++ Keyboard";
        info["vid"] = int(kLogitechVid);
        info["pid"] = int(connected_ ? wirelessPid_ : 0);
        info["backend"] = "logitech_hidpp";
        info["transport"] = connected_ ? transport_ : "none";
        info["battery"] = battery_;
        info["caps"] = std::move(caps);
        return info;
    }

    Json probeResult(bool connected) const {
        Json r = Json::object();
        r["connected"] = connected;
        r["info"] = buildInfo();
        return r;
    }

    HidppSession session_;
    bool connected_ = false;
    const LegacyGSeriesSpec *legacySpec_ = nullptr;
    uint8_t devIdx_ = kDevWired;
    uint16_t usbPid_ = 0;
    uint16_t wirelessPid_ = 0;
    std::string transport_ = "none";
    std::string deviceName_ = "Logitech Keyboard";
    int battery_ = -1;
    int profileCount_ = 0;
    int osIndexWindows_ = -1;
    int osIndexMac_ = -1;
    int backlightMaxLevel_ = 7;
    bool winLockCached_ = false;
    bool macModeCached_ = false;
    std::vector<int> pollingRates_;
    std::map<uint16_t, FeatureInfo> features_;
    std::vector<lk_rpc::BoardPreset> presets_;
    lk_rpc::BoardPreset activePreset_;
    std::vector<lk_rpc::KeySpec> layout_;
};

}  // namespace

int main() {
    LogitechHidppDriver drv;
    return lk_rpc::runServer("logitech_hidpp", [&](const std::string &method, const Json &params, bool &) -> Json {
        if (method == "probe")                return drv.probe(params);
        if (method == "layout")               return lk_rpc::serializeLayout(drv.layout());
        if (method == "effects")              return drv.effects();
        if (method == "read_battery")         return drv.readBattery();
        if (method == "apply_per_key")        return drv.applyPerKey(params);
        if (method == "apply_effect")         return drv.applyEffect(params);
        if (method == "read_device_settings") return drv.readDeviceSettings();
        if (method == "set_polling_rate")     return drv.setPollingRate(params);
        if (method == "set_active_profile")   return drv.setActiveProfile(params);
        if (method == "set_win_lock")         return drv.setWinLock(params);
        if (method == "set_mac_mode")         return drv.setMacMode(params);
        if (method == "debug_features")       return drv.debugFeatures();
        if (method == "diagnose")             return drv.diagnose();
        throw std::runtime_error("Unsupported method: " + method);
    });
}
