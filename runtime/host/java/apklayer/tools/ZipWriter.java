package apklayer.tools;

import java.io.BufferedOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.zip.CRC32;
import java.util.zip.Deflater;

/**
 * A zip writer for entries compressed beforehand ({@link #compress}, on any thread): ZipOutputStream deflates on the one writing thread, which
 * was half of DenyInstrument's time on a large app (Play services: 243k classes, 487 MB). Fixed 1980 times, no extra fields, ZIP64 end
 * records when the count or the offsets need them (JDK's ZipFile reads them); any zip reader opens the result.
 */
final class ZipWriter implements AutoCloseable {
    /** An entry ready to write: its name, CRC and sizes, and its bytes (deflated, or stored when deflating gains nothing). */
    record Entry(String name, boolean deflated, long crc, int size, byte[] data) {}

    private static final int DOS_TIME = 0x0000, DOS_DATE = (0 << 9) | (1 << 5) | 1;  // 1980-01-01 00:00
    private static final ThreadLocal<Deflater> DEFLATER = ThreadLocal.withInitial(() -> new Deflater(Deflater.DEFAULT_COMPRESSION, true));

    /** The entry for these bytes; runs on a worker. */
    static Entry compress(String name, byte[] bytes) {
        CRC32 crc = new CRC32();
        crc.update(bytes);
        Deflater d = DEFLATER.get();
        d.reset();
        d.setInput(bytes);
        d.finish();
        byte[] out = new byte[bytes.length + bytes.length / 1000 + 64];
        int n = 0;
        while (!d.finished()) {
            if (n == out.length) out = java.util.Arrays.copyOf(out, out.length * 2);
            n += d.deflate(out, n, out.length - n);
        }
        if (n >= bytes.length) return new Entry(name, false, crc.getValue(), bytes.length, bytes);
        return new Entry(name, true, crc.getValue(), bytes.length, java.util.Arrays.copyOf(out, n));
    }

    private final OutputStream out;
    private final java.io.ByteArrayOutputStream central = new java.io.ByteArrayOutputStream(1 << 20);
    private long offset;
    private long count;

    ZipWriter(Path file) throws IOException {
        out = new BufferedOutputStream(Files.newOutputStream(file), 1 << 16);
    }

    void write(Entry e) throws IOException {
        byte[] name = e.name().getBytes(StandardCharsets.UTF_8);
        if (offset >= 0xFFFFFFFFL) throw new IOException("zip over 4 GB: " + e.name());
        int method = e.deflated() ? 8 : 0;
        // local file header
        java.io.ByteArrayOutputStream h = new java.io.ByteArrayOutputStream(30 + name.length);
        int32(h, 0x04034b50); int16(h, 20); int16(h, 0x0800); int16(h, method); int16(h, DOS_TIME); int16(h, DOS_DATE);
        int32(h, (int) e.crc()); int32(h, e.data().length); int32(h, e.size()); int16(h, name.length); int16(h, 0);
        h.write(name);
        h.writeTo(out);
        out.write(e.data());
        // its central directory record
        int32(central, 0x02014b50); int16(central, 45); int16(central, 20); int16(central, 0x0800); int16(central, method);
        int16(central, DOS_TIME); int16(central, DOS_DATE); int32(central, (int) e.crc()); int32(central, e.data().length); int32(central, e.size());
        int16(central, name.length); int16(central, 0); int16(central, 0); int16(central, 0); int16(central, 0); int32(central, 0); int32(central, (int) offset);
        central.write(name);
        offset += h.size() + e.data().length;
        count++;
    }

    @Override
    public void close() throws IOException {
        long cdOffset = offset, cdSize = central.size();
        central.writeTo(out);
        boolean zip64 = count >= 0xFFFF || cdOffset >= 0xFFFFFFFFL;
        java.io.ByteArrayOutputStream t = new java.io.ByteArrayOutputStream(100);
        if (zip64) {
            long record = cdOffset + cdSize;
            int32(t, 0x06064b50); int64(t, 44); int16(t, 45); int16(t, 45); int32(t, 0); int32(t, 0);
            int64(t, count); int64(t, count); int64(t, cdSize); int64(t, cdOffset);
            int32(t, 0x07064b50); int32(t, 0); int64(t, record); int32(t, 1);
        }
        int32(t, 0x06054b50); int16(t, 0); int16(t, 0);
        int16(t, zip64 ? 0xFFFF : (int) count); int16(t, zip64 ? 0xFFFF : (int) count);
        int32(t, (int) cdSize); int32(t, zip64 ? 0xFFFFFFFF : (int) cdOffset); int16(t, 0);
        t.writeTo(out);
        out.close();
    }

    private static void int16(java.io.ByteArrayOutputStream o, int v) { o.write(v); o.write(v >>> 8); }
    private static void int32(java.io.ByteArrayOutputStream o, int v) { int16(o, v); int16(o, v >>> 16); }
    private static void int64(java.io.ByteArrayOutputStream o, long v) { int32(o, (int) v); int32(o, (int) (v >>> 32)); }
}
