// HID++ 2.0 constants, legacy G-series device tables, default TKL layout, and low-level HID++ session.
#pragma once

#include "../common/driver_rpc.hpp"

#include <hidapi/hidapi.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace logi_hidpp {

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

struct LegacyGSeriesSpec {
    uint16_t pid;
    const char *name;
    uint8_t perKeyFeat;   // e.g. 0x0f (G910) or 0x0c (G810/G Pro/G513)
    uint8_t fxFeat;       // e.g. 0x10 (G910) or 0x0d (G810/G Pro/G513)
    uint8_t commitByte;   // 0x5d (G910) or 0x5d / 0x7b
    bool hasPerKey;
};

struct FeatureInfo {
    uint8_t index = 0;
    uint8_t type = 0;
    uint8_t version = 0;
    bool present() const { return index != 0; }
};

bool isReceiverPid(uint16_t pid);
bool isG213Pid(uint16_t pid);
const LegacyGSeriesSpec *findLegacyGSeries(uint16_t pid);
std::string formatId(uint16_t vid, uint16_t pid);
std::string hidppErrorName(uint8_t code);
int voltageMvToPercent(int mv);
std::vector<lk_rpc::KeySpec> buildDefaultTklLayout();

class HidppSession {
public:
    HidppSession() = default;
    ~HidppSession() { close(); }

    HidppSession(const HidppSession &) = delete;
    HidppSession &operator=(const HidppSession &) = delete;

    bool openPath(const std::string &path, bool supportsVeryLong);
    void close();

    bool isOpen() const { return dev_ != nullptr; }
    bool supportsVeryLong() const { return supportsVeryLong_; }
    const std::string &path() const { return path_; }

    bool sendRaw(const std::vector<uint8_t> &pkt, int ackTimeoutMs = 60);

    std::optional<std::vector<uint8_t>> request(uint8_t devIdx, uint8_t featIdx, uint8_t funcId,
                                                const std::vector<uint8_t> &params = {},
                                                int timeoutMs = kDefaultTimeoutMs,
                                                std::string *errOut = nullptr,
                                                bool forceVeryLong = false);

    int ping(uint8_t devIdx, int timeoutMs = 200);
    FeatureInfo getFeature(uint8_t devIdx, uint16_t featureId);

private:
    hid_device *dev_ = nullptr;
    std::string path_;
    bool supportsVeryLong_ = false;
};

}  // namespace logi_hidpp
