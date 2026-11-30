// SPDX-License-Identifier: BSD-2-Clause
// Minimal streaming JSON writer (no dependencies). Handles commas and string
// escaping; numbers are written with enough precision for the dashboard.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace ma {

class JsonWriter {
public:
    JsonWriter &begin_object() { return open('{'); }
    JsonWriter &end_object() { return close('}'); }
    JsonWriter &begin_array() { return open('['); }
    JsonWriter &end_array() { return close(']'); }

    JsonWriter &key(std::string_view k) {
        comma();
        string_raw(k);
        out_ += ':';
        after_key_ = true;
        return *this;
    }
    JsonWriter &value(std::string_view s) {
        comma();
        string_raw(s);
        return *this;
    }
    JsonWriter &value(const char *s) { return value(std::string_view(s)); }
    JsonWriter &value(const std::string &s) { return value(std::string_view(s)); }
    JsonWriter &value(bool b) {
        comma();
        out_ += b ? "true" : "false";
        return *this;
    }
    JsonWriter &value(int v) { return value(int64_t(v)); }
    JsonWriter &value(int64_t v) {
        comma();
        out_ += std::to_string(v);
        return *this;
    }
    JsonWriter &value(double v, int decimals = 4) {
        comma();
        if (!std::isfinite(v)) {
            out_ += "null";
        } else {
            char b[48];
            snprintf(b, sizeof b, "%.*f", decimals, v);
            // Trim trailing zeros for compactness.
            std::string s = b;
            if (s.find('.') != std::string::npos) {
                while (s.back() == '0')
                    s.pop_back();
                if (s.back() == '.')
                    s.pop_back();
            }
            out_ += s;
        }
        return *this;
    }
    JsonWriter &null() {
        comma();
        out_ += "null";
        return *this;
    }
    template <typename T> JsonWriter &kv(std::string_view k, const T &v) { return key(k).value(v); }
    JsonWriter &kv(std::string_view k, double v, int decimals) { return key(k).value(v, decimals); }

    const std::string &str() const { return out_; }
    std::string take() { return std::move(out_); }

private:
    JsonWriter &open(char c) {
        comma();
        out_ += c;
        first_.push_back(true);
        return *this;
    }
    JsonWriter &close(char c) {
        out_ += c;
        first_.pop_back();
        return *this;
    }
    void comma() {
        if (after_key_) {
            after_key_ = false;
            return;
        }
        if (!first_.empty()) {
            if (!first_.back())
                out_ += ',';
            first_.back() = false;
        }
    }
    void string_raw(std::string_view s) {
        out_ += '"';
        for (unsigned char c : s) {
            switch (c) {
            case '"': out_ += "\\\""; break;
            case '\\': out_ += "\\\\"; break;
            case '\n': out_ += "\\n"; break;
            case '\r': out_ += "\\r"; break;
            case '\t': out_ += "\\t"; break;
            default:
                if (c < 0x20) {
                    char b[8];
                    snprintf(b, sizeof b, "\\u%04x", c);
                    out_ += b;
                } else {
                    out_ += char(c);  // UTF-8 passes through
                }
            }
        }
        out_ += '"';
    }

    std::string out_;
    std::vector<bool> first_;
    bool after_key_ = false;
};

} // namespace ma
