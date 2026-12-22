// Galaxy 70 driver: HID transport + protocol, no UI code.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

struct hid_device_;   // from <hidapi/hidapi.h>

namespace g70 {

struct Rgb {
    uint8_t r = 0, g = 0, b = 0;
};

struct Key {
    std::string label;
    int code;
    int slot;
    double x, y, w;
};

struct Effect {
    int id;
    const char *name;
};

constexpr int kSlots = 144;                       // LED slots in the per-key table
using Table = std::array<uint8_t, kSlots * 4>;    // 576 bytes: [slot, r, g, b] x 144

const std::vector<Key> &layout();                 // the 82 keys of the board
const std::vector<Effect> &effects();             // built-in lighting effects

class DeviceError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// --------------------------------------------------------------------------- HID
struct Interface {
    std::string path, node, product, name;
    uint16_t usagePage = 0, usage = 0;
    int iface = 0;
    int inBytes = 0, outBytes = 0, featBytes = 0;
};

namespace hid {
void init();
std::vector<Interface> list();                    // 05ac:024f interfaces with report sizes
// Cheap presence check (enumeration only, no sysfs): which transport is plugged in right now.
enum class Link { None, Wired, Dongle };
Link probe();
}  // namespace hid

// ------------------------------------------------------------------- USB cable (FF13)
class Wired {
public:
    static std::unique_ptr<Wired> open();         // nullptr if no FF13:0001 interface
    ~Wired();
    Wired(const Wired &) = delete;
    Wired &operator=(const Wired &) = delete;

    void connect();                               // START handshake
    void setEffect(int effect, Rgb rgb = {255, 255, 255}, int brightness = 5,
                   int speed = 0, int direction = 0, bool colorful = false);
    void uploadPerKeyTable(const Table &table, int brightness = 5);
    void applyPerKey(const std::map<int, Rgb> &slots, int brightness = 5);
    Table readPerKeyTable();

private:
    Wired() = default;
    void handshake(uint8_t cmd, uint8_t sub = 0, uint8_t arg8 = 0, bool require = true);
    void sendPacket(const uint8_t *p, size_t n);
    void sendTable(const Table &table);
    std::string getRaw();
    std::string pick(const std::string &raw, uint8_t cmd);

    ::hid_device_ *h_ = nullptr;
    int offset_ = 1;                              // payload starts at byte 1 of the GET buffer
};

// --------------------------------------------------------------- 2.4 GHz dongle (FF60)
class Dongle {
public:
    static std::unique_ptr<Dongle> open();        // nullptr if no FF60:0061 interface
    ~Dongle();
    Dongle(const Dongle &) = delete;
    Dongle &operator=(const Dongle &) = delete;

    std::optional<int> battery();                 // percent from the ping pong
    void applyPerKey(const std::map<int, Rgb> &slots, int brightness = 5,
                     const std::map<int, Rgb> *previousSlots = nullptr,
                     int previousBrightness = -1);

private:
    Dongle() = default;
    std::string xfer(const std::string &frame, bool wantReply, int timeoutMs = 300);

    ::hid_device_ *h_ = nullptr;
};

}  // namespace g70
