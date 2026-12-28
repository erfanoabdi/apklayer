package apklayer.host;

import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;

/**
 * Generator ({@code JdkPatch outDir}) for the classes of java.base that Android's native libraries expect to be libcore's: the JVM runs with
 * {@code --patch-module java.base=outDir} (bin/apklayer). Chromium's JNI looks up {@code FileDescriptor.getOwnerId$()} and {@code getInt$()}; OpenJDK's FileDescriptor has neither.
 * Other libcore-only members (Thread.stop(Throwable), InetAddress.parseNumericAddress, ...) are copied from {@link JdkMembers}; apklayer.tools.JdkScan finds them.
 * Android's HttpURLConnection (OkHttp) follows a 301/302/303 of a POST as a GET also in streaming mode; OpenJDK's gives the redirect back (NewPipe's videos stayed black).
 * Android's ArrayList iterator ends after the list's size at its creation ({@code limit}), so a loop may remove the element it is on (DocumentsUI does, in the last one); OpenJDK's throws.
 */
public final class JdkPatch {
    private JdkPatch() {}

    public static void main(String[] args) throws Exception {
        byte[] original;
        try (InputStream in = Object.class.getResourceAsStream("/java/io/FileDescriptor.class")) { original = in.readAllBytes(); }
        ClassReader reader = new ClassReader(original);
        ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override public void visitEnd() {
                MethodVisitor owner = cv.visitMethod(Opcodes.ACC_PUBLIC, "getOwnerId$", "()J", null, null); // fdsan owner tags: never owned
                owner.visitCode(); owner.visitInsn(Opcodes.LCONST_0); owner.visitInsn(Opcodes.LRETURN); owner.visitMaxs(2, 1); owner.visitEnd();
                MethodVisitor get = cv.visitMethod(Opcodes.ACC_PUBLIC, "getInt$", "()I", null, null);
                get.visitCode(); get.visitVarInsn(Opcodes.ALOAD, 0); get.visitFieldInsn(Opcodes.GETFIELD, "java/io/FileDescriptor", "fd", "I"); get.visitInsn(Opcodes.IRETURN); get.visitMaxs(1, 1); get.visitEnd();
                MethodVisitor set = cv.visitMethod(Opcodes.ACC_PUBLIC, "setInt$", "(I)V", null, null);
                set.visitCode(); set.visitVarInsn(Opcodes.ALOAD, 0); set.visitVarInsn(Opcodes.ILOAD, 1); set.visitFieldInsn(Opcodes.PUTFIELD, "java/io/FileDescriptor", "fd", "I");
                set.visitInsn(Opcodes.RETURN); set.visitMaxs(2, 2); set.visitEnd();
                super.visitEnd();
            }
        }, 0);
        Path out = Path.of(args[0], "java/io/FileDescriptor.class");
        Files.createDirectories(out.getParent());
        Files.write(out, writer.toByteArray());
        arrayListIterator(Path.of(args[0], "java/util/ArrayList$Itr.class"));
        limitAdjusted("java/util/ArrayList$Itr", "remove", -1, Path.of(args[0], "java/util/ArrayList$Itr.class"));  // Android: remove() lowers limit
        limitAdjusted("java/util/ArrayList$ListItr", "add", 1, Path.of(args[0], "java/util/ArrayList$ListItr.class"));  // and ListIterator.add() raises it
        for (var target : TARGETS.entrySet()) withMembers(target.getKey(), target.getValue(), Path.of(args[0], target.getValue() + ".class"));
        streamingPostRedirect(Path.of(args[0], "sun/net/www/protocol/http/HttpURLConnection.class"));
        Files.writeString(Path.of(args[0], "apklayer-jdk"), Runtime.version().feature() + "\n");  // the JDK these classes were cut from: cli/env.cpp runs them on that major only
        JdkIdentityPatch.write(Path.of(args[0]));  // runtime identity: traces, threads, messages, hidden members
    }

    /** JdkMembers nested class -> the java.base class that receives its members. */
    static final java.util.Map<String, String> TARGETS = java.util.Map.ofEntries(
            java.util.Map.entry("Thread", "java/lang/Thread"), java.util.Map.entry("InetAddress", "java/net/InetAddress"),
            java.util.Map.entry("DateFormat", "java/text/DateFormat"), java.util.Map.entry("ECParameterSpec", "java/security/spec/ECParameterSpec"),
            java.util.Map.entry("ByteBuffer", "java/nio/ByteBuffer"), java.util.Map.entry("DatagramSocket", "java/net/DatagramSocket"),
            java.util.Map.entry("Cipher", "javax/crypto/Cipher"), java.util.Map.entry("Mac", "javax/crypto/Mac"),
            java.util.Map.entry("KeyAgreement", "javax/crypto/KeyAgreement"), java.util.Map.entry("Signature", "java/security/Signature"),
            java.util.Map.entry("Executable", "java/lang/reflect/Executable"));

    /** Copies the fields and methods (not the constructor) of JdkMembers$<name> into {@code target}, the nested class renamed to the target. */
    private static void withMembers(String name, String target, Path out) throws Exception {
        String template = "apklayer/host/JdkMembers$" + name;
        byte[] original, members;
        try (InputStream in = Object.class.getResourceAsStream("/" + target + ".class")) { original = in.readAllBytes(); }
        try (InputStream in = JdkPatch.class.getResourceAsStream("/" + template + ".class")) { members = in.readAllBytes(); }
        ClassReader reader = new ClassReader(original);
        ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override public void visitEnd() {
                ClassVisitor copy = new ClassVisitor(Opcodes.ASM9) {
                    @Override public org.objectweb.asm.FieldVisitor visitField(int a, String n, String d, String s, Object v) { return writer.visitField(a, n, d, s, v); }
                    @Override public MethodVisitor visitMethod(int a, String n, String d, String s, String[] e) { return n.equals("<init>") ? null : writer.visitMethod(a, n, d, s, e); }
                };
                new ClassReader(members).accept(new org.objectweb.asm.commons.ClassRemapper(copy, new org.objectweb.asm.commons.SimpleRemapper(template, target)), 0);
                super.visitEnd();
            }
        }, 0);
        Files.createDirectories(out.getParent());
        Files.write(out, writer.toByteArray());
    }

    /** Before every return of {@code method}: {@code limit += delta} (the class read from the patch dir when it is already there, else from the JDK). */
    private static void limitAdjusted(String owner, String method, int delta, Path out) throws Exception {
        byte[] original;
        if (Files.exists(out)) original = Files.readAllBytes(out);
        else try (InputStream in = Object.class.getResourceAsStream("/" + owner + ".class")) { original = in.readAllBytes(); }
        ClassReader reader = new ClassReader(original);
        ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS | ClassWriter.COMPUTE_FRAMES);
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
                MethodVisitor next = super.visitMethod(access, name, descriptor, signature, exceptions);
                if (!name.equals(method)) return next;
                return new MethodVisitor(Opcodes.ASM9, next) {
                    @Override public void visitInsn(int opcode) {
                        if (opcode == Opcodes.RETURN) {
                            mv.visitVarInsn(Opcodes.ALOAD, 0); mv.visitInsn(Opcodes.DUP); mv.visitFieldInsn(Opcodes.GETFIELD, "java/util/ArrayList$Itr", "limit", "I");
                            mv.visitInsn(delta > 0 ? Opcodes.ICONST_1 : Opcodes.ICONST_M1); mv.visitInsn(Opcodes.IADD); mv.visitFieldInsn(Opcodes.PUTFIELD, "java/util/ArrayList$Itr", "limit", "I");
                        }
                        super.visitInsn(opcode);
                    }
                };
            }
        }, 0);
        Files.createDirectories(out.getParent());
        Files.write(out, writer.toByteArray());
    }

    /** First thing in followRedirect0(location, code, url): a POST redirected with 301..303 is no longer streaming (its body goes with the method). */
    private static void streamingPostRedirect(Path out) throws Exception {
        String type = "sun/net/www/protocol/http/HttpURLConnection", base = "java/net/HttpURLConnection";
        byte[] original;
        try (InputStream in = Object.class.getResourceAsStream("/" + type + ".class")) { original = in.readAllBytes(); }
        ClassReader reader = new ClassReader(original);
        ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
        boolean[] found = {false};
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
                MethodVisitor next = super.visitMethod(access, name, descriptor, signature, exceptions);
                if (!name.equals("followRedirect0") || !descriptor.equals("(Ljava/lang/String;ILjava/net/URL;)Z")) return next;
                found[0] = true;
                return new MethodVisitor(Opcodes.ASM9, next) {
                    @Override public void visitCode() {
                        super.visitCode();
                        org.objectweb.asm.Label keep = new org.objectweb.asm.Label();
                        mv.visitLdcInsn("POST"); mv.visitVarInsn(Opcodes.ALOAD, 0); mv.visitFieldInsn(Opcodes.GETFIELD, type, "method", "Ljava/lang/String;");
                        mv.visitMethodInsn(Opcodes.INVOKEVIRTUAL, "java/lang/String", "equals", "(Ljava/lang/Object;)Z", false); mv.visitJumpInsn(Opcodes.IFEQ, keep);
                        mv.visitVarInsn(Opcodes.ILOAD, 2); mv.visitIntInsn(Opcodes.SIPUSH, 303); mv.visitJumpInsn(Opcodes.IF_ICMPGT, keep);
                        mv.visitVarInsn(Opcodes.ALOAD, 0); mv.visitInsn(Opcodes.ICONST_M1); mv.visitFieldInsn(Opcodes.PUTFIELD, base, "fixedContentLength", "I");
                        mv.visitVarInsn(Opcodes.ALOAD, 0); mv.visitLdcInsn(-1L); mv.visitFieldInsn(Opcodes.PUTFIELD, base, "fixedContentLengthLong", "J");
                        mv.visitVarInsn(Opcodes.ALOAD, 0); mv.visitInsn(Opcodes.ICONST_M1); mv.visitFieldInsn(Opcodes.PUTFIELD, base, "chunkLength", "I");
                        mv.visitLabel(keep);
                        mv.visitFrame(Opcodes.F_SAME, 0, null, 0, null);
                    }
                };
            }
        }, 0);
        if (!found[0]) throw new IllegalStateException(type + ".followRedirect0 not found in this JDK");
        Files.createDirectories(out.getParent());
        Files.write(out, writer.toByteArray());
    }

    private static void arrayListIterator(Path out) throws Exception {
        byte[] original;
        try (InputStream in = Object.class.getResourceAsStream("/java/util/ArrayList$Itr.class")) { original = in.readAllBytes(); }
        ClassReader reader = new ClassReader(original);
        ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS | ClassWriter.COMPUTE_FRAMES);
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override public void visitEnd() { cv.visitField(Opcodes.ACC_PROTECTED, "limit", "I", null, null).visitEnd(); super.visitEnd(); }
            @Override public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
                MethodVisitor next = super.visitMethod(access, name, descriptor, signature, exceptions);
                if (name.equals("hasNext") && descriptor.equals("()Z")) { // cursor < limit
                    next.visitCode();
                    org.objectweb.asm.Label no = new org.objectweb.asm.Label();
                    next.visitVarInsn(Opcodes.ALOAD, 0); next.visitFieldInsn(Opcodes.GETFIELD, "java/util/ArrayList$Itr", "cursor", "I");
                    next.visitVarInsn(Opcodes.ALOAD, 0); next.visitFieldInsn(Opcodes.GETFIELD, "java/util/ArrayList$Itr", "limit", "I");
                    next.visitJumpInsn(Opcodes.IF_ICMPGE, no);
                    next.visitInsn(Opcodes.ICONST_1); next.visitInsn(Opcodes.IRETURN);
                    next.visitLabel(no); next.visitInsn(Opcodes.ICONST_0); next.visitInsn(Opcodes.IRETURN);
                    next.visitMaxs(2, 1); next.visitEnd();
                    return null;
                }
                if (name.equals("<init>")) return new MethodVisitor(Opcodes.ASM9, next) { // after the super call: limit = outer.size
                    @Override public void visitMethodInsn(int opcode, String owner, String method, String desc, boolean itf) {
                        super.visitMethodInsn(opcode, owner, method, desc, itf);
                        if (opcode == Opcodes.INVOKESPECIAL && owner.equals("java/lang/Object") && method.equals("<init>")) {
                            mv.visitVarInsn(Opcodes.ALOAD, 0);
                            mv.visitVarInsn(Opcodes.ALOAD, 0); mv.visitFieldInsn(Opcodes.GETFIELD, "java/util/ArrayList$Itr", "this$0", "Ljava/util/ArrayList;");
                            mv.visitFieldInsn(Opcodes.GETFIELD, "java/util/ArrayList", "size", "I");
                            mv.visitFieldInsn(Opcodes.PUTFIELD, "java/util/ArrayList$Itr", "limit", "I");
                        }
                    }
                };
                return next;
            }
        }, 0);
        Files.createDirectories(out.getParent());
        Files.write(out, writer.toByteArray());
    }
}
