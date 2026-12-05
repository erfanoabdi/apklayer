// Host test of RefreshHotplug.h (not in Android.bp): g++ -std=c++17 -Wall -Werror RefreshHotplugTest.cpp -o <file> && <file>
#include <cstdio>
#include <functional>

#include "RefreshHotplug.h"

using apklayer::composer::RefreshHotplug;

constexpr int64_t kS = RefreshHotplug::kSecondNs;
constexpr int64_t k60 = 16666667, k5994 = 16683350, k100 = 10000000, k120 = 8333333, k144 = 6950236;
static int failures;

#define CHECK(c) do { if (!(c)) { ++failures; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

// Ticks at the output's period from `from` to `to` s. SurfaceFlinger reads the config at once after a hotplug when `answers`.
static int run(RefreshHotplug& h, int64_t& config, double from, double to, const std::function<int64_t(double)>& output, bool answers = true,
               double* first = nullptr) {
    int sent = 0;
    for (int64_t t = static_cast<int64_t>(from * kS); t < static_cast<int64_t>(to * kS);) {
        const int64_t period = output(static_cast<double>(t) / kS);
        if (h.due(config, period, 1000 * kS + t)) {
            if (first && sent == 0) *first = static_cast<double>(t) / kS;
            ++sent;
            if (answers) config = period;
        }
        t += period;
    }
    return sent;
}
static std::function<int64_t(double)> always(int64_t p) { return [p](double) { return p; }; }

int main() {
    double at = -1;
    {  // a faster output: at once, once
        RefreshHotplug h(true);
        int64_t config = k60;
        CHECK(run(h, config, 0, 10, always(k144), true, &at) == 1 && at < 0.01 && config == k144);
    }
    {  // a slower one (120 -> 100): after it has held for 2 s, once
        RefreshHotplug h(true);
        int64_t config = k120;
        CHECK(run(h, config, 0, 30, always(k100), true, &at) == 1 && at >= 2.0 && at < 2.02 && config == k100);
    }
    {  // within 2 % in either direction: none; no config read yet: none
        RefreshHotplug h(true);
        int64_t config = k60;
        CHECK(run(h, config, 0, 20, always(k5994)) == 0);
        config = k5994;
        CHECK(run(h, config, 20, 40, always(k60)) == 0);
        config = 0;
        CHECK(run(h, config, 40, 60, always(k144)) == 0);
    }
    {  // focus going back and forth faster than the settle time: SurfaceFlinger stays on the faster mode
        RefreshHotplug h(true);
        int64_t config = k144;
        CHECK(run(h, config, 0, 60, [](double t) { return static_cast<int>(t / 1.5) % 2 ? k60 : k144; }) == 0 && config == k144);
    }
    {  // slower than that: down at most once per gap, so at most two hotplugs (down, up) per 5 s
        RefreshHotplug h(true);
        int64_t config = k144;
        const int n = run(h, config, 0, 60, [](double t) { return static_cast<int>(t / 2.5) % 2 ? k60 : k144; });
        CHECK(n > 0 && n <= 24);
    }
    {  // a rate that changes before it settled starts over
        RefreshHotplug h(true);
        int64_t config = k144;
        CHECK(run(h, config, 0, 10, [](double t) { return t < 1.5 ? k100 : k60; }, true, &at) == 1 && at >= 3.5 && at < 3.55);
    }
    {  // down right after up: waits for the gap
        RefreshHotplug h(true);
        int64_t config = k60;
        CHECK(run(h, config, 0, 1, always(k144)) == 1);
        CHECK(run(h, config, 1, 20, always(k60), true, &at) == 1 && at >= 5.0 && at < 5.05);
    }
    {  // unanswered: slower retries back off (at 2, 12, 32, 72, 132, 192, 252 s), faster ones stay about one a second
        RefreshHotplug h(true);
        int64_t config = k120;
        CHECK(run(h, config, 0, 300, always(k100), false) == 7);
        RefreshHotplug f(true);
        config = k60;
        const int n = run(f, config, 0, 10, always(k144), false);
        CHECK(n >= 9 && n <= 10);
    }
    {  // an idle screen: the ticks stop before the rate settled; the first tick of the next work sends it
        RefreshHotplug h(true);
        int64_t config = k120;
        CHECK(run(h, config, 0, 1, always(k100)) == 0);
        CHECK(run(h, config, 40, 41, always(k100), true, &at) == 1 && at == 40.0);
    }
    {  // switched off: faster only
        RefreshHotplug h(false);
        int64_t config = k120;
        CHECK(run(h, config, 0, 30, always(k100)) == 0);
        CHECK(run(h, config, 30, 40, always(k144)) == 1);
        CHECK(run(h, config, 40, 70, always(k60)) == 0);
    }
    std::printf("%s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
    return failures != 0;
}
