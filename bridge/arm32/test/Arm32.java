import java.lang.reflect.*;
import java.util.*;

/** Loads an arm32 JNI library into this 64-bit JVM for one class (arm32 trial, docs/ARM32.md). */
public class Arm32 {
    private static native String load(String libs, String helper, String path, Class<?> cls, String[] names, String[] sigs);

    public static void load(Class<?> cls, String path) {
        System.load(System.getProperty("arm32.lib"));
        List<String> names = new ArrayList<>(), sigs = new ArrayList<>();
        for (Method m : cls.getDeclaredMethods())
            if (Modifier.isNative(m.getModifiers())) {
                names.add(m.getName());
                sigs.add(java.lang.invoke.MethodType.methodType(m.getReturnType(), m.getParameterTypes()).toMethodDescriptorString());
            }
        String error = load(System.getProperty("arm32.guest"), System.getProperty("arm32.helper"), path, cls, names.toArray(new String[0]), sigs.toArray(new String[0]));
        if (error != null) throw new UnsatisfiedLinkError(error);
    }

    public static void main(String[] a) throws Exception { Class.forName(a[0]).getMethod("run", String.class).invoke(null, a[1]); }
}
