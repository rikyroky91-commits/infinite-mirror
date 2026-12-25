// Infinite Mirror - the settings file of Switch Frame Tap ("key = value" lines, # comments): reading a value and
// changing one without touching anything else. The console takes the first line with a key.
#pragma once
#include <cmath>
#include <string>

namespace nxcfg {

inline std::string Strip(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

// where the first line with this key is: [begin, end) without its line break; false = there is none
inline bool Find(const std::string &ini, const std::string &key, size_t &begin, size_t &end) {
    for (begin = 0; begin < ini.size(); begin = end + 1) {
        end = ini.find('\n', begin);
        if (end == std::string::npos) end = ini.size();
        std::string line = Strip(ini.substr(begin, end - begin));
        size_t eq = line.find('=');
        if (eq != std::string::npos && line[0] != '#' && line[0] != ';' && line[0] != '[' && Strip(line.substr(0, eq)) == key) {
            if (end > begin && ini[end - 1] == '\r') end--;
            return true;
        }
    }
    return false;
}

inline std::string Get(const std::string &ini, const std::string &key) {
    size_t a, b;
    if (!Find(ini, key, a, b)) return "";
    return Strip(ini.substr(ini.find('=', a) + 1, b - ini.find('=', a) - 1));
}

inline std::string Set(std::string ini, const std::string &key, const std::string &value) {
    size_t a, b;
    if (Find(ini, key, a, b)) return ini.replace(a, b - a, key + " = " + value);
    const char *eol = ini.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    if (!ini.empty() && ini.back() != '\n') ini += eol;
    return ini + key + " = " + value + eol;
}

// the quantiser the console starts from; 10 (finest) to 40, 20 when nothing is set
inline int Qp(const std::string &ini) {
    std::string qp = Get(ini, "qp"), quality = Get(ini, "quality");
    if (!qp.empty() && qp.size() <= 2 && qp.find_first_not_of("0123456789") == std::string::npos) {
        int n = std::stoi(qp);
        if (n >= 10 && n <= 40) return n;
    }
    return quality == "medium" ? 24 : quality == "low" ? 28 : 20;
}

// what a fast game needs, in Mbit/s: about 80 at 1080p60 with quantiser 20 (measured by the module's author), half of
// that at 720p; 6 steps of the quantiser halve or double it
inline double Mbps(int qp, bool full_hd) { return (full_hd ? 80.0 : 40.0) * std::pow(2.0, (20 - qp) / 6.0); }

}  // namespace nxcfg
