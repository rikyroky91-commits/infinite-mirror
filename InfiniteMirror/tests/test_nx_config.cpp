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
    printf("nx_config: %d failed\n", failures);
    return failures != 0;
}
