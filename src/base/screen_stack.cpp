#include "base/screen_stack.h"

#if (defined(__GNUC__) || defined(__clang__)) && !defined(_arch_dreamcast)
#include <cxxabi.h>
#endif
#include <cstdlib>

namespace gt3r {

std::string class_name(const std::type_info& t) {
    std::string name = t.name();
#if defined(_arch_dreamcast)
    // (no demangler in the program: the mangled name's last name, "N4gt3r12_GLOBAL__N_19HubScreenE" -> HubScreen)
    {
        const char* p = name.c_str();
        if (*p == 'N') ++p;
        std::string last;
        while (*p >= '0' && *p <= '9') {
            char* end = nullptr;
            const unsigned long n = std::strtoul(p, &end, 10);
            if (std::char_traits<char>::length(end) < n) break;
            last.assign(end, n);
            p = end + n;
        }
        if (!last.empty()) return last;
    }
#elif defined(__GNUC__) || defined(__clang__)
    int status = 0;
    if (char* d = abi::__cxa_demangle(t.name(), nullptr, nullptr, &status)) {
        if (status == 0) name = d;
        std::free(d);
    }
#endif
    // MSVC: "class gt3r::`anonymous namespace'::HubScreen".
    for (const char* prefix : {"class ", "struct "})
        if (name.rfind(prefix, 0) == 0) name.erase(0, std::char_traits<char>::length(prefix));
    // The last "::" outside a template's arguments.
    const size_t args = name.find('<');
    const size_t sep = name.rfind("::", args == std::string::npos ? std::string::npos : args);
    if (sep != std::string::npos) name.erase(0, sep + 2);
    return name;
}

namespace screen_stack_detail {

namespace {

std::string joined(const std::vector<std::string>& names) {
    std::string s;
    for (const std::string& n : names) s += (s.empty() ? "" : ", ") + n;
    return s;
}

} // namespace

void record(FlightRecorder& to, const std::vector<std::string>& popped, const std::vector<std::string>& pushed,
            const std::string* top, size_t depth) {
    if (!popped.empty() && !pushed.empty())
        to.record("screen", "replace %s -> %s [%zu]", joined(popped).c_str(), joined(pushed).c_str(), depth);
    else if (!pushed.empty())
        to.record("screen", "push %s [%zu]", joined(pushed).c_str(), depth);
    else if (top)
        to.record("screen", "pop %s -> %s [%zu]", joined(popped).c_str(), top->c_str(), depth);
    else
        to.record("screen", "pop %s [%zu]", joined(popped).c_str(), depth);
}

} // namespace screen_stack_detail

} // namespace gt3r
