package org.robolectric.shadows;

import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;

/**
 * apklayer: the SurfaceFlinger layer stack of each app-created VirtualDisplay (apklayer.host.HostVirtualDisplays makes the display and fills this map).
 * WindowSurface puts a window's layers on the stack of its display, so a Presentation on a VirtualDisplay is composed into that display's Surface
 * (the encoder's input Surface, an ImageReader's) and not into the app's own window.
 */
public final class VirtualDisplays {
  private VirtualDisplays() {}

  /** Android display id to layer stack. */
  public static final Map<Integer, Integer> STACKS = new ConcurrentHashMap<>();

  /** The layer stack windows of the display go on: its own for a VirtualDisplay, the instance's window stack otherwise. */
  static int layerStack(int displayId) {
    Integer stack = STACKS.get(displayId);
    return stack != null ? stack : Integer.getInteger("apklayer.layerstack", 0);
  }
}
