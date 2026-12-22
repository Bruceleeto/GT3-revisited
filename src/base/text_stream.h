#pragma once

// Plain text reading and writing in the way std::istringstream and std::ostringstream do it for the few things the
// saves use (whitespace-separated words and numbers, lines, %g numbers): without iostreams, whose locales are most of
// libstdc++ on the Dreamcast.

#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>

namespace gt3r {

// Skips whitespace, as std::ws: in >> text_ws.
struct TextWs {};
inline constexpr TextWs text_ws{};

class TextIn {
public:
    explicit TextIn(std::string text) : s_(std::move(text)) {}
    explicit operator bool() const { return !fail_; }
    bool eof() const { return eof_; }

    TextIn& operator>>(TextWs) {
        skip();
        return *this;
    }
    TextIn& operator>>(std::string& out) {
        const std::string_view w = word();
        if (!fail_) out.assign(w);
        return *this;
    }
    template <class T>
        requires(std::is_arithmetic_v<T>)
    TextIn& operator>>(T& out) {
        if constexpr (std::is_same_v<T, char> || std::is_same_v<T, signed char> || std::is_same_v<T, unsigned char>) {
            skip(); // (a character, as a stream reads one)
            if (fail_ || p_ >= s_.size()) return failed();
            out = T(s_[p_++]);
            return *this;
        } else {
            const std::string_view w = word();
            if (fail_) return *this;
            const std::string t(w);
            char* end = nullptr;
            errno = 0;
            if constexpr (std::is_same_v<T, bool>) {
                const long v = std::strtol(t.c_str(), &end, 10);
                if (*end || (v != 0 && v != 1)) return failed();
                out = v != 0;
            } else if constexpr (std::is_floating_point_v<T>) {
                const double v = std::strtod(t.c_str(), &end);
                if (*end || end == t.c_str()) return failed();
                out = T(v);
            } else if constexpr (std::is_signed_v<T>) {
                const long long v = std::strtoll(t.c_str(), &end, 10);
                if (*end || end == t.c_str() || errno == ERANGE || v < std::numeric_limits<T>::min() ||
                    v > std::numeric_limits<T>::max())
                    return failed();
                out = T(v);
            } else {
                const unsigned long long v = std::strtoull(t.c_str(), &end, 10);
                if (*end || end == t.c_str() || errno == ERANGE) return failed();
                if (t[0] != '-' && v > std::numeric_limits<T>::max()) return failed();
                out = T(v);
            }
            return *this;
        }
    }
    // A line without its '\n', as std::getline; false at the end.
    friend TextIn& getline(TextIn& in, std::string& line) {
        if (in.fail_) return in;
        if (in.p_ >= in.s_.size()) {
            in.eof_ = true;
            return in.failed();
        }
        const size_t nl = in.s_.find('\n', in.p_);
        if (nl == std::string::npos) {
            line.assign(in.s_, in.p_);
            in.p_ = in.s_.size();
            in.eof_ = true;
        } else {
            line.assign(in.s_, in.p_, nl - in.p_);
            in.p_ = nl + 1;
        }
        return in;
    }

private:
    static bool space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }
    void skip() {
        while (p_ < s_.size() && space(s_[p_])) ++p_;
        if (p_ >= s_.size()) eof_ = true;
    }
    std::string_view word() {
        skip();
        if (fail_ || p_ >= s_.size()) {
            failed();
            return {};
        }
        const size_t b = p_;
        while (p_ < s_.size() && !space(s_[p_])) ++p_;
        if (p_ >= s_.size()) eof_ = true;
        return std::string_view(s_).substr(b, p_ - b);
    }
    TextIn& failed() {
        fail_ = true;
        return *this;
    }
    std::string s_;
    size_t p_ = 0;
    bool fail_ = false, eof_ = false;
};

class TextOut {
public:
    void precision(int p) { precision_ = p; }
    const std::string& str() const { return s_; }

    TextOut& operator<<(std::string_view v) {
        s_ += v;
        return *this;
    }
    TextOut& operator<<(const char* v) {
        s_ += v;
        return *this;
    }
    TextOut& operator<<(const std::string& v) {
        s_ += v;
        return *this;
    }
    template <class T>
        requires(std::is_arithmetic_v<T>)
    TextOut& operator<<(T v) {
        if constexpr (std::is_same_v<T, char> || std::is_same_v<T, signed char> || std::is_same_v<T, unsigned char>) {
            s_ += char(v);
        } else if constexpr (std::is_same_v<T, bool>) {
            s_ += v ? '1' : '0';
        } else if constexpr (std::is_floating_point_v<T>) {
            char b[64];
            const int n = std::snprintf(b, sizeof b, "%.*g", precision_, double(v));
            s_.append(b, size_t(n));
        } else {
            char b[24];
            const auto r = std::to_chars(b, b + sizeof b, v);
            s_.append(b, r.ptr);
        }
        return *this;
    }

private:
    std::string s_;
    int precision_ = 6;
};

} // namespace gt3r
