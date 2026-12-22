#include "hidpp_session.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace logi_hidpp {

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

int voltageMvToPercent(int mv) {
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
    if (mv >= 1900) {
        const double pct = double(mv - 2000) / 1000.0 * 100.0;
        return std::clamp(int(std::lround(pct)), 0, 100);
    }
    return -1;
}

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

bool HidppSession::openPath(const std::string &path, bool supportsVeryLong) {
    close();
    dev_ = hid_open_path(path.c_str());
    if (!dev_) return false;
    path_ = path;
    supportsVeryLong_ = supportsVeryLong;
    return true;
}

void HidppSession::close() {
    if (dev_) {
        hid_close(dev_);
        dev_ = nullptr;
    }
    path_.clear();
}

bool HidppSession::sendRaw(const std::vector<uint8_t> &pkt, int ackTimeoutMs) {
    if (!dev_ || pkt.empty()) return false;
    const int written = hid_write(dev_, pkt.data(), pkt.size());
    if (written < 0) return false;
    if (ackTimeoutMs > 0) {
        std::array<uint8_t, 64> buf{};
        hid_read_timeout(dev_, buf.data(), buf.size(), ackTimeoutMs);
    }
    return true;
}

std::optional<std::vector<uint8_t>> HidppSession::request(uint8_t devIdx, uint8_t featIdx, uint8_t funcId,
                                                          const std::vector<uint8_t> &params,
                                                          int timeoutMs,
                                                          std::string *errOut,
                                                          bool forceVeryLong) {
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

        if (buf[2] == 0xFF && buf[3] == featIdx && buf[4] == pkt[3]) {
            if (errOut) *errOut = "HID++ 2.0 error: " + hidppErrorName(buf[5]);
            return std::nullopt;
        }
        if (buf[2] == 0x8F && buf[3] == featIdx && buf[4] == pkt[3]) {
            if (errOut) *errOut = "HID++ 1.0 error: " + hidppErrorName(buf[5]);
            return std::nullopt;
        }

        if (buf[2] == featIdx && buf[3] == pkt[3]) {
            return std::vector<uint8_t>(buf.begin() + 4, buf.begin() + n);
        }
    }
}

int HidppSession::ping(uint8_t devIdx, int timeoutMs) {
    auto resp = request(devIdx, 0x00, 0x01, {0x00, 0x00, 0xAA}, timeoutMs);
    if (!resp || resp->size() < 3) return 0;
    if ((*resp)[2] != 0xAA) return 0;
    return int((*resp)[0]);
}

FeatureInfo HidppSession::getFeature(uint8_t devIdx, uint16_t featureId) {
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

}  // namespace logi_hidpp
