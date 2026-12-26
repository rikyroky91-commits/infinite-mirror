// Infinite Mirror - the settings file of Switch Frame Tap ("key = value" lines, # comments): reading a value and
// changing one without touching anything else. The console takes the first line with a key.
#pragma once
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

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

// the quantiser it codes with now, coarser than the one above while the network does not keep up; 0 = its log does not say
inline int QpNow(const std::vector<std::string> &log) {
    int n = 0;
    for (auto &l : log) {
        size_t at = l.find("network rate control - QP ");
        if (at != std::string::npos) sscanf(l.c_str() + at, "network rate control - QP %d now", &n);
    }
    return n;
}

// ---- why the console sends 720p, from its settings and from what its log says about the game
enum Why { UNKNOWN,
           CAPPED,         // its settings do not allow more
           HANDHELD,       // the game draws the handheld picture
           DRAWS_LESS,     // the game draws more than 720p but not 1080p, which the console sends as 720p
           NO_MEMORY };    // the game draws enough, the console has no room to capture it

// the size after these words in the last line that has them; false = there is none
inline bool SizeAfter(const std::vector<std::string> &log, const char *words, int &w, int &h) {
    for (size_t i = log.size(); i-- > 0;) {
        size_t at = log[i].find(words);
        if (at != std::string::npos && sscanf(log[i].c_str() + at + std::string(words).size(), "%dx%d", &w, &h) == 2) return true;
    }
    return false;
}

inline bool Says(const std::vector<std::string> &log, const char *words) {
    for (auto &l : log) if (l.find(words) != std::string::npos) return true;
    return false;
}

// w, h: what the game shows, 0 = not known
inline Why Why720(const std::string &ini, const std::vector<std::string> &log, int &w, int &h) {
    w = h = 0;
    if (Get(ini, "max_resolution") == "720") return CAPPED;
    if (Says(log, "(the handheld picture")) return HANDHELD;
    if (!Says(log, "(the VIC scales the picture)")) return UNKNOWN;
    // a game may draw 1600x900 and show only 1280x720 of it: that is its handheld picture
    if (!SizeAfter(log, "the game presents ", w, h) && !SizeAfter(log, "game swapchain ", w, h)) w = h = 0;
    if (w && w <= 1280 && h <= 720) return HANDHELD;
    if (!w && !Says(log, "pipelined")) return UNKNOWN;       // it does that only with pictures bigger than 720p
    return (w == 1920 && h == 1080) || Get(ini, "scale_to_1080") == "1" ? NO_MEMORY : DRAWS_LESS;
}

// 1080p that the console made of a smaller picture: it blurs, and is better undone. w, h: what the game shows, as far as
// the log says; the video window checks it with the picture itself. false = the game draws 1080p, or nothing is known
inline bool Enlarged(const std::string &ini, const std::vector<std::string> &log, int &w, int &h) {
    w = h = 0;
    if (Get(ini, "scale_to_1080") != "1" || (Says(log, "encoding ") && !Says(log, "the VIC scales the picture up"))) return false;
    if (!SizeAfter(log, "the game presents ", w, h) && !SizeAfter(log, "game swapchain ", w, h)) w = 1600, h = 900;
    return w >= 1024 && h >= 576 && w < 1920 && h < 1080;
}

}  // namespace nxcfg
