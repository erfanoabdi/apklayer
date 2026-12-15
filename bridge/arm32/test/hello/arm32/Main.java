package hello.arm32;

/** tests/apps/hello-arm32's checks without the Activity: same library, same native methods, same expected values. */
public class Main {
    private static native String cpu();
    private static native double work(int n);
    private static native int callJava(int v);
    private static native int threadCall(int v);
    private static native long field();
    private static native int field(long v);
    private static native int fault();
    private static native int errnos();
    private static native int gl();

    static int twice(int v) { return 2 * v; }
    private static int failed;
    private static void check(String what, Object got, Object want) {
        boolean ok = want.equals(got);
        if (!ok) failed++;
        System.out.println((ok ? "ok   " : "FAIL ") + what + " = " + got + (ok ? "" : ", expected " + want));
    }

    public static void run(String lib) throws Exception {
        long t0 = System.nanoTime();
        Class<?> l = Class.forName("Arm32");
        l.getMethod("load", Class.class, String.class).invoke(null, Main.class, lib);
        System.out.println("load " + (System.nanoTime() - t0) / 1000 + " us, JVM " + System.getProperty("os.arch"));
        check("cpu", cpu(), "arm");
        check("work(1000)", String.format(java.util.Locale.ROOT, "%.6f", work(1000)), "664.801009");
        check("callJava(21)", callJava(21), 42);
        check("threadCall(50)", threadCall(50), 100);
        check("field(5)", field(5), 1);
        check("field()", field(), 5L);
        check("errnos", errnos(), 222);
        check("fault", fault(), 1);
        check("gl pixel", (gl() & 0xffff00ff) | 0x8000, 0xff0080ff);
        int[] good = new int[8];
        Thread[] t = new Thread[8];
        for (int i = 0; i < 8; i++) { int n = i; t[i] = new Thread(() -> { for (int k = 0; k < 200; k++) if (callJava(k + n) == 2 * (k + n) && threadCall(k) == 2 * k) good[n]++; }); t[i].start(); }
        int sum = 0;
        for (int i = 0; i < 8; i++) { t[i].join(); sum += good[i]; }
        check("8 Java threads, 200 calls and guest threads each", sum, 1600);
        for (int i = 0; i < 3; i++) { t0 = System.nanoTime(); work(10_000_000); System.out.println("work(1e7) " + (System.nanoTime() - t0) / 1000 + " us"); }
        t0 = System.nanoTime();
        for (int i = 0; i < 200_000; i++) callJava(i);
        System.out.println("callJava round trip " + (System.nanoTime() - t0) / 200_000 + " ns (3 JNI calls each)");
        System.out.println(failed == 0 ? "PASS" : "FAIL " + failed);
    }
}
