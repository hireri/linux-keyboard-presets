// Minimal, zero-dependency C++17 JSON + stdio JSON-RPC helper for
// out-of-process Linux Keyboards driver binaries (protocolVersion 1).
#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace lk_rpc {

constexpr int kProtocolVersion = 1;

// --------------------------------------------------------------------------- Tiny JSON value
struct Json {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool b = false;
    double num = 0.0;
    std::string str;
    std::vector<Json> arr;
    std::map<std::string, Json> obj;

    Json() = default;
    Json(std::nullptr_t) : type(Type::Null) {}
    Json(bool v) : type(Type::Bool), b(v) {}
    Json(int v) : type(Type::Number), num(double(v)) {}
    Json(uint16_t v) : type(Type::Number), num(double(v)) {}
    Json(uint8_t v) : type(Type::Number), num(double(v)) {}
    Json(double v) : type(Type::Number), num(v) {}
    Json(const char *s) : type(Type::String), str(s ? s : "") {}
    Json(std::string s) : type(Type::String), str(std::move(s)) {}

    static Json array() { Json j; j.type = Type::Array; return j; }
    static Json object() { Json j; j.type = Type::Object; return j; }

    bool isNull() const { return type == Type::Null; }
    bool isBool() const { return type == Type::Bool; }
    bool isNumber() const { return type == Type::Number; }
    bool isString() const { return type == Type::String; }
    bool isArray() const { return type == Type::Array; }
    bool isObject() const { return type == Type::Object; }

    bool asBool(bool def = false) const { return isBool() ? b : def; }
    int asInt(int def = 0) const { return isNumber() ? int(std::llround(num)) : def; }
    double asDouble(double def = 0.0) const { return isNumber() ? num : def; }
    std::string asString(const std::string &def = {}) const { return isString() ? str : def; }

    const Json &get(const std::string &k) const {
        static const Json kNull;
        if (!isObject()) return kNull;
        auto it = obj.find(k);
        return it == obj.end() ? kNull : it->second;
    }
    Json &operator[](const std::string &k) {
        if (type != Type::Object) type = Type::Object;
        return obj[k];
    }
    void push(Json v) {
        if (type != Type::Array) type = Type::Array;
        arr.push_back(std::move(v));
    }

    static void escapeString(std::ostringstream &os, const std::string &s) {
        os << '"';
        for (unsigned char c : s) {
            switch (c) {
            case '"':  os << "\\\""; break;
            case '\\': os << "\\\\"; break;
            case '\b': os << "\\b"; break;
            case '\f': os << "\\f"; break;
            case '\n': os << "\\n"; break;
            case '\r': os << "\\r"; break;
            case '\t': os << "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    os << buf;
                } else {
                    os << char(c);
                }
            }
        }
        os << '"';
    }

    void dumpTo(std::ostringstream &os) const {
        switch (type) {
        case Type::Null: os << "null"; break;
        case Type::Bool: os << (b ? "true" : "false"); break;
        case Type::Number:
            if (std::isfinite(num) && std::floor(num) == num && std::abs(num) < 1e15) {
                os << static_cast<long long>(num);
            } else if (std::isfinite(num)) {
                os << std::setprecision(10) << num;
            } else {
                os << "0";
            }
            break;
        case Type::String: escapeString(os, str); break;
        case Type::Array:
            os << '[';
            for (size_t i = 0; i < arr.size(); ++i) {
                if (i) os << ',';
                arr[i].dumpTo(os);
            }
            os << ']';
            break;
        case Type::Object: {
            os << '{';
            bool first = true;
            for (const auto &kv : obj) {
                if (!first) os << ',';
                first = false;
                escapeString(os, kv.first);
                os << ':';
                kv.second.dumpTo(os);
            }
            os << '}';
            break;
        }
        }
    }

    std::string dump() const {
        std::ostringstream os;
        dumpTo(os);
        return os.str();
    }
};

