package org.robolectric.shadows;

import org.robolectric.annotation.LooperMode;

/**
 * apklayer patch (docs/PATCHES.md): Robolectric's ShadowSystem with the real wall clock. The framework's calls of System.currentTimeMillis come here
 * (its classes are instrumented, an app's are not): upstream answers SystemClock.uptimeMillis(), so TextClock showed 1 January 1970 plus the uptime,
 * and notification times and relative dates were as wrong. nanoTime is upstream's.
 */
public class ShadowSystem {

  public static long nanoTime() {
    if (ShadowLooper.looperMode() == LooperMode.Mode.LEGACY) {
      return ShadowLegacySystemClock.nanoTime();
    } else {
      return ShadowPausedSystemClock.uptimeNanos();
    }
  }

  public static long currentTimeMillis() {
    if (ShadowLooper.looperMode() == LooperMode.Mode.LEGACY) {
      return ShadowLegacySystemClock.currentTimeMillis();
    } else {
      return System.currentTimeMillis();
    }
  }
}
