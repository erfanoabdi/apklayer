package apklayer.host;

import java.io.InputStream;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodType;
import java.util.Collections;
import java.util.jar.JarEntry;
import java.util.jar.JarFile;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.Handle;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;
import org.robolectric.internal.bytecode.RobolectricInternals;

/**
 * The "directcheck" script step (ScriptRunner): every delegator of the instrumented framework jar that calls its $$robo$$ original directly
 * (apklayer.tools.DirectCallInstrumentor, decided from the shadow classes' bytes at build time) is asked of this sandbox's ShadowWrangler, as its
 * invokedynamic bootstrap would ask it: a shadow method handle for one of them is a call the build bound wrongly. Loads every framework class
 * (not initialized): a diagnostic, slow (tens of seconds).
 */
final class DirectCallCheck {
    private DirectCallCheck() {}

    static void run() {
        ClassLoader loader = android.view.View.class.getClassLoader();
        int[] checked = {0}, wrong = {0}, failed = {0};
        try {
            java.io.File jarFile = null;  // the framework jar the sandbox loads (cli/env.cpp frameworkDependencyDir)
            for (java.io.File f : new java.io.File(System.getProperty("robolectric.dependency.dir")).listFiles())
                if (f.getName().startsWith("android-all-") && f.getName().endsWith(".jar") && !java.nio.file.Files.isSymbolicLink(f.toPath())) jarFile = f;
            System.out.println("[apklayer] directcheck: " + jarFile);
            try (JarFile file = new JarFile(jarFile)) {
                for (JarEntry e : Collections.list(file.entries())) {
                    if (!e.getName().endsWith(".class")) continue;
                    byte[] bytes;
                    try (InputStream in = file.getInputStream(e)) { bytes = in.readAllBytes(); }
                    String className = e.getName().substring(0, e.getName().length() - 6).replace('/', '.');
                    new ClassReader(bytes).accept(new ClassVisitor(Opcodes.ASM9) {
                        @Override
                        public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
                            if (name.startsWith("$$robo$$") || name.equals("<clinit>") || (access & (Opcodes.ACC_ABSTRACT | Opcodes.ACC_SYNTHETIC)) != 0) return null;
                            boolean isStatic = (access & Opcodes.ACC_STATIC) != 0;
                            return new MethodVisitor(Opcodes.ASM9) {
                                boolean dynamic, direct;

                                @Override
                                public void visitInvokeDynamicInsn(String n, String d, Handle bootstrap, Object... args) {
                                    if (bootstrap.getName().startsWith("bootstrap") && !bootstrap.getName().equals("bootstrapIntrinsic")) dynamic = true;
                                }

                                @Override
                                public void visitMethodInsn(int opcode, String owner, String n, String d, boolean itf) {
                                    if (n.startsWith("$$robo$$") && owner.equals(className.replace('.', '/'))) direct = true;
                                }

                                @Override
                                public void visitEnd() {
                                    if (!direct || dynamic) return;
                                    // a constructor's call is __constructor__'s; a method's, its own name
                                    String asked = name.equals("<init>") ? "__constructor__" : name;
                                    if (name.equals("__constructor__")) return;  // the redirector Robolectric itself calls directly
                                    checked[0]++;
                                    try {
                                        Class<?> c = Class.forName(className, false, loader);
                                        MethodType type = MethodType.fromMethodDescriptorString(desc, loader);
                                        if (!isStatic) type = type.insertParameterTypes(0, c);
                                        // a native method is direct only in a class without a shadow, where the answer does not depend on it
                                        MethodHandle mh = RobolectricInternals.findShadowMethodHandle(c, asked, type, isStatic, false);
                                        if (mh != null) {
                                            wrong[0]++;
                                            System.out.println("[apklayer] directcheck: SHADOWED " + className + "." + asked + desc + " -> " + mh);
                                        }
                                    } catch (Throwable t) {
                                        failed[0]++;
                                        if (failed[0] <= 20) System.out.println("[apklayer] directcheck: " + className + "." + name + ": " + t);
                                    }
                                }
                            };
                        }
                    }, ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
                }
            }
        } catch (Exception e) {
            System.out.println("[apklayer] directcheck: " + e);
        }
        System.out.println("[apklayer] directcheck: " + checked[0] + " direct delegators, " + wrong[0] + " have a shadow, " + failed[0] + " not checked");
    }
}
