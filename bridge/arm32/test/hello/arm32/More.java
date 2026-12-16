package hello.arm32;

/** Arguments, strings, arrays, call forms, exceptions and locks between this JVM and more.c. */
public class More {
    static native double mix(int a, long b, float f, double d, byte y, short s, char h, boolean z, long l, float g, double k, double m, double n, double o, double p, double q, double r);
    static native float half(float f);
    static native long flip(long v);
    static native byte b(byte v);
    static native String text(String s);
    static native long sum(int[] a, double[] d);
    static native String calls(More o);
    static native int caught();
    static native int helpers();
    static native int oddCompare(int a, int b);
    static native String lookup();
    static native int direct(java.nio.ByteBuffer b);
    static native long threads();
    int value; double wide;
    More(int v) { value = v; }
    long all(int i, long j, float f, double d, boolean z, String s, double e) { return i + j + (long) (f * 10) + (long) (d * 100) + (z ? 1000 : 0) + s.length() * 10000 + (long) (e * 100000); }
    static void throwing() { throw new RuntimeException("java"); }
    static int failed;
    static void check(String w, Object got, Object want) { boolean ok = want.equals(got); if (!ok) failed++; System.out.println((ok ? "ok   " : "FAIL ") + w + " = " + got + (ok ? "" : ", expected " + want)); }
    static int deref(int[] a) { return a[0]; }

    public static void run(String lib) throws Exception {
        Class.forName("Arm32").getMethod("load", Class.class, String.class).invoke(null, More.class, lib);
        check("mix", mix(-1, 1L << 40, 1.5f, 2.5, (byte) -3, (short) -300, 'A', true, -5L, 0.5f, 1, 2, 3, 4, 5, 6, 7),
            -1 + (double) (1L << 40) + 3 + 7.5 - 15 - 2100 + 715 + 13 - 85 + 9.5 + 23 + 58 + 93 + 148 + 205 + 258 + 329);
        check("half", half(-3f), -1.5f);
        check("flip", flip(0x123456789abcdefL), ~0x123456789abcdefL);
        check("byte", b((byte) -128), (byte) 127);
        check("text", text("héllo"), "<héllo|5|1.500|1234567890123>");
        int[] a = {1, 2, 3, 40}; double[] d = {1, 2, 3, 4};
        check("sum", sum(a, d), 46L);
        check("arrays written back", java.util.Arrays.toString(a) + java.util.Arrays.toString(d), "[-1, -2, -3, -40][1.0, 3.0, 5.0, 4.0]");
        long v = new More(0).all(1, 20000000000L, 2.5f, 3.5, true, "four", 8.0);
        check("call forms", calls(new More(0)), v + " " + v + " " + v + " 77 6.25");
        String m = null;
        try { caught(); } catch (IllegalStateException e) { m = e.getMessage(); }
        check("exceptions", m, "from arm32");
        java.nio.ByteBuffer buffer = java.nio.ByteBuffer.allocateDirect(4096).order(java.nio.ByteOrder.LITTLE_ENDIAN);
        buffer.putInt(0, 77);
        check("Java's direct buffer", direct(buffer), 77);
        check("written by the guest", buffer.getInt(4), 78);
        check("kernel helpers", helpers(), 1);
        check("compare, odd encoding", oddCompare(4, 4) * 10 + oddCompare(4, 5), 10);
        check("name lookup", lookup(), "0 127.0.0.1:80 localhost 127.0.0.1 1");
        check("guest threads, locks, atomics, malloc", threads(), 160000L * 5);
        int npe = 0;  // the JVM's own null checks are SIGSEGVs: they must still reach it past the JIT's handler
        for (int i = 0; i < 30000; i++) try { deref(i > 20000 && i % 10 == 0 ? null : a); } catch (NullPointerException e) { npe++; }
        check("Java null checks", npe, 999);
        for (int i = 0; i < 20000; i++) if (!text("x" + i).startsWith("<x" + i + "|")) failed++;
        System.gc();
        check("after 20000 strings and a GC", half(8f), 4f);
        System.out.println(failed == 0 ? "PASS" : "FAIL " + failed);
    }
}