class Parser {
public:
    explicit Parser(const std::string &src) : s_(src) {}
    bool parse(Json &out) {
        skipWs();
        if (!parseValue(out)) return false;
        skipWs();
        return pos_ == s_.size();
    }

private:
    void skipWs() {
        while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }
    bool parseValue(Json &out) {
        skipWs();
        if (pos_ >= s_.size()) return false;
        char c = s_[pos_];
        if (c == '{') return parseObject(out);
        if (c == '[') return parseArray(out);
        if (c == '"') { out.type = Json::Type::String; return parseString(out.str); }
        if (c == 't' && s_.compare(pos_, 4, "true") == 0) { pos_ += 4; out = Json(true); return true; }
        if (c == 'f' && s_.compare(pos_, 5, "false") == 0) { pos_ += 5; out = Json(false); return true; }
        if (c == 'n' && s_.compare(pos_, 4, "null") == 0) { pos_ += 4; out = Json(nullptr); return true; }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) return parseNumber(out);
        return false;
    }
    static void appendUtf8(std::string &out, unsigned cp) {
        if (cp < 0x80) {
            out.push_back(char(cp));
        } else if (cp < 0x800) {
            out.push_back(char(0xC0 | (cp >> 6)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(char(0xE0 | (cp >> 12)));
            out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        }
    }
    bool parseString(std::string &out) {
        if (pos_ >= s_.size() || s_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            char c = s_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= s_.size()) return false;
                char e = s_[pos_++];
                switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (pos_ + 4 > s_.size()) return false;
                    for (size_t i = 0; i < 4; ++i) {
                        if (!std::isxdigit(static_cast<unsigned char>(s_[pos_ + i]))) return false;
                    }
                    unsigned cp = std::strtoul(s_.substr(pos_, 4).c_str(), nullptr, 16);
                    pos_ += 4;
                    appendUtf8(out, cp);
                    break;
                }
                default: return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }
    bool parseNumber(Json &out) {
        const char *start = s_.c_str() + pos_;
        char *end = nullptr;
        double v = std::strtod(start, &end);
        if (end == start) return false;
        pos_ = size_t(end - s_.c_str());
        out = Json(v);
        return true;
    }
    bool parseArray(Json &out) {
        ++pos_;
        out = Json::array();
        skipWs();
        if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
        while (pos_ < s_.size()) {
            Json elem;
            if (!parseValue(elem)) return false;
            out.push(std::move(elem));
            skipWs();
            if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
            if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
            return false;
        }
        return false;
    }
    bool parseObject(Json &out) {
        ++pos_;
        out = Json::object();
        skipWs();
        if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
        while (pos_ < s_.size()) {
            skipWs();
            std::string key;
            if (!parseString(key)) return false;
            skipWs();
            if (pos_ >= s_.size() || s_[pos_] != ':') return false;
            ++pos_;
            Json val;
            if (!parseValue(val)) return false;
            out.obj[std::move(key)] = std::move(val);
            skipWs();
            if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
            if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
            return false;
        }
        return false;
    }

    const std::string &s_;
    size_t pos_ = 0;
};

inline Json okResult() {
    Json result = Json::object();
    result["ok"] = true;
    return result;
}

inline bool parseJson(const std::string &text, Json &out) {
    return Parser(text).parse(out);
}

inline bool parseJsonFile(const std::filesystem::path &path, Json &out) {
    std::ifstream f(path);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    return parseJson(ss.str(), out);
}

inline uint16_t parseHex16(const Json &val, uint16_t fallback = 0) {
    if (val.isNumber()) return uint16_t(val.asInt(fallback));
    if (!val.isString()) return fallback;
    std::string s = val.asString();
    if (s.empty()) return fallback;
    char *end = nullptr;
    unsigned long v = std::strtoul(s.c_str(), &end, 16);
    return (end != s.c_str()) ? uint16_t(v) : fallback;
}

// --------------------------------------------------------------------------- Preset data
struct KeySpec {
    std::string label;
    int slot = 0;
    int row = 0;
    int col = 0;
    double x = 0.0, y = 0.0, w = 1.0, h = 1.0;
    int hwPos = 0;
};

struct BoardPreset {
    std::string id;
    std::string name;
    std::string backend;
    uint16_t vid = 0, pid = 0;
    uint16_t usagePage = 0, usage = 0;
    uint8_t reportId = 0;
    int reportLength = 64;
    Json capsObj;
    std::vector<KeySpec> layout;
};

