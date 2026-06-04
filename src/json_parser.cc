#include "json_parser.h"
#include <cctype>
#include <memory>
#include <sstream>

namespace pv {

namespace {

class Parser {
public:
    explicit Parser(std::string_view input)
        : src_(input), pos_(0) {}

    JsonValue parse() {
        skip_ws();
        JsonValue v = parse_value();
        skip_ws();
        if (!at_end())
            error("trailing content after JSON value");
        return v;
    }

private:
    std::string_view src_;
    size_t           pos_;

    // ---- token helpers -------------------------------------------------

    bool at_end() const { return pos_ >= src_.size(); }

    char peek() const {
        return at_end() ? '\0' : src_[pos_];
    }

    char advance() {
        if (at_end()) error("unexpected end of input");
        return src_[pos_++];
    }

    void skip_ws() {
        while (!at_end() && std::isspace(static_cast<unsigned char>(src_[pos_])))
            ++pos_;
    }

    void expect(char c) {
        skip_ws();
        if (at_end() || src_[pos_] != c)
            error(std::string("expected '") + c + "'");
        ++pos_;
    }

    [[noreturn]] void error(const std::string& msg) const {
        throw JsonParseError(msg, pos_);
    }

    // ---- value dispatch -----------------------------------------------

    JsonValue parse_value() {
        skip_ws();
        if (at_end()) error("unexpected end of input");
        char c = peek();
        switch (c) {
            case '{': return parse_object();
            case '[': return parse_array();
            case '"': return JsonValue(std::string{parse_string()});
            case 't': return parse_literal_true();
            case 'f': return parse_literal_false();
            case 'n': return parse_literal_null();
            default:
                if (c == '-' || std::isdigit(static_cast<unsigned char>(c)))
                    return parse_number();
                error(std::string("unexpected character '") + c + "'");
        }
    }

    // ---- object -----------------------------------------------------------
    // Returns JsonValue(ObjPtr) — unordered_map instantiated here,
    // where JsonValue is already a complete type (defined in json_value.h
    // before JsonObject).

    JsonValue parse_object() {
        expect('{');
        auto obj = std::make_unique<JsonObject>();
        skip_ws();
        if (peek() == '}') { advance(); return JsonValue(std::move(obj)); }

        for (;;) {
            skip_ws();
            if (peek() != '"') error("object key must be a string");
            std::string key = parse_string();
            expect(':');
            obj->emplace(std::move(key), parse_value());
            skip_ws();
            char ch = peek();
            if (ch == '}') { advance(); break; }
            if (ch == ',') { advance(); continue; }
            error("expected ',' or '}' in object");
        }
        return JsonValue(std::move(obj));
    }

    // ---- array ------------------------------------------------------------

    JsonValue parse_array() {
        expect('[');
        auto arr = std::make_unique<JsonArray>();
        skip_ws();
        if (peek() == ']') { advance(); return JsonValue(std::move(arr)); }

        for (;;) {
            arr->push_back(parse_value());
            skip_ws();
            char ch = peek();
            if (ch == ']') { advance(); break; }
            if (ch == ',') { advance(); continue; }
            error("expected ',' or ']' in array");
        }
        return JsonValue(std::move(arr));
    }

    // ---- string -----------------------------------------------------------

    std::string parse_string() {
        expect('"');
        std::string s;
        s.reserve(32);
        while (true) {
            if (at_end()) error("unterminated string");
            char c = src_[pos_++];
            if (c == '"') break;
            if (c != '\\') { s += c; continue; }
            // escape
            if (at_end()) error("unterminated escape");
            char esc = src_[pos_++];
            switch (esc) {
                case '"':  s += '"';  break;
                case '\\': s += '\\'; break;
                case '/':  s += '/';  break;
                case 'b':  s += '\b'; break;
                case 'f':  s += '\f'; break;
                case 'n':  s += '\n'; break;
                case 'r':  s += '\r'; break;
                case 't':  s += '\t'; break;
                case 'u': {
                    if (pos_ + 4 > src_.size()) error("\\u needs 4 hex digits");
                    uint32_t cp = 0;
                    for (int i = 0; i < 4; ++i) {
                        char h = src_[pos_++];
                        cp <<= 4;
                        if      (h >= '0' && h <= '9') cp |= static_cast<uint32_t>(h - '0');
                        else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(h - 'A' + 10);
                        else error("invalid hex digit in \\u escape");
                    }
                    // Encode as UTF-8
                    if (cp < 0x80) {
                        s += static_cast<char>(cp);
                    } else if (cp < 0x800) {
                        s += static_cast<char>(0xC0 | (cp >> 6));
                        s += static_cast<char>(0x80 | (cp & 0x3F));
                    } else {
                        s += static_cast<char>(0xE0 | (cp >> 12));
                        s += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                        s += static_cast<char>(0x80 | (cp & 0x3F));
                    }
                    break;
                }
                default:
                    error(std::string("unknown escape \\") + esc);
            }
        }
        return s;
    }

    // ---- number -----------------------------------------------------------

    JsonValue parse_number() {
        size_t start = pos_;
        if (peek() == '-') ++pos_;
        if (at_end() || !std::isdigit(static_cast<unsigned char>(peek())))
            error("invalid number");
        while (!at_end() && std::isdigit(static_cast<unsigned char>(src_[pos_])))
            ++pos_;
        if (!at_end() && peek() == '.') {
            ++pos_;
            if (at_end() || !std::isdigit(static_cast<unsigned char>(peek())))
                error("digit expected after decimal point");
            while (!at_end() && std::isdigit(static_cast<unsigned char>(src_[pos_])))
                ++pos_;
        }
        if (!at_end() && (peek() == 'e' || peek() == 'E')) {
            ++pos_;
            if (!at_end() && (peek() == '+' || peek() == '-')) ++pos_;
            if (at_end() || !std::isdigit(static_cast<unsigned char>(peek())))
                error("digit expected in exponent");
            while (!at_end() && std::isdigit(static_cast<unsigned char>(src_[pos_])))
                ++pos_;
        }
        std::string num_str(src_.substr(start, pos_ - start));
        try {
            double d = std::stod(num_str);
            return JsonValue(d);
        } catch (...) {
            error("malformed number: " + num_str);
        }
    }

    // ---- literals ---------------------------------------------------------

    JsonValue parse_literal_true() {
        if (src_.substr(pos_, 4) != "true") error("expected 'true'");
        pos_ += 4;
        return JsonValue(true);
    }

    JsonValue parse_literal_false() {
        if (src_.substr(pos_, 5) != "false") error("expected 'false'");
        pos_ += 5;
        return JsonValue(false);
    }

    JsonValue parse_literal_null() {
        if (src_.substr(pos_, 4) != "null") error("expected 'null'");
        pos_ += 4;
        return JsonValue();  // default = Null (monostate)
    }
};

} // anonymous namespace

JsonValue parse_json(std::string_view input) {
    Parser p(input);
    return p.parse();
}


} // namespace pv
