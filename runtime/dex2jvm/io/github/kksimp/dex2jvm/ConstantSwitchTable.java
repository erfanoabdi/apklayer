package io.github.kksimp.dex2jvm;

import java.util.HashMap;
import java.util.Map;

/**
 * Rewrites an oversized string-lookup switch -- the R8 string-obfuscation
 * pattern `A00(I)Ljava/lang/String;` whose packed-switch has thousands of
 * `const-string; goto shared return-object` arms -- into a tiny dispatcher plus
 * one synthetic private static helper per 512 keys.
 *
 * Only the fallback path uses this, and only for a method that already told us
 * it was over 65535 bytes. Every offset, try range and debug position is
 * irrelevant here because the replacement owns the whole method body; callers
 * observe the same key-to-string mapping and nothing else.
 */
final class ConstantSwitchTable {
    private ConstantSwitchTable() {}

    private static final int CHUNK = 512;
    private static final String DESC = "(I)Ljava/lang/String;";

    static boolean rewrite(DexMethod method, DexCode code, ClassFileWriter.MethodWriter mw) {
        if (!method.isStatic() || !DESC.equals(method.descriptor())) return false;
        if (!code.tries().isEmpty()) return false;
        if (method.declaringClass().isInterface()) return false;
        DexFile dex = method.declaringClass().dex();
        Instruction[] decoded = DynamicAnalysisStrip.strip(
                InstructionDecoder.decode(code.insns()), dex, code, method);
        Shape shape = analyze(decoded, dex, code);
        if (shape == null) return false;

        ClassFileWriter owner = mw.owner;
        String base = "strtab$" + method.name().replace('<', '_').replace('>', '_')
                + "_" + Integer.toHexString(method.descriptor().hashCode());
        String[] names = new String[shape.chunks.size()];
        for (int i = 0; i < names.length; i++) {
            names[i] = uniqueMethodName(owner, method, base + "$" + i);
        }

        // Build helpers first; each is a plain static (I)String table lookup.
        CodeWriter[] helpers = new CodeWriter[names.length];
        StackMapWriter.Frame frame = new StackMapWriter.Frame(
                new StackMapWriter.VType[]{StackMapWriter.VType.INTEGER},
                new StackMapWriter.VType[0]);
        for (int ci = 0; ci < names.length; ci++) {
            Map.Entry<Integer, String[]> chunk = shape.chunks.get(ci);
            int low = chunk.getKey();
            String[] vals = chunk.getValue();
            int high = low + vals.length - 1;
            ClassFileWriter.MethodWriter hmw = owner.addMethod(
                    ClassFileWriter.ACC_PRIVATE | ClassFileWriter.ACC_STATIC
                            | ClassFileWriter.ACC_SYNTHETIC,
                    names[ci], DESC);
            CodeWriter hc = hmw.newCode();
            hc.op(CodeWriter.ILOAD_0);
            CodeWriter.Label dflt = hc.newLabel();
            CodeWriter.Label[] targets = new CodeWriter.Label[vals.length];
            for (int j = 0; j < targets.length; j++) targets[j] = hc.newLabel();
            hc.tableSwitch(low, high, dflt, targets);
            for (int j = 0; j < targets.length; j++) {
                hc.mark(targets[j]);
                hc.putFrame(targets[j], frame);
                hc.ldcString(vals[j]);
                hc.op(CodeWriter.ARETURN);
            }
            hc.mark(dflt);
            hc.putFrame(dflt, frame);
            hc.op(CodeWriter.ACONST_NULL);
            hc.op(CodeWriter.ARETURN);
            helpers[ci] = hc;
        }

        // Emit the small dispatcher as the method's new body.
        CodeWriter main = mw.newCode();
        CodeWriter.Label bad = main.newLabel();
        CodeWriter.Label[] chunkLabels = new CodeWriter.Label[names.length];
        main.op(CodeWriter.ILOAD_0);
        main.pushInt(shape.firstKey);
        main.jump(CodeWriter.IF_ICMPLT, bad);
        main.op(CodeWriter.ILOAD_0);
        main.pushInt(shape.lastKey);
        main.jump(CodeWriter.IF_ICMPGT, bad);
        main.op(CodeWriter.ILOAD_0);
        main.pushInt(shape.firstKey);
        main.op(CodeWriter.ISUB);
        main.pushInt(CHUNK);
        main.op(CodeWriter.IDIV);
        for (int i = 0; i < chunkLabels.length; i++) chunkLabels[i] = main.newLabel();
        main.tableSwitch(0, chunkLabels.length - 1, bad, chunkLabels);
        for (int i = 0; i < chunkLabels.length; i++) {
            main.mark(chunkLabels[i]);
            main.putFrame(chunkLabels[i], frame);
            main.op(CodeWriter.ILOAD_0);
            main.methodOp(CodeWriter.INVOKESTATIC, owner.thisName(), names[i], DESC, false);
            main.op(CodeWriter.ARETURN);
        }
        main.mark(bad);
        main.putFrame(bad, frame);
        main.ldcString(shape.defaultString);
        main.op(CodeWriter.ARETURN);

        for (int i = 0; i < names.length; i++) {
            if (helpers[i].measuredLength() > 65535) {
                throw new IllegalStateException("constant switch helper too large");
            }
        }
        return true;
    }

