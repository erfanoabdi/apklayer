package org.robolectric.shadows;

import java.util.function.BiConsumer;

/**
 * apklayer patch: whoever serves the location providers learns when a provider's first request comes and its last goes, and when an app asks
 * for a last known location (ShadowLocationManager, patches/robolectric 0018): the location sources run only while the app asks
 * (apklayer.host.HostLocation). The listener is called with the provider's lock held: neither hook may block.
 */
public final class LocationRequests {
  private LocationRequests() {}

  /** {provider, whether it now has a request}. */
  public static volatile BiConsumer<String, Boolean> listener;

  /** Run at each getLastKnownLocation of the network or passive provider. */
  public static volatile Runnable queried;

  static void query(String provider) {
    Runnable q = queried;
    if (q != null && ("network".equals(provider) || "passive".equals(provider))) q.run();
  }

  static void changed(String provider, boolean active) {
    BiConsumer<String, Boolean> l = listener;
    if (l != null) l.accept(provider, active);
  }
}
