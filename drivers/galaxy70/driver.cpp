// Galaxy 70 driver implementation: hidapi + sonix-feature (cable) + sonix-dongle (2.4 GHz).
#include "driver.h"

#include <chrono>
#include <cstring>
#include <fstream>
#include <hidapi/hidapi.h>
#include <thread>

namespace g70 {

#include "layout_data.inc"

const std::vector<Key> &layout() {
    static const std::vector<Key> v(std::begin(kLayout), std::end(kLayout));
    return v;
}

const std::vector<Effect> &effects() {
    static const std::vector<Effect> v(std::begin(kEffects), std::end(kEffects));
    return v;
}

namespace {

constexpr uint16_t kVID = 0x05ac, kPID = 0x024f;

// ---- wired protocol constants (sonix-feature) --------------------------------
constexpr uint16_t kWiredPage = 0xFF13, kWiredUsage = 0x0001;
constexpr int kPacket = 64;
constexpr int kCmdDelayMs = 35;
constexpr int kHandshakeAttempts = 3;
constexpr uint8_t kStart = 0x18, kSave = 0x02, kFinish = 0xF0, kLightMode = 0x13;
constexpr uint8_t kPerKeyRgb = 0x23, kReadPerKeyRgb = 0xF5, kCustomEffect = 0x80;
constexpr int kTablePackets = 9;

// ---- dongle protocol constants (sonix-dongle) ---------------------------------
constexpr uint16_t kDonglePage = 0xFF60, kDongleUsage = 0x0061;
constexpr int kFrame = 32, kFrameWire = 33, kBlocks = 20;
constexpr int kXferTimeoutMs = 300;
constexpr int kBlockAckTimeoutMs = 25;
constexpr int kControlSettleMs = 15;
constexpr int kBlockPaceMs = 5;
constexpr int kReadAckAttempts = 10;
constexpr int kReadAckPollMs = 5;
constexpr int kDescriptorMaxBytes = 4096;

void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

std::string narrowAscii(const wchar_t *text) {
    std::string out;
    if (!text) return out;
    for (const wchar_t *q = text; *q; ++q) out += char(*q < 128 ? *q : '?');
    return out;
}

hid_device *openInterface(const Interface &iface) {
    hid_device *h = hid_open_path(iface.path.c_str());
    if (!h) throw DeviceError("cannot open " + iface.path + " (udev rule for 05ac missing?)");
    return h;
}

uint8_t frameChecksum(const std::string &frame) {
    uint8_t sum = 0;
    for (int i = 0; i < kFrame - 1; i++) sum += uint8_t(frame[i]);
    return sum;
}

// ---- report descriptor parser -> total bits per direction ----------------------
struct DescTotals { int inBits = 0, outBits = 0, featBits = 0; };

DescTotals parseDescriptor(const std::vector<uint8_t> &d) {
    DescTotals totals;
    size_t i = 0;
    uint32_t reportSize = 0, reportCount = 0;
    struct Frame { uint32_t size, count; };
    std::vector<Frame> stack;
    while (i < d.size()) {
        const uint8_t b = d[i];
        if (b == 0xFE) {  // long item: 3-byte header, then `longSize` data bytes
            const size_t longSize = i + 1 < d.size() ? d[i + 1] : 0;
            i += 3 + longSize;
            continue;
        }
        size_t itemSize = b & 3;
        if (itemSize == 3) itemSize = 4;
        const int type = (b >> 2) & 3;
        const int tag = b >> 4;
        uint32_t value = 0;
        for (size_t k = 0; k < itemSize && i + 1 + k < d.size(); k++) {
            value |= uint32_t(d[i + 1 + k]) << (8 * k);
        }
        i += 1 + itemSize;
        if (type == 1) {  // global item (report size/count, push/pop)
            if (tag == 0x7) reportSize = value;
            else if (tag == 0x9) reportCount = value;
            else if (tag == 0xA) stack.push_back({reportSize, reportCount});
            else if (tag == 0xB && !stack.empty()) {
                reportSize = stack.back().size;
                reportCount = stack.back().count;
                stack.pop_back();
            }
        } else if (type == 0) {  // main item (input/output/feature data)
            const uint32_t bits = reportSize * reportCount;
            if (tag == 0x8) totals.inBits += int(bits);
            else if (tag == 0x9) totals.outBits += int(bits);
            else if (tag == 0xB) totals.featBits += int(bits);
        }
    }
    return totals;
}

void readDescriptorInfo(const std::string &path, const std::string &node,
                        std::string &name, DescTotals &totals) {
#ifdef __linux__
    std::string base = "/sys/class/hidraw/" + node + "/device/";
    std::ifstream ue(base + "uevent");
    std::string line;
    while (std::getline(ue, line))
        if (line.rfind("HID_NAME=", 0) == 0) name = line.substr(9);
    std::ifstream rd(base + "report_descriptor", std::ios::binary);
    if (rd) {
        std::vector<uint8_t> d((std::istreambuf_iterator<char>(rd)), std::istreambuf_iterator<char>());
        if (!d.empty()) {
            totals = parseDescriptor(d);
            return;
        }
    }
#else
    (void)node;
    (void)name;
#endif
#if defined(HID_API_VERSION_MAJOR) && (HID_API_VERSION_MAJOR > 0 || HID_API_VERSION_MINOR >= 14)
    // Cross-platform fallback via hidapi >= 0.14 (Windows / macOS / Linux without sysfs)
    if (!path.empty()) {
        hid_device *h = hid_open_path(path.c_str());
        if (h) {
            std::vector<uint8_t> d(kDescriptorMaxBytes);
            int n = hid_get_report_descriptor(h, d.data(), d.size());
            hid_close(h);
            if (n > 0) {
                d.resize(size_t(n));
                totals = parseDescriptor(d);
            }
        }
    }
#else
    (void)path;
#endif
}

}  // namespace

namespace hid {

void init() { static bool done = (hid_init(), true); (void)done; }

std::vector<Interface> list() {
    init();
    std::vector<Interface> out;
    hid_device_info *head = hid_enumerate(kVID, kPID);
    for (hid_device_info *p = head; p; p = p->next) {
        Interface i;
        i.path = p->path ? p->path : "";
        auto slash = i.path.find_last_of('/');
        i.node = slash == std::string::npos ? i.path : i.path.substr(slash + 1);
        i.product = narrowAscii(p->product_string);
        i.usagePage = p->usage_page;
        i.usage = p->usage;
        i.iface = p->interface_number;
        DescTotals t;
        readDescriptorInfo(i.path, i.node, i.name, t);
        i.inBytes = t.inBits / 8;
        i.outBytes = t.outBits / 8;
        i.featBytes = t.featBits / 8;
        out.push_back(i);
    }
    if (head) hid_free_enumeration(head);
    return out;
}

Link probe() {
    init();
    bool wired = false, dongle = false;
    hid_device_info *head = hid_enumerate(kVID, kPID);
    for (hid_device_info *p = head; p; p = p->next) {
        if (p->usage_page == kWiredPage && p->usage == kWiredUsage) wired = true;
        if (p->usage_page == kDonglePage && p->usage == kDongleUsage) dongle = true;
    }
    if (head) hid_free_enumeration(head);
    if (wired) return Link::Wired;
    if (dongle) return Link::Dongle;
    return Link::None;
}

}  // namespace hid

// =========================================================================== Wired
namespace {
std::string frame32(uint8_t a, uint8_t b, std::initializer_list<std::pair<int, uint8_t>> body) {
    std::string f(kFrame, '\0');
    f[0] = char(a); f[1] = char(b);
    for (auto &kv : body) f[kv.first] = char(kv.second);
    f[kFrame - 1] = char(frameChecksum(f));
    return f;
}
}  // namespace

std::unique_ptr<Wired> Wired::open() {
    hid::init();
    for (const Interface &i : hid::list()) {
        if (i.usagePage == kWiredPage && i.usage == kWiredUsage &&
            (i.featBytes == 0 || i.featBytes == kPacket || i.featBytes == kPacket + 1)) {
            auto w = std::unique_ptr<Wired>(new Wired());
            w->h_ = openInterface(i);
            return w;
        }
    }
    return nullptr;
}

Wired::~Wired() { if (h_) hid_close(h_); }

std::string Wired::getRaw() {
    sleepMs(kCmdDelayMs);
    unsigned char buf[kPacket + 1];
    std::memset(buf, 0, sizeof buf);
    buf[0] = 0;
    int rc = hid_get_feature_report(h_, buf, sizeof buf);
    if (rc < 0) throw DeviceError("hid_get_feature_report failed");
    return std::string(reinterpret_cast<char *>(buf), size_t(rc));
}

std::string Wired::pick(const std::string &raw, uint8_t cmd) {
    // Some firmware revisions include the report-ID byte in feature replies and some do not;
    // remember whichever offset actually carries the reply header.
    auto tryAt = [&](int off) {
        return raw.size() > size_t(off + 1) && uint8_t(raw[off]) == 0x04 && uint8_t(raw[off + 1]) == cmd;
    };
    if (tryAt(offset_)) return raw.substr(offset_, kPacket);
    int alt = 1 - offset_;
    if (tryAt(alt)) { offset_ = alt; return raw.substr(alt, kPacket); }
    return raw.substr(size_t(offset_), kPacket);
}

void Wired::sendPacket(const uint8_t *p, size_t n) {
    sleepMs(kCmdDelayMs);
    std::string buf(size_t(n) + 1, '\0');
    std::memcpy(&buf[1], p, n);
    if (hid_send_feature_report(h_, reinterpret_cast<const unsigned char *>(buf.data()), buf.size()) < 0)
        throw DeviceError("hid_send_feature_report failed");
}

void Wired::handshake(uint8_t cmd, uint8_t sub, uint8_t arg8, bool require) {
    std::string pkt(kPacket, '\0');
    pkt[0] = 0x04; pkt[1] = char(cmd); pkt[2] = char(sub); pkt[8] = char(arg8);
    std::string reply(kPacket, '\0');
    for (int attempt = 0; attempt < kHandshakeAttempts; attempt++) {
        sendPacket(reinterpret_cast<const uint8_t *>(pkt.data()), pkt.size());
        reply = pick(getRaw(), cmd);
        const bool acknowledged =
            uint8_t(reply[0]) == 0x04 && uint8_t(reply[1]) == cmd && uint8_t(reply[3]) == 0x01;
        if (acknowledged) return;
        if (uint8_t(reply[3]) != 0xFF) break;   // 0xFF = busy, one more try
    }
    if (require) throw DeviceError("no acknowledgement for command " + std::to_string(cmd));
}

void Wired::connect() { handshake(kStart); }

void Wired::setEffect(int effect, Rgb rgb, int brightness, int speed, int direction, bool colorful) {
    handshake(kStart);
    handshake(kLightMode, 0, 1);
    std::string p(kPacket, '\0');
    p[0] = char(effect & 0xFF);
    p[1] = char(rgb.r); p[2] = char(rgb.g); p[3] = char(rgb.b);
    p[8] = colorful ? 1 : 0;
    p[9] = char(brightness & 0xFF); p[10] = char(speed & 0xFF); p[11] = char(direction & 0xFF);
    p[14] = char(0xAA); p[15] = char(0x55);
    sendPacket(reinterpret_cast<const uint8_t *>(p.data()), p.size());
    handshake(kSave);
    handshake(kFinish, 0, 0, false);
}

void Wired::sendTable(const Table &table) {
    sleepMs(kCmdDelayMs);
    for (int off = 0; off < kSlots * 4; off += kPacket) {
        sendPacket(table.data() + off, kPacket);
        sleepMs(kCmdDelayMs);
    }
}

void Wired::uploadPerKeyTable(const Table &table, int brightness) {
    setEffect(kCustomEffect, {}, brightness);
    handshake(kStart);
    handshake(kPerKeyRgb, 0, kTablePackets);
    sendTable(table);
    handshake(kSave);
    handshake(kFinish, 0, 0, false);
}

void Wired::applyPerKey(const std::map<int, Rgb> &slots, int brightness) {
    Table t{};
    for (const auto &kv : slots) {
        int s = kv.first;
        if (s <= 0 || s >= kSlots) continue;
        t[s * 4] = uint8_t(s);
        t[s * 4 + 1] = kv.second.r; t[s * 4 + 2] = kv.second.g; t[s * 4 + 3] = kv.second.b;
    }
    uploadPerKeyTable(t, brightness);
}

Table Wired::readPerKeyTable() {
    sleepMs(kCmdDelayMs);
    std::string pkt(kPacket, '\0');
    pkt[0] = 0x04; pkt[1] = char(kReadPerKeyRgb); pkt[8] = char(kTablePackets);
    sendPacket(reinterpret_cast<const uint8_t *>(pkt.data()), pkt.size());
    bool acknowledged = false;
    std::string payload;
    for (int attempt = 0; attempt < kReadAckAttempts && !acknowledged; attempt++) {
        sleepMs(kReadAckPollMs);
        payload = pick(getRaw(), kReadPerKeyRgb);
        acknowledged = uint8_t(payload[3]) == 0x01;
    }
    if (!acknowledged) throw DeviceError("read command not acknowledged");
    Table t{};
    for (int packetIndex = 0; packetIndex < kTablePackets; packetIndex++) {
        std::string raw = getRaw();
        std::memcpy(t.data() + packetIndex * kPacket, raw.data() + offset_, kPacket);
    }
    return t;
}

// =========================================================================== Dongle
std::unique_ptr<Dongle> Dongle::open() {
    hid::init();
    for (const Interface &i : hid::list()) {
        if (i.usagePage == kDonglePage && i.usage == kDongleUsage &&
            (i.outBytes == 0 || i.outBytes == kFrame || i.outBytes == kFrame + 1)) {
            auto d = std::unique_ptr<Dongle>(new Dongle());
            d->h_ = openInterface(i);
            return d;
        }
    }
    return nullptr;
}

Dongle::~Dongle() { if (h_) hid_close(h_); }

std::string Dongle::xfer(const std::string &frame, bool wantReply, int timeoutMs) {
    std::string buf(1 + frame.size(), '\0');
    buf[0] = 0;                                 // report id 0
    std::memcpy(&buf[1], frame.data(), frame.size());
    if (hid_write(h_, reinterpret_cast<const unsigned char *>(buf.data()), buf.size()) < 0)
        throw DeviceError("hid_write failed");
    if (!wantReply) return {};
    unsigned char rbuf[kFrameWire];
    std::memset(rbuf, 0, sizeof rbuf);
    int n = hid_read_timeout(h_, rbuf, sizeof rbuf, timeoutMs);
    if (n <= 0) return {};
    return std::string(reinterpret_cast<char *>(rbuf), size_t(n));
}

std::optional<int> Dongle::battery() {
    std::string r = xfer(frame32(0x20, 0x01, {}), true);
    if (r.size() >= 4 && uint8_t(r[0]) == 0x20 && uint8_t(r[1]) == 0x01) {
        int v = uint8_t(r[3]);
        if (v > 0 && v <= 100) return v;
    }
    return std::nullopt;
}

void Dongle::applyPerKey(const std::map<int, Rgb> &slots, int brightness,
                         const std::map<int, Rgb> *previousSlots, int previousBrightness) {
    auto slotColor = [](const std::map<int, Rgb> &table, int slot) -> Rgb {
        auto it = table.find(slot);
        return it != table.end() ? it->second : Rgb{};
    };

    std::vector<std::string> dataFrames;
    for (int block = 0; block < kBlocks; block++) {
        // Block 0 has a 7-byte header and carries slots 1..6; later blocks use a 3-byte
        // header and carry 7 slots each.
        const int start = block == 0 ? 1 : 7 * block;
        const int count = block == 0 ? 6 : 7;
        const int off0 = block == 0 ? 7 : 3;

        if (previousSlots != nullptr) {
            bool blockChanged = false;
            for (int s = 0; s < count; s++) {
                const Rgb now = slotColor(slots, start + s);
                const Rgb prev = slotColor(*previousSlots, start + s);
                if (now.r != prev.r || now.g != prev.g || now.b != prev.b) {
                    blockChanged = true;
                    break;
                }
            }
            if (!blockChanged) continue;
        }

        std::string f(kFrame, '\0');
        f[0] = 0x14; f[1] = 0x1C; f[2] = char(block);
        for (int s = 0; s < count; s++) {
            auto it = slots.find(start + s);
            if (it == slots.end()) continue;
            int off = off0 + s * 4;
            f[off] = char(start + s);
            f[off + 1] = char(it->second.r); f[off + 2] = char(it->second.g); f[off + 3] = char(it->second.b);
        }
        f[kFrame - 1] = char(frameChecksum(f));
        dataFrames.push_back(std::move(f));
    }

    const bool needModeFrame = (previousSlots == nullptr || brightness != previousBrightness);
    if (!needModeFrame && dataFrames.empty()) return;

    std::vector<std::string> seq;
    seq.push_back(frame32(0x20, 0x01, {}));
    if (needModeFrame) {
        seq.push_back(frame32(0x05, 0x10, {{3, 0x80}, {12, uint8_t(brightness & 0xFF)}, {17, 0xAA}, {18, 0x55}}));
    }
    for (auto &df : dataFrames) seq.push_back(std::move(df));
    if (!dataFrames.empty()) {
        seq.push_back(frame32(0x14, 0x10, {{2, char(kBlocks)}, {17, 0xAA}, {18, 0x55}}));
    }

    for (const auto &frame : seq) {
        const bool isDataBlock = (uint8_t(frame[0]) == 0x14 && uint8_t(frame[1]) == 0x1C);
        // Wait for each data block's RF ACK (or pace at kBlockAckTimeoutMs if the dongle
        // does not echo data blocks) so the 2.4 GHz link does not drop blocks mid-burst.
        xfer(frame, true, isDataBlock ? kBlockAckTimeoutMs : kXferTimeoutMs);
        sleepMs(isDataBlock ? kBlockPaceMs : kControlSettleMs);
    }
}

}  // namespace g70
