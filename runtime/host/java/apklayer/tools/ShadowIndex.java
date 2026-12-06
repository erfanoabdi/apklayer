package apklayer.tools;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.ServiceLoader;
import java.util.Set;
import java.util.jar.JarEntry;
import java.util.jar.JarFile;
import java.util.stream.Stream;
import org.objectweb.asm.AnnotationVisitor;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;
import org.robolectric.internal.ShadowProvider;

/**
 * Which framework methods can have no shadow in the app JVM's sandbox, read from the shadow classes' bytes on this JVM's class path (the
 * sandbox's: Robolectric, the overlay, the host) without loading them. The sandbox's ShadowWrangler links a call to the original method when
 * {@code pickShadowMethod} finds no shadow method: the instrumented class has no shadow at all, or its shadow (and the shadow's superclasses)
 * declare no public or protected method of that name (any signature: loose signatures and @ClassName parameters match by name and count) and no
 * {@code @Implementation(methodName = ...)} of it, and the shadow calls through by default. {@link #direct} answers that, conservatively: every
 * shadow class that implements the class counts (a ShadowPicker chooses one of them at run time; SDK ranges are ignored), a class a provider or
 * picker names but no scanned shadow implements keeps every method, and so does a native method of a shadowed class (callNativeMethodsByDefault).
 */
final class ShadowIndex {
    private static final String IMPLEMENTS = "Lorg/robolectric/annotation/Implements;", IMPLEMENTATION = "Lorg/robolectric/annotation/Implementation;";

    /** A shadow class: its target (dots for '$'), whether it calls through by default, its superclass, its matchable method names. */
    private record Shadow(String target, boolean callThrough, String superName, Set<String> names) {}

    private final Map<String, List<String>> shadowsOf = new HashMap<>();  // target (dots) -> shadow internal names
    private final Map<String, Shadow> shadows = new java.util.concurrent.ConcurrentHashMap<>(); // internal name -> shadow
    private final Set<String> named = new HashSet<>();                    // targets (dots) a provider or picker names
    private final Map<String, Set<String>> shadowedNames = new HashMap<>(); // target (dots) -> names, null: every method (cache)

    /** The shadows of this JVM's class path but {@code skip} (the framework jar: no shadows, ~43000 classes). */
    static ShadowIndex scan(Path skip) throws IOException {
        ShadowIndex index = new ShadowIndex();
        for (String entry : System.getProperty("java.class.path").split(File.pathSeparator)) {
            Path path = Path.of(entry);
            if (Files.exists(path) && Files.exists(skip) && Files.isSameFile(path, skip)) continue;
            if (Files.isDirectory(path)) {
                try (Stream<Path> files = Files.walk(path)) {
                    for (Path f : (Iterable<Path>) files.filter(p -> p.toString().endsWith(".class"))::iterator) index.read(Files.readAllBytes(f));
                }
            } else if (Files.isRegularFile(path)) {
                try (JarFile jar = new JarFile(path.toFile())) {
                    for (JarEntry e : Collections.list(jar.entries())) {
                        if (!e.getName().endsWith(".class")) continue;
                        try (InputStream in = jar.getInputStream(e)) { index.read(in.readAllBytes()); }
                    }
                }
            }
        }
        for (ShadowProvider provider : ServiceLoader.load(ShadowProvider.class)) {
            for (Map.Entry<String, String> e : provider.getShadows()) index.named.add(dots(e.getKey()));
            for (String target : provider.getShadowPickerMap().keySet()) index.named.add(dots(target));
        }
        return index;
    }

    int shadowCount() { return shadows.size(); }

    /** Whether a call of {@code name} (a method's original name, or __constructor__) of the class {@code className} (binary name) always links to the original. */
    boolean direct(String className, String name, boolean isNative) {
        String target = dots(className);
        Set<String> names;
        synchronized (shadowedNames) { names = shadowedNames.computeIfAbsent(target, this::namesOf); }
        if (names == ALL) return false;
        if (names.isEmpty() && !shadowsOf.containsKey(target)) return true;  // no shadow: every call links to the original, natives' stubs too
        return !isNative && !names.contains(name);
    }