    private static String uniqueMethodName(ClassFileWriter owner, DexMethod method, String wanted) {
        java.util.Set<String> taken = new java.util.HashSet<>();
        for (DexMethod m : method.declaringClass().methods()) taken.add(m.name());
        String name = wanted;
        for (int k = 1; taken.contains(name); k++) name = wanted + "_" + k;
        return name;
    }

    private static final class Shape {
        int firstKey, lastKey;
        String defaultString;
        java.util.List<Map.Entry<Integer, String[]>> chunks;
    }

    private static Shape analyze(Instruction[] decoded, DexFile dex, DexCode code) {
        Map<Integer, Instruction> byAddr = new HashMap<>();
        Instruction sw = null;
        for (Instruction in : decoded) {
            if (in.isPayload()) continue;
            byAddr.put(in.address(), in);
            if (in.opcode() == 0x2b) {                 // packed-switch
                if (sw != null) return null;
                sw = in;
            }
        }
        if (sw == null) return null;
        int[] keys = sw.switchKeys();
        int[] targets = sw.switchTargets();
        if (keys == null || targets == null || keys.length != targets.length
                || keys.length < 256) return null;
        for (int i = 1; i < keys.length; i++) {
            if (keys[i] != keys[0] + i) return null;
        }

        int paramReg = code.registersSize() - 1;      // static (I) has insSize 1
        int swReg = sw.a();
        boolean sawMove = false;
        for (Instruction in : decoded) {
            if (in.isPayload() || in.address() >= sw.address()) continue;
            if (in.opcode() == 0x00) continue;         // original or synthetic nop
            if (in.opcode() == 0x01 || in.opcode() == 0x02 || in.opcode() == 0x03) {
                if (sawMove || in.a() != swReg || in.b() != paramReg) return null;
                sawMove = true;
                continue;
            }
            return null;
        }
        if (swReg != paramReg && !sawMove) return null;

        String deflt = resolveString(sw.nextAddress(), byAddr, dex);
        if (deflt == null) return null;
        String[] values = new String[keys.length];
        for (int i = 0; i < keys.length; i++) {
            String v = resolveString(targets[i], byAddr, dex);
            if (v == null) return null;
            values[i] = v;
        }

        // Walk every reachable instruction to reject a method with any other
        // side effect or branch we did not model.
        java.util.Set<Integer> seen = new java.util.HashSet<>();
        java.util.ArrayDeque<Integer> work = new java.util.ArrayDeque<>();
        work.add(decoded.length == 0 ? -1 : firstAddr(decoded));
        while (!work.isEmpty()) {
            int at = work.remove();
            if (at < 0 || !seen.add(at)) continue;
            Instruction in = byAddr.get(at);
            if (in == null) return null;
            int op = in.opcode();
            if (op == 0x00) {
                work.add(in.nextAddress());
            } else if (op == 0x01 || op == 0x02 || op == 0x03) {
                if (op == 0x00 || in.a() != swReg || in.b() != paramReg) return null;
                work.add(in.nextAddress());
            } else if (op == 0x1a || op == 0x1b) {     // const-string[/jumbo]
                work.add(in.nextAddress());
            } else if (op == 0x0a || op == 0x29 || op == 0x2a) { // goto
                work.add(in.target());
            } else if (op == 0x11) {                   // return-object
            } else if (op == 0x2b) {
                for (int t : targets) work.add(t);
                work.add(in.nextAddress());
            } else {
                return null;
            }
        }

        Shape s = new Shape();
        s.firstKey = keys[0];
        s.lastKey = keys[keys.length - 1];
        s.defaultString = deflt;
        s.chunks = new java.util.ArrayList<>();
        for (int start = 0; start < values.length; start += CHUNK) {
            int len = Math.min(CHUNK, values.length - start);
            String[] slice = new String[len];
            System.arraycopy(values, start, slice, 0, len);
            s.chunks.add(new java.util.AbstractMap.SimpleImmutableEntry<>(
                    keys[start], slice));
        }
        return s;
    }

    private static int firstAddr(Instruction[] decoded) {
        int best = Integer.MAX_VALUE;
        for (Instruction in : decoded) if (!in.isPayload() && in.address() < best) best = in.address();
        return best;
    }

    private static String resolveString(int start, Map<Integer, Instruction> byAddr, DexFile dex) {
        int at = start;
        String value = null;
        int reg = -1;
        for (int steps = 0; steps < 100000; steps++) {
            Instruction in = byAddr.get(at);
            if (in == null) return null;
            int op = in.opcode();
            if (op == 0x00) {
                at = in.nextAddress();
            } else if (op == 0x1a || op == 0x1b) {
                if (value != null) return null;
                reg = in.a();
                value = dex.string(in.index());
                if (value == null) return null;
                at = in.nextAddress();
            } else if (op == 0x0a || op == 0x29 || op == 0x2a) {
                at = in.target();
            } else if (op == 0x11) {
                return value != null && in.a() == reg ? value : null;
            } else {
                return null;
            }
        }
        return null;
    }
}
