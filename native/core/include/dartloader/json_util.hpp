#pragma once

#include <cstdint>
#include <cstdio>
#include <sstream>
#include <string>

namespace dartloader {

class JsonWriter {
public:
    void begin_object() {
        comma_if_needed();
        out_ << '{';
        stack_.push_back(Frame{false, false});
    }

    void end_object() {
        out_ << '}';
        if (!stack_.empty()) stack_.pop_back();
    }

    void begin_array() {
        comma_if_needed();
        out_ << '[';
        stack_.push_back(Frame{true, false});
    }

    void end_array() {
        out_ << ']';
        if (!stack_.empty()) stack_.pop_back();
    }

    void key(const std::string& k) {
        comma_if_needed();
        write_escaped(k);
        out_ << ':';
        expect_value_ = true;
    }

    void value(const std::string& s) {
        comma_if_needed();
        write_escaped(s);
    }

    void value(const char* s) {
        comma_if_needed();
        write_escaped(s ? s : "");
    }

    void value(bool b) {
        comma_if_needed();
        out_ << (b ? "true" : "false");
    }

    void value(int32_t v) { comma_if_needed(); out_ << v; }
    void value(uint32_t v) { comma_if_needed(); out_ << v; }
    void value(int64_t v) { comma_if_needed(); out_ << v; }
    void value(uint64_t v) { comma_if_needed(); out_ << v; }
    void value(double v) {
        comma_if_needed();
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.4f", v);
        out_ << buf;
    }

    void null_value() {
        comma_if_needed();
        out_ << "null";
    }

    template <typename T>
    void kv(const std::string& k, const T& v) {
        key(k);
        value(v);
    }

    std::string str() const { return out_.str(); }

private:
    struct Frame {
        bool is_array;
        bool has_items;
    };

    void comma_if_needed() {
        if (expect_value_) {
            expect_value_ = false;
            return;
        }
        if (!stack_.empty()) {
            if (stack_.back().has_items) {
                out_ << ',';
            }
            stack_.back().has_items = true;
        }
    }

    void write_escaped(const std::string& s) {
        out_ << '"';
        for (unsigned char c : s) {
            switch (c) {
                case '"':  out_ << "\\\""; break;
                case '\\': out_ << "\\\\"; break;
                case '\b': out_ << "\\b";  break;
                case '\f': out_ << "\\f";  break;
                case '\n': out_ << "\\n";  break;
                case '\r': out_ << "\\r";  break;
                case '\t': out_ << "\\t";  break;
                default:
                    if (c < 0x20) {
                        char buf[8];
                        std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                        out_ << buf;
                    } else {
                        out_ << static_cast<char>(c);
                    }
                    break;
            }
        }
        out_ << '"';
    }

    std::ostringstream out_;
    bool expect_value_ = false;
    struct Vec {
        Frame data[64];
        int len = 0;
        bool empty() const { return len == 0; }
        Frame& back() { return data[len - 1]; }
        void push_back(Frame f) { if (len < 64) data[len++] = f; }
        void pop_back() { if (len > 0) --len; }
    } stack_;
};

} // namespace dartloader