    private static final Set<String> ALL = Collections.unmodifiableSet(new HashSet<>(Set.of("*")));

    private Set<String> namesOf(String target) {
        List<String> candidates = shadowsOf.get(target);
        if (candidates == null) return named.contains(target) ? ALL : Set.of();
        Set<String> names = new HashSet<>();
        for (String s : candidates) {
            for (String c = s; c != null && !c.equals("java/lang/Object"); ) {
                Shadow shadow = shadows.get(c);
                if (shadow == null) shadow = readShadow(c);
                if (shadow == null) return ALL;  // a superclass not on the class path: unknown
                if (c.equals(s) && !shadow.callThrough) return ALL;  // DO_NOTHING for every method it does not declare
                names.addAll(shadow.names);
                c = shadow.superName;
            }
        }
        return names;
    }

    /** A shadow's superclass that is not itself a shadow (no @Implements): read on demand. */
    private Shadow readShadow(String internalName) {
        try (InputStream in = ClassLoader.getSystemResourceAsStream(internalName + ".class")) {
            if (in == null) return null;
            Shadow s = parse(in.readAllBytes(), true);
            if (s != null) shadows.put(internalName, s);
            return s;
        } catch (IOException e) {
            return null;
        }
    }

    private void read(byte[] bytes) {
        ClassReader reader = new ClassReader(bytes);
        Shadow s = parse(bytes, false);
        if (s == null) return;
        // a class twice on the class path (the overlay's patched shadows, robolectric 0010 and 0011, and Robolectric_all.jar's): the loader takes the
        // first; both copies' names count (a replaced entry lost the patches' added methods: directcheck found them)
        Shadow first = shadows.putIfAbsent(reader.getClassName(), s);
        if (first != null) { first.names.addAll(s.names); return; }
        shadowsOf.computeIfAbsent(s.target, k -> new ArrayList<>()).add(reader.getClassName());
    }

    /** The class's shadow facts; null when it has no @Implements (unless any is set: a shadow's plain superclass). */
    private static Shadow parse(byte[] bytes, boolean any) {
        String[] target = {null};
        boolean[] callThrough = {true}, isShadow = {false};
        String[] superName = {null};
        Set<String> names = new HashSet<>();
        new ClassReader(bytes).accept(new ClassVisitor(Opcodes.ASM9) {
            @Override
            public void visit(int version, int access, String name, String signature, String superClass, String[] interfaces) {
                superName[0] = superClass;
            }

            @Override
            public AnnotationVisitor visitAnnotation(String desc, boolean visible) {
                if (!desc.equals(IMPLEMENTS)) return null;
                isShadow[0] = true;
                return new AnnotationVisitor(Opcodes.ASM9) {
                    @Override
                    public void visit(String key, Object value) {
                        if (key.equals("value") && value instanceof Type t && target[0] == null) target[0] = t.getClassName();
                        else if (key.equals("className") && value instanceof String s && !s.isEmpty()) target[0] = s;
                        else if (key.equals("callThroughByDefault") && value instanceof Boolean b) callThrough[0] = b;
                    }
                };
            }

            @Override
            public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
                if ((access & (Opcodes.ACC_PUBLIC | Opcodes.ACC_PROTECTED)) != 0) names.add(name);
                return new MethodVisitor(Opcodes.ASM9) {
                    @Override
                    public AnnotationVisitor visitAnnotation(String annotation, boolean visible) {
                        if (!annotation.equals(IMPLEMENTATION)) return null;
                        return new AnnotationVisitor(Opcodes.ASM9) {
                            @Override
                            public void visit(String key, Object value) {
                                if (key.equals("methodName") && value instanceof String s && !s.trim().isEmpty()) names.add(s.trim());
                            }
                        };
                    }
                };
            }
        }, ClassReader.SKIP_CODE | ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
        if (!isShadow[0] && !any) return null;
        if (isShadow[0] && target[0] == null) return any ? new Shadow("", callThrough[0], superName[0], names) : null;  // @Implements(Object) style: no target
        return new Shadow(target[0] == null ? "" : dots(target[0]), callThrough[0], superName[0], names);
    }

    private static String dots(String name) {
        return name.replace('$', '.');
    }
}
