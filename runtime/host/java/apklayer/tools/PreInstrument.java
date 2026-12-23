package apklayer.tools;

import java.io.BufferedOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.lang.reflect.Method;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.Collections;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.jar.JarEntry;
import java.util.jar.JarFile;
import java.util.jar.JarOutputStream;
import java.util.zip.CRC32;
import java.util.zip.ZipEntry;
import org.robolectric.interceptors.AndroidInterceptors;
import org.robolectric.internal.bytecode.ClassDetails;
import org.robolectric.internal.bytecode.ClassNodeProvider;
import org.robolectric.internal.bytecode.InstrumentationConfiguration;
import org.robolectric.internal.bytecode.Interceptors;
import org.robolectric.simulator.SandboxBuilder;

/**
 * Instruments the framework jar ahead of time, so the app JVMs' sandbox loader finds every class already instrumented (Robolectric skips classes
 * that carry its ShadowedObject marker) instead of rewriting ~3600 of them with ASM on every start. Robolectric's own preinstrumented/JarInstrumentor,
 * except that the configuration is the one the app JVM's sandbox uses (the simulator SandboxBuilder's, with the same interceptors), so the bytes
 * equal what the sandbox loader would produce; a class the instrumentor rejects stays as it is (the loader then instruments it, as before).
 * The classes are instrumented on every core (OrderedWork; one instrumentor and node cache for all, as the sandbox loader's threads share
 * theirs) and written in the input's order. Unlike the sandbox loader, a delegator of a method no shadow can take calls its original directly
 * (DirectCallInstrumentor): the framework jar must be on the class path (ShadowIndex: the host's shadow provider names framework classes).
 *
 * <p>Usage (runtime/android-all-instrumented/meson.build): java -cp overlay.jar:host-classes.jar:sim-classes:Robolectric_all.jar:<in.jar> apklayer.tools.PreInstrument <in.jar> <out.jar>
 */
public final class PreInstrument {
    public static void main(String[] args) throws Exception {
        long t0 = System.nanoTime();
        Method build = SandboxBuilder.class.getDeclaredMethod("buildInstrumentationConfiguration", Interceptors.class);
        build.setAccessible(true);
        InstrumentationConfiguration config = (InstrumentationConfiguration) build.invoke(SandboxBuilder.newBuilder(), new Interceptors(AndroidInterceptors.all()));
        // apklayer: delegators of methods no shadow can take call their original directly (DirectCallInstrumentor, ShadowIndex)
        ShadowIndex shadows = ShadowIndex.scan(Path.of(args[0]));
        // APKLAYER_PREINSTRUMENT_DIRECT=0: every delegator through invokedynamic, as the sandbox loader makes them (comparisons, a suspected direct call)
        DirectCallInstrumentor instrumentor = new DirectCallInstrumentor(shadows, !"0".equals(System.getenv("APKLAYER_PREINSTRUMENT_DIRECT")));
        Path out = Path.of(args[1]), partial = Path.of(args[1] + ".partial");
        AtomicInteger instrumented = new AtomicInteger(), kept = new AtomicInteger();
        try (JarFile in = new JarFile(args[0]);
             Counting written = new Counting(new BufferedOutputStream(Files.newOutputStream(partial), 1 << 20));
             JarOutputStream jar = new JarOutputStream(written)) {
            ClassNodeProvider provider = new ClassNodeProvider() {
                @Override
                protected byte[] getClassBytes(String name) throws ClassNotFoundException { return classBytes(in, name); }
            };
            OrderedWork.forEach(Collections.list(in.entries()), entry -> {
                String name = entry.getName();
                byte[] bytes;
                try (InputStream data = in.getInputStream(entry)) { bytes = data.readAllBytes(); }
                if (name.endsWith(".class")) {
                    ClassDetails details = new ClassDetails(bytes);
                    if (config.shouldInstrument(details)) {
                        try {
                            bytes = instrumentor.instrument(details, config, provider);
                            instrumented.incrementAndGet();
                        } catch (RuntimeException rejected) {
                            System.err.println("PreInstrument: left " + name + " to the sandbox loader: " + rejected);
                            kept.incrementAndGet();
                        }
                    }
                }
                JarEntry copy = new JarEntry(name);
                copy.setTime(entry.getTime());
                // stored, not deflated: the sandbox loader reads ~40 MB of classes per start, ~0.1 s of inflating (the jar grows from ~190 to ~440 MB)
                CRC32 crc = new CRC32();
                crc.update(bytes);
                copy.setMethod(ZipEntry.STORED);
                copy.setSize(bytes.length);
                copy.setCompressedSize(bytes.length);
                copy.setCrc(crc.getValue());
                return java.util.Map.entry(copy, bytes);
            }, made -> {
                jar.closeEntry();
                if (!made.getKey().getName().endsWith(".class")) align(made.getKey(), written.count);
                jar.putNextEntry(made.getKey());
                jar.write(made.getValue());
            });
        }
        Files.move(partial, out, StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
        System.out.printf("PreInstrument: %d classes instrumented, %d left as they are, %d shadow classes, %d delegators call their original directly, %d through invokedynamic, %.1f s -> %s%n",
                instrumented.get(), kept.get(), shadows.shadowCount(), instrumentor.direct.get(), instrumentor.dynamic.get(), (System.nanoTime() - t0) / 1e9, out);
    }

    /**
     * Pads an entry whose local header starts at offset so that its data starts at a multiple of 4, as zipalign does: AssetManager maps a stored, aligned
     * resources.arsc from the file and copies any other to the heap, 20 MB of the framework's in every JVM.
     */
    private static void align(JarEntry entry, long offset) {
        long data = offset + 30 + entry.getName().getBytes(java.nio.charset.StandardCharsets.UTF_8).length + 4;
        int padding = (int) (-data & 3);
        entry.setExtra(java.util.Arrays.copyOf(new byte[] {0x35, (byte) 0xd9, (byte) padding, 0}, 4 + padding));  // field 0xd935: Android's alignment padding
    }

    private static final class Counting extends java.io.FilterOutputStream {
        long count;
        Counting(java.io.OutputStream out) { super(out); }
        @Override public void write(int b) throws IOException { out.write(b); count++; }
        @Override public void write(byte[] b, int off, int len) throws IOException { out.write(b, off, len); count += len; }
    }

    /** A class of the jar, else of the JDK (the hierarchy the instrumentor computes frames against). */
    private static byte[] classBytes(JarFile jar, String className) throws ClassNotFoundException {
        String file = className.replace('.', '/') + ".class";
        ZipEntry entry = jar.getEntry(file);
        try (InputStream data = entry != null ? jar.getInputStream(entry) : ClassLoader.getSystemResourceAsStream(file)) {
            if (data == null) throw new ClassNotFoundException(className);
            return data.readAllBytes();
        } catch (IOException e) {
            throw new ClassNotFoundException(className, e);
        }
    }
}
