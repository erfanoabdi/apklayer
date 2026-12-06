package org.robolectric.nativeruntime;

import android.graphics.Typeface;
import android.util.ArrayMap;
import java.io.File;
import java.io.IOException;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.util.Map;

/**
 * apklayer patch: the system font map as an app process gets it on a device. Android parses fonts.xml and every font file (each font's
 * coverage from its cmap) once, in system_server, and hands apps the serialized map (Typeface.setSystemFontMap(SharedMemory)): an app only
 * maps it and opens a font file at its first use. Every JVM here (app, spare, hub, component host) ran Typeface.loadPreinstalledSystemFontMap
 * itself. The first one writes the serialized map beside the fonts (Typeface.serializeFontMap's layout, BIG_ENDIAN: typeface byte count,
 * typefaces, names); later ones map that file as setSystemFontMap(SharedMemory) maps the shared memory.
 */
final class FontMapCache {
  private FontMapCache() {}

  static void load() {
    long start = System.nanoTime();
    File cache = cacheFile();
    String how = "parsed";
    try {
      if (cache != null && cache.isFile() && read(cache.toPath())) how = "mapped";
    } catch (Throwable unreadable) {
      System.err.println("apklayer: font map cache " + cache + " unusable, parsing the fonts: " + unreadable);
    }
    if (how.equals("parsed")) {
      Typeface.loadPreinstalledSystemFontMap();
      try {
        if (cache != null) write(cache.toPath());
      } catch (Throwable unwritable) {
        System.err.println("apklayer: font map cache not written: " + unwritable);
      }
    }
    if (Boolean.getBoolean("apklayer.perf")) {
      System.out.println("[apklayer] font map " + how + " in " + (System.nanoTime() - start) / 1_000_000 + " ms");
    }
  }

  /** Beside the font directory, keyed by what the map's content and layout depend on: the font set and the graphics library that serializes it. */
  private static File cacheFile() {
    String dir = System.getProperty("robolectric.nativeruntime.fontdir");
    if (dir == null) return null;
    File fonts = new File(dir);
    long key = 17;
    for (File f : new File[] {new File(fonts, "fonts.xml"), new File(fonts, "font_fallback.xml"), hwui()}) {
      if (f != null) key = key * 31 + f.getAbsolutePath().hashCode() * 31L + f.length() * 7 + f.lastModified();
    }
    return new File(fonts.getParentFile(), "fontmap-" + Long.toHexString(key) + ".bin");
  }

  /** The loaded libhwui.so (the serializer), from this process's mappings. */
  private static File hwui() {
    try {
      for (String line : Files.readAllLines(Path.of("/proc/self/maps"))) {
        int at = line.indexOf('/');
        if (at > 0 && line.endsWith("/libhwui.so")) return new File(line.substring(at));
      }
    } catch (IOException | RuntimeException e) {
      // no key part: the font files alone
    }
    return null;
  }

  private static boolean read(Path file) throws Exception {
    ByteBuffer buffer;
    try (FileChannel in = FileChannel.open(file, StandardOpenOption.READ)) {
      buffer = in.map(FileChannel.MapMode.READ_ONLY, 0, in.size()).order(ByteOrder.BIG_ENDIAN);  // page-aligned, as nativeReadTypefaces needs
    }
    Map<String, Typeface> map = new ArrayMap<>();
    long[] natives = Typeface.deserializeFontMap(buffer, map);
    if (natives == null || map.isEmpty()) return false;
    Field keep = Typeface.class.getDeclaredField("sSystemFontMapBuffer");  // the natives point into it: it lives as long as the process
    keep.setAccessible(true);
    keep.set(null, buffer);
    Method add = Typeface.class.getDeclaredMethod("nativeAddFontCollections", long.class);
    add.setAccessible(true);
    for (long ptr : natives) add.invoke(null, ptr);
    Typeface.setSystemFontMap(map);
    return true;
  }

  private static void write(Path file) throws Exception {
    Map<String, Typeface> map = Typeface.getSystemFontMap();
    long[] natives = new long[map.size()];
    java.io.ByteArrayOutputStream names = new java.io.ByteArrayOutputStream();
    int i = 0;
    for (Map.Entry<String, Typeface> e : map.entrySet()) {
      natives[i++] = e.getValue().getNativeInstance();  // a pending (lazy) entry has native_instance 0
      byte[] name = e.getKey().getBytes();
      names.write(ByteBuffer.allocate(4).putInt(name.length).array());
      names.write(name);
    }
    Method writer = Typeface.class.getDeclaredMethod("nativeWriteTypefaces", ByteBuffer.class, int.class, long[].class);
    writer.setAccessible(true);
    int count = (int) writer.invoke(null, null, 4, natives);
    ByteBuffer out = ByteBuffer.allocateDirect(4 + count + names.size()).order(ByteOrder.BIG_ENDIAN);
    out.putInt(count);
    if ((int) writer.invoke(null, out, 4, natives) != count) throw new IOException("typeface size changed");
    out.position(4 + count);
    out.put(names.toByteArray());
    out.flip();
    Path tmp = Files.createTempFile(file.getParent(), "fontmap", ".tmp");
    try (FileChannel ch = FileChannel.open(tmp, StandardOpenOption.WRITE)) {
      while (out.hasRemaining()) ch.write(out);
    }
    Files.move(tmp, file, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
  }
}
