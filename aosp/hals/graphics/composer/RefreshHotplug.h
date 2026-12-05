// When SurfaceFlinger gets a second primary hotplug, so that it reads the display config's vsync period again (header only).
// SurfaceFlinger takes the period from the display mode read at the last hotplug, whatever the vsync ticks say: 144 Hz ticks on a 60 Hz mode
// gave 52 fps, 100 Hz ticks on a 120 Hz mode kept its 8.33 ms grid (16.8/25 ms presents) until a restart.
// By more than 2 % either way (59.94 is 60). A faster output: at once, repeated every second until SurfaceFlinger has read the config.
// A slower one: the shell tells the rate of the focused window's output, which also changes while a window is dragged over two monitors or the
// focus goes back and forth between them, and the one mode is the whole instance's. So only a slower rate that has held for kSlowerSettleNs,
// and kSlowerGapNs or more after the last hotplug; unanswered, the gap doubles up to kSlowerMaxGapNs. No timer of its own: it is asked on the
// timeline's ticks, so on an idle screen a slower rate that has not settled waits for SurfaceFlinger's next work (VsyncTimeline.h).
#pragma once

#include <stdint.h>

namespace apklayer::composer {

class RefreshHotplug {
  public:
    static constexpr int64_t kSecondNs = 1000000000LL;
    static constexpr int64_t kFasterGapNs = kSecondNs;
    static constexpr int64_t kSlowerSettleNs = 2 * kSecondNs;
    static constexpr int64_t kSlowerGapNs = 5 * kSecondNs;
    static constexpr int64_t kSlowerMaxGapNs = 60 * kSecondNs;

    explicit RefreshHotplug(bool followSlower) : mFollowSlower(followSlower) {}

    // config: the period SurfaceFlinger read last (0: none yet); output: the period now; now: CLOCK_MONOTONIC ns. True: send the hotplug.
    bool due(int64_t config, int64_t output, int64_t now) {
        if (config != mTriedConfig) mUnanswered = 0;  // it read the config since
        if (config > 0 && mFollowSlower && longer(output, config)) {
            if (mSlow == 0 || longer(output, mSlow) || longer(mSlow, output)) {  // another slower rate: it settles anew
                mSlow = output;
                mSlowSince = now;
            }
            int64_t gap = kSlowerGapNs << (mUnanswered < 4 ? mUnanswered : 4);
            if (gap > kSlowerMaxGapNs) gap = kSlowerMaxGapNs;
            if (now - mSlowSince < kSlowerSettleNs || (mSent && now - mAt < gap)) return false;
            ++mUnanswered;
            return send(config, now);
        }
        mSlow = 0;
        if (config <= 0 || !longer(config, output)) {  // the mode holds
            mUnanswered = 0;
            return false;
        }
        if (mSent && now - mAt <= kFasterGapNs) return false;
        return send(config, now);
    }

  private:
    static bool longer(int64_t a, int64_t b) { return a > b + b / 50; }
    bool send(int64_t config, int64_t now) {
        mTriedConfig = config;
        mAt = now;
        mSent = true;
        return true;
    }

    const bool mFollowSlower;
    bool mSent = false;
    int mUnanswered = 0;       // slower-rate hotplugs after which SurfaceFlinger has not read the config
    int64_t mAt = 0;           // the last hotplug
    int64_t mTriedConfig = 0;  // the config period it was sent for
    int64_t mSlow = 0;         // the slower period waiting to settle (0: none)
    int64_t mSlowSince = 0;
};

}  // namespace apklayer::composer