inline bool loadLayoutJson(const std::filesystem::path &path, std::vector<KeySpec> &out) {
    Json root;
    if (!parseJsonFile(path, root)) return false;
    const Json &keys = root.get("keys");
    if (!keys.isArray() || keys.arr.empty()) return false;
    out.clear();
    out.reserve(keys.arr.size());
    int seq = 1;
    for (const Json &k : keys.arr) {
        KeySpec ks;
        ks.label = k.get("label").asString();
        ks.slot = k.get("slot").asInt(seq);
        ks.row = k.get("row").asInt(0);
        ks.col = k.get("col").asInt(0);
        ks.hwPos = k.get("pos").asInt(seq);
        ks.x = k.get("x").asDouble(0.0);
        ks.y = k.get("y").asDouble(0.0);
        ks.w = k.get("w").asDouble(1.0);
        ks.h = k.get("h").asDouble(1.0);
        out.push_back(std::move(ks));
        ++seq;
    }
    return !out.empty();
}

inline bool loadPresetDir(const std::filesystem::path &dir, BoardPreset &out) {
    Json root;
    if (!parseJsonFile(dir / "manifest.json", root) || !root.isObject()) return false;
    BoardPreset preset;
    preset.id = root.get("id").asString();
    std::transform(preset.id.begin(), preset.id.end(), preset.id.begin(),
                   [](unsigned char c) { return char(std::tolower(c)); });
    preset.name = root.get("name").asString();
    preset.backend = root.get("backend").asString();
    preset.vid = parseHex16(root.get("vendorId"));
    preset.pid = parseHex16(root.get("productId"));
    if (preset.id.empty() || preset.backend.empty()) return false;
    const Json &hid = root.get("hid");
    if (hid.isObject()) {
        preset.usagePage = parseHex16(hid.get("usagePage"));
        preset.usage = parseHex16(hid.get("usage"));
        preset.reportId = uint8_t(hid.get("reportId").asInt(0));
        preset.reportLength = hid.get("reportLength").asInt(64);
    }
    const Json &capabilities = root.get("capabilities");
    if (capabilities.isObject()) {
        preset.capsObj = capabilities;
    }
    loadLayoutJson(dir / "layout.json", preset.layout);
    out = std::move(preset);
    return true;
}

inline Json serializeLayout(const std::vector<KeySpec> &layout) {
    Json arr = Json::array();
    for (const auto &k : layout) {
        Json o = Json::object();
        o["label"] = k.label;
        o["slot"] = k.slot;
        o["row"] = k.row;
        o["col"] = k.col;
        o["x"] = k.x;
        o["y"] = k.y;
        o["w"] = k.w;
        o["h"] = k.h;
        o["hwPos"] = k.hwPos;
        arr.push(std::move(o));
    }
    return arr;
}

// --------------------------------------------------------------------------- Stdio JSON-RPC loop
using Handler = std::function<Json(const std::string &method, const Json &params, bool &shouldExit)>;

inline int runServer(const std::string &backendName, const Handler &handler) {
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);

    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        Json req;
        if (!parseJson(line, req) || !req.isObject()) {
            Json resp = Json::object();
            resp["id"] = 0;
            resp["error"] = "Invalid JSON request";
            std::cout << resp.dump() << '\n' << std::flush;
            continue;
        }
        const int id = req.get("id").asInt(0);
        const std::string method = req.get("method").asString();
        const Json &params = req.get("params");

        Json resp = Json::object();
        resp["id"] = id;
        bool shouldExit = false;

        try {
            if (method == "hello") {
                Json r = Json::object();
                r["protocolVersion"] = kProtocolVersion;
                r["backend"] = backendName;
                resp["result"] = std::move(r);
            } else if (method == "shutdown") {
                resp["result"] = okResult();
                shouldExit = true;
            } else {
                resp["result"] = handler(method, params, shouldExit);
            }
        } catch (const std::exception &e) {
            resp["error"] = std::string(e.what());
        } catch (...) {
            resp["error"] = "Unknown driver error";
        }

        std::cout << resp.dump() << '\n' << std::flush;
        if (shouldExit) break;
    }
    return 0;
}

}  // namespace lk_rpc
