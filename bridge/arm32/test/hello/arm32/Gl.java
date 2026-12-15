package hello.arm32;

/** gl.c's off-screen checks. */
public class Gl {
    private static native String run0();
    public static void run(String lib) throws Exception {
        Class.forName("Arm32").getMethod("load", Class.class, String.class).invoke(null, Gl.class, lib);
        System.out.print(run0());
    }
}
