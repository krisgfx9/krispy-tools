#pragma once
// The strict JSON reader of the updaters (GitHub release data, the Krispy Tools manifest): UTF-8 checked, no
// duplicate keys, depth and size limits. Header-only: update_core.cpp and the hub's manifest reader share it.
#include <map>
#include <string>
#include <vector>

namespace updates {
namespace json {
struct Json {
    enum Type { Null, Boolean, Number, String, Array, Object } type = Null;
    bool boolean = false;
    std::string text;
    std::vector<Json> array;
    std::map<std::string, Json> object;
    const Json* Get(const char* key, Type expected) const {
        auto it = object.find(key);
        return type == Object && it != object.end() && it->second.type == expected ? &it->second : nullptr;
    }
};

class Parser {
    const std::string& input;
    size_t pos = 0;
    void Space() { while (pos < input.size() && (input[pos] == ' ' || input[pos] == '\t' || input[pos] == '\r' || input[pos] == '\n')) ++pos; }
    bool Take(char c) { if (pos < input.size() && input[pos] == c) { ++pos; return true; } return false; }
    bool Hex4(unsigned& n) {
        n = 0;
        for (int i = 0; i < 4; ++i) {
            if (pos == input.size()) return false;
            char c = input[pos++];
            unsigned d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                         c >= 'A' && c <= 'F' ? c - 'A' + 10 : 16;
            if (d == 16) return false;
            n = n * 16 + d;
        }
        return true;
    }
    static void Utf8(std::string& out, unsigned n) {
        if (n < 0x80) out += (char)n;
        else if (n < 0x800) { out += (char)(0xC0 | (n >> 6)); out += (char)(0x80 | (n & 63)); }
        else if (n < 0x10000) { out += (char)(0xE0 | (n >> 12)); out += (char)(0x80 | ((n >> 6) & 63)); out += (char)(0x80 | (n & 63)); }
        else { out += (char)(0xF0 | (n >> 18)); out += (char)(0x80 | ((n >> 12) & 63)); out += (char)(0x80 | ((n >> 6) & 63)); out += (char)(0x80 | (n & 63)); }
    }
    bool String(std::string& out) {
        if (!Take('"')) return false;
        while (pos < input.size()) {
            unsigned char c = (unsigned char)input[pos++];
            if (c == '"') return true;
            if (c < 0x20) return false;
            if (c == '\\') {
                if (pos == input.size()) return false;
                char escape = input[pos++];
                switch (escape) {
                    case '"': case '\\': case '/': out += escape; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'n': out += '\n'; break;
                    case 'r': out += '\r'; break;
                    case 't': out += '\t'; break;
                    case 'u': {
                        unsigned n;
                        if (!Hex4(n)) return false;
                        if (n >= 0xD800 && n <= 0xDBFF) {
                            unsigned low;
                            if (!Take('\\') || !Take('u') || !Hex4(low) || low < 0xDC00 || low > 0xDFFF) return false;
                            n = 0x10000 + ((n - 0xD800) << 10) + low - 0xDC00;
                        } else if (n >= 0xDC00 && n <= 0xDFFF) return false;
                        Utf8(out, n);
                        break;
                    }
                    default: return false;
                }
            } else if (c < 0x80) out += (char)c;
            else {
                unsigned count = c >= 0xC2 && c <= 0xDF ? 1 : c >= 0xE0 && c <= 0xEF ? 2 : c >= 0xF0 && c <= 0xF4 ? 3 : 0;
                if (!count || input.size() - pos < count) return false;
                unsigned n = c & (0x7F >> count);
                for (unsigned i = 0; i < count; ++i) {
                    unsigned char next = (unsigned char)input[pos++];
                    if ((next & 0xC0) != 0x80) return false;
                    n = (n << 6) | (next & 63);
                }
                if (n > 0x10FFFF || (n >= 0xD800 && n <= 0xDFFF) ||
                    n < (count == 1 ? 0x80U : count == 2 ? 0x800U : 0x10000U)) return false;
                Utf8(out, n);
            }
        }
        return false;
    }
    bool Value(Json& out, unsigned depth) {
        if (depth > 32) return false;
        Space();
        if (pos == input.size()) return false;
        if (Take('{')) {
            out.type = Json::Object;
            Space();
            if (Take('}')) return true;
            do {
                Space();
                std::string key;
                if (!String(key)) return false;
                Space();
                if (!Take(':') || out.object.count(key)) return false;
                if (!Value(out.object[key], depth + 1)) return false;
                Space();
                if (Take('}')) return true;
            } while (Take(','));
            return false;
        }
        if (Take('[')) {
            out.type = Json::Array;
            Space();
            if (Take(']')) return true;
            do {
                out.array.emplace_back();
                if (!Value(out.array.back(), depth + 1)) return false;
                Space();
                if (Take(']')) return true;
            } while (Take(','));
            return false;
        }
        if (input[pos] == '"') { out.type = Json::String; return String(out.text); }
        for (const char* literal : { "true", "false", "null" }) {
            size_t n = std::char_traits<char>::length(literal);
            if (input.compare(pos, n, literal) == 0) {
                out.type = literal[0] == 'n' ? Json::Null : Json::Boolean;
                out.boolean = literal[0] == 't';
                pos += n;
                return true;
            }
        }
        size_t start = pos;
        Take('-');
        if (!Take('0')) {
            if (pos == input.size() || input[pos] < '1' || input[pos] > '9') return false;
            while (pos < input.size() && input[pos] >= '0' && input[pos] <= '9') ++pos;
        }
        if (Take('.')) {
            size_t digits = pos;
            while (pos < input.size() && input[pos] >= '0' && input[pos] <= '9') ++pos;
            if (pos == digits) return false;
        }
        if (Take('e') || Take('E')) {
            if (!Take('+')) Take('-');
            size_t digits = pos;
            while (pos < input.size() && input[pos] >= '0' && input[pos] <= '9') ++pos;
            if (pos == digits) return false;
        }
        out.type = Json::Number;
        out.text = input.substr(start, pos - start);
        return true;
    }
public:
    explicit Parser(const std::string& text) : input(text) {}
    bool Parse(Json& out) { if (input.size() > 1024 * 1024 || !Value(out, 0)) return false; Space(); return pos == input.size(); }
};

}  // namespace json
}  // namespace updates
