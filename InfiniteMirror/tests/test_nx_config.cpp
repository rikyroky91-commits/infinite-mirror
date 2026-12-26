// Infinite Mirror - tests of nx_config.h; build.sh runs them.
#include "../src/nx_config.h"
#include <cstdio>

static int failures = 0;
#define CHECK(x) do { if (!(x)) { failures++; printf("%s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

int main() {
    using namespace nxcfg;
    const std::string ini = "# quality: high | medium | low\nquality = medium\n  max_resolution=720 \nscale_to_1080 = 0\n";
    CHECK(Get(ini, "quality") == "medium" && Get(ini, "max_resolution") == "720" && Get(ini, "qp").empty());
    CHECK(Set(ini, "max_resolution", "1080") == "# quality: high | medium | low\nquality = medium\nmax_resolution = 1080\nscale_to_1080 = 0\n");
    CHECK(Set(ini, "qp", "16") == ini + "qp = 16\n");
    CHECK(Set("quality = high\r\naudio = 1", "quality", "low") == "quality = low\r\naudio = 1");
    CHECK(Set("quality = high\r\naudio = 1", "qp", "18") == "quality = high\r\naudio = 1\r\nqp = 18\r\n");
    CHECK(Set("", "qp", "18") == "qp = 18\n");
    // a commented line, a longer key and a section are not the key; the first line counts
    CHECK(Get("#qp = 12\nqp_test = 13\n[qp = 3]\nqp = 14\nqp = 15\n", "qp") == "14");
    CHECK(Get(Set("qp = 14\nqp = 15\n", "qp", "20"), "qp") == "20");
    CHECK(Qp("") == 20 && Qp(ini) == 24 && Qp("quality = low\n") == 28 && Qp("quality = low\nqp = 12\n") == 12);
    CHECK(Qp("quality = low\nqp = 41\n") == 28 && Qp("qp = x\n") == 20 && Qp("qp =\n") == 20 && Qp("qp = 999999999999\n") == 20);
    CHECK(Mbps(20, true) == 80 && Mbps(26, true) == 40 && Mbps(20, false) == 40);

    // why 720p: the lines are those of the console's log
    int w, h;
    const std::string free = "max_resolution = 1080\nscale_to_1080 = 0\n", up = "scale_to_1080 = 1\n";
    const std::string vic = "nvstream: encoding 1280x720 (the VIC scales the picture)";
    const std::string big = vic + "; pipelined: the next frame is read while this one encodes";
    const std::string s900 = "nvstream: game swapchain 1600x900 stride 1600 px, block height 2^4", s1080 = "nvstream: game swapchain 1920x1080 stride 1920 px";
    CHECK(Why720(ini, { big, s900 }, w, h) == CAPPED);
    CHECK(Why720(free, { "nvstream: encoding 1280x720 (the handheld picture, 1:1)", s1080 }, w, h) == HANDHELD);
    CHECK(Why720(free, { big, s900 }, w, h) == DRAWS_LESS && w == 1600 && h == 900);
    CHECK(Why720(free, { big }, w, h) == DRAWS_LESS && w == 0);
    CHECK(Why720(free, { big, s900, "nvf: the game presents 1280x720 of its 1600x900 picture - the VIC converts only that part" }, w, h) == HANDHELD && w == 1280);
    CHECK(Why720(free, { big, s900, "nvf: the game presents 1600x900 of its 1600x900 picture - the VIC converts all of it" }, w, h) == DRAWS_LESS);
    CHECK(Why720(free, { vic, "nvstream: game swapchain 1280x720 stride 1280 px" }, w, h) == HANDHELD);
    CHECK(Why720(free, { big, s1080 }, w, h) == NO_MEMORY && Why720(up, { big, s900 }, w, h) == NO_MEMORY);
    CHECK(Why720(free, { vic }, w, h) == UNKNOWN && Why720("", {}, w, h) == UNKNOWN);

    // 1080p enlarged by the console
    const std::string full = "nvstream: encoding 1920x1080 (1920x1088 coded, SPS-cropped)";
    const std::string made = "nvstream: encoding 1920x1080 (1920x1088 coded, SPS-cropped; the VIC scales the picture up - scale_to_1080); pipelined";
    const std::string part = "nvf: the game presents 1280x720 of its 1600x900 picture - the VIC converts only that part";
    CHECK(Enlarged(up, { made, s900 }, w, h) && w == 1600 && h == 900);
    CHECK(Enlarged(up, { made, s900, part }, w, h) && w == 1280 && h == 720);
    CHECK(Enlarged(up, { made }, w, h) && w == 1600 && Enlarged(up, {}, w, h) && w == 1600);
    CHECK(Enlarged(up, { s900 }, w, h) && w == 1600);
    CHECK(!Enlarged(up, { full, s1080 }, w, h) && !Enlarged(up, { s1080 }, w, h) && !Enlarged(up, { full, s900 }, w, h));
    CHECK(!Enlarged(free, { s900 }, w, h) && !Enlarged("", {}, w, h));
    CHECK(QpNow({ "nvstream: network rate control - QP 26 now, 20-28 this window (quality setting 20), sender busy 91% on average" }) == 26);
    CHECK(QpNow({ made }) == 0 && QpNow({}) == 0);
    printf("nx_config: %d failed\n", failures);
    return failures != 0;
}
