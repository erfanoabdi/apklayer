package hello.arm32;

/** vk.c's off-screen check. */
public class Vk {
    private static native String run();
    public static void run(String lib) throws Exception {
        Class.forName("Arm32").getMethod("load", Class.class, String.class).invoke(null, Vk.class, lib);
        String r = run();
        System.out.println(r.startsWith("PASS") ? r : "FAIL " + r);
    }
}
