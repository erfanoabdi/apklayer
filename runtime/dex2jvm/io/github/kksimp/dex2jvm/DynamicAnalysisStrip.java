package io.github.kksimp.dex2jvm;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/**
 * Removes Redex DynamicAnalysis instrumentation from a method before translation.
 *
 * <p>Instagram's APK is built with Redex's dynamic-analysis instrumentation:
 * every basic block calls static void methods on
 * {@code com/facebook/redex/dynamicanalysis/DynamicAnalysis}, with a large
 * register-shuffling argument setup around each call. Those calls only update
 * profiling counters, so for a JVM that cannot run them they are dead overhead --
 * and in big methods the setup alone is what pushes the translated body over
 * the JVM's 65535-byte code_length cap (JVMS 4.9.1). Both the DynamicAnalysis
 * calls and the now-dead pure instructions feeding them are replaced in-place by
 * synthetic NOP-like instructions of the SAME address and size. Every DEX offset,
 * branch target, try range, handler and debug position therefore stays valid
 * without re-encoding the method.
 */
final class DynamicAnalysisStrip {
    private DynamicAnalysisStrip() {}

    static final boolean ENABLED = true;
    private static final String DA = "com/facebook/redex/dynamicanalysis/DynamicAnalysis";
    private static final ThreadLocal<Boolean> ARMED = ThreadLocal.withInitial(() -> false);

    static boolean arm(boolean on) {
        boolean was = ARMED.get();
        ARMED.set(on && ENABLED);
        return was;
    }

    static boolean armed() { return ARMED.get(); }

    /** Replaces DA calls and their dead pure setup with NOP-like instructions
     *  at the same addresses/sizes. Returns the input array when nothing was
     *  stripped or stripping is not armed. */
    static Instruction[] strip(Instruction[] decoded, DexFile dex, DexCode code, DexMethod method) {
        if (!armed() || decoded.length == 0) return decoded;
        final int nDecoded = decoded.length;
        List<Instruction> codeInsns = new ArrayList<>(nDecoded);
        int[] decodedPos = new int[nDecoded];
        for (int i = 0; i < nDecoded; i++) {
            Instruction in = decoded[i];
            if (in.isPayload()) continue;
            decodedPos[codeInsns.size()] = i;
            codeInsns.add(in);
        }
        int n = codeInsns.size();
        if (n == 0) return decoded;

        boolean[] removed = new boolean[n];
        boolean any = false;
        for (int i = 0; i < n; i++) {
            Instruction in = codeInsns.get(i);
            if (!isDaCall(in, dex)) continue;
            if (i + 1 < n && codeInsns.get(i + 1).isMoveResult()) continue;
            removed[i] = true;
            any = true;
        }
        if (!any) return decoded;
        // a try range must keep something that can throw: without it the handler is unreachable and the emitted frames break
        for (DexCode.Try t : code.tries()) {
            int lo = lowerBound(codeInsns, t.startAddress()), hi = lowerBound(codeInsns, t.endAddress());
            boolean throwing = false;
            for (int k = lo; k < hi; k++) {
                int op = codeInsns.get(k).opcode();
                throwing |= !removed[k] && Opcodes.canThrow(op) && TypeInference.familyOf(op) != TypeInference.F_CONST_STRING;
            }
            if (!throwing) for (int k = lo; k < hi; k++) removed[k] = false;
        }

        int regs = code.registersSize();
        int words = Math.max(1, (regs + 63) / 64);
        int[] addrToIdx = new int[Math.max(1, code.insnsSize())];
        Arrays.fill(addrToIdx, -1);
        for (int i = 0; i < n; i++) {
            int addr = codeInsns.get(i).address();
            if (addr >= 0 && addr < addrToIdx.length) addrToIdx[addr] = i;
        }

        // Normal control-flow successors.
        int[] fall = new int[n];
        int[][] succ = new int[n][];
        for (int i = 0; i < n; i++) {
            Instruction in = codeInsns.get(i);
            int nextAddr = in.address() + in.size();
            fall[i] = nextAddr < addrToIdx.length ? addrToIdx[nextAddr] : -1;
            List<Integer> ss = new ArrayList<>(4);
            if (in.isUnconditionalBranch()) {
                addTarget(ss, addrToIdx, in.target());
            } else if (in.isSwitch()) {
                int[] st = in.switchTargets();
                if (st != null) for (int t : st) addTarget(ss, addrToIdx, t);
                if (in.canContinue()) addTarget(ss, addrToIdx, nextAddr);
            } else if (in.isBranch()) {
                addTarget(ss, addrToIdx, in.target());
                if (in.canContinue()) addTarget(ss, addrToIdx, nextAddr);
            } else if (in.canContinue()) {
                addTarget(ss, addrToIdx, nextAddr);
            }
            if (!ss.isEmpty()) {
                int[] a = new int[ss.size()];
                for (int k = 0; k < a.length; k++) a[k] = ss.get(k);
                succ[i] = a;
            }
        }

        // Exception edges: every instruction covered by a try_item can enter
        // each of its handlers (a conservative superset while DCE is planning).
        int[][] exSucc = new int[n][];
        for (DexCode.Try t : code.tries()) {
            int lo = lowerBound(codeInsns, t.startAddress());
            for (int k = lo; k < n && codeInsns.get(k).address() < t.endAddress(); k++) {
                for (DexCode.Handler h : t.handlers()) {
                    int ha = h.address();
                    int hi = ha >= 0 && ha < addrToIdx.length ? addrToIdx[ha] : -1;
                    if (hi >= 0) exSucc[k] = appendEdge(exSucc[k], hi);
                }
            }
        }

        // Register uses/defs per instruction, as bitsets.
        long[] use = new long[n * words];
        long[] def = new long[n * words];
        boolean[] pure = new boolean[n];
        boolean[] hasDef = new boolean[n];
        for (int i = 0; i < n; i++) {
            Instruction in = codeInsns.get(i);
            pure[i] = isRemovablePure(in);
            annotate(in, i, words, regs, use, def, hasDef);
        }

        // Iterate dead-def elimination to a fixpoint. DA calls start removed;
        // a pure instruction whose destination registers are all dead after it
        // is removed too (which can make its own inputs dead in the next round).
        boolean changed;
        do {
            long[] liveIn = new long[n * words];
            boolean livenessChanged;
            do {
                livenessChanged = false;
                for (int i = n - 1; i >= 0; i--) {
                    long[] out = new long[words];
                    // a throwing instruction has not written its destination on the handler edge, so handler
                    // liveness is not killed by def
                    long[] thrown = new long[words];
                    if (removed[i]) {
                        if (fall[i] >= 0) orInto(out, liveIn, fall[i] * words, words);
                    } else {
                        int[] ss = succ[i];
                        if (ss != null) for (int s : ss) orInto(out, liveIn, s * words, words);
                        int[] es = exSucc[i];
                        if (es != null) for (int e : es) orInto(thrown, liveIn, e * words, words);
                    }
                    int base = i * words;
                    for (int w = 0; w < words; w++) {
                        long nv = removed[i] ? out[w]
                                : (use[base + w] | (out[w] & ~def[base + w]) | thrown[w]);
                        if (nv != liveIn[base + w]) {
                            liveIn[base + w] = nv;
                            livenessChanged = true;
                        }
                    }
                }
            } while (livenessChanged);

            changed = false;
            long[] out = new long[words];
            for (int i = 0; i < n; i++) {
                if (removed[i] || !pure[i] || !hasDef[i]) continue;
                Arrays.fill(out, 0L);
                int[] ss = succ[i];
                if (ss != null) for (int s : ss) orInto(out, liveIn, s * words, words);
                int[] es = exSucc[i];
                if (es != null) for (int e : es) orInto(out, liveIn, e * words, words);
                int base = i * words;
                boolean dead = true;
                for (int w = 0; w < words; w++) {
                    if ((def[base + w] & out[w]) != 0) { dead = false; break; }
                }
                if (dead) {
                    removed[i] = true;
                    changed = true;
                }
            }
        } while (changed);

        Instruction[] out = decoded.clone();
        for (int i = 0; i < n; i++) {
            if (!removed[i]) continue;
            Instruction in = codeInsns.get(i);
            out[decodedPos[i]] = Instruction.nopLike(in.address(), in.size());
        }
        return out;
    }

    private static boolean isDaCall(Instruction in, DexFile dex) {
        if (!in.isInvoke()) return false;
        int fam = TypeInference.familyOf(in.opcode());
        if (fam != TypeInference.F_INVOKE_STATIC) return false;
        DexFile.MethodRef ref;
        try {
            ref = dex.methodRef(in.index());
        } catch (RuntimeException e) {
            return false;
        }
        return ref != null && DA.equals(ref.declaringClassName())
                && "V".equals(ref.proto().returnType());
    }

    private static boolean isRemovablePure(Instruction in) {
        int op = in.opcode();
        int fam = TypeInference.familyOf(op);
        switch (fam) {
            case TypeInference.F_MOVE:
            case TypeInference.F_MOVE_WIDE:
            case TypeInference.F_CONST32:
            case TypeInference.F_CONST64:
            case TypeInference.F_CONST_STRING:
            case TypeInference.F_CMP:
            case TypeInference.F_UNARY_OP:
            case TypeInference.F_BINARY_OP:
            case TypeInference.F_BINARY_OP_CONST:
            case TypeInference.F_CONST_METHOD_HANDLE:
            case TypeInference.F_CONST_METHOD_TYPE:
                // const-string is flagged kThrow for malformed/unresolvable
                // strings; valid DEX resolves its literal without side effects.
                return fam == TypeInference.F_CONST_STRING || !Opcodes.canThrow(op);
            default:
                return false;
        }
    }

    private static void annotate(Instruction in, int i, int words, int regs,
                                 long[] use, long[] def, boolean[] hasDef) {
        int op = in.opcode();
        int fam = TypeInference.familyOf(op);
        boolean wA = in.isWideA(), wB = in.isWideB(), wC = in.isWideC();
        int base = i * words;
        switch (fam) {
            case TypeInference.F_NOP:
            case TypeInference.F_GOTO:
                break;
            case TypeInference.F_MOVE:
            case TypeInference.F_MOVE_WIDE:
                markDef(def, base, in.a(), wA, regs, words, hasDef, i);
                markUse(use, base, in.b(), wB, regs, words);
                break;
            case TypeInference.F_MOVE_RESULT:
                markDef(def, base, in.a(), wA, regs, words, hasDef, i);
                break;
            case TypeInference.F_RETURN:
                if (op != 0x0e) markUse(use, base, in.a(), wA, regs, words);
                break;
            case TypeInference.F_CONST32:
            case TypeInference.F_CONST64:
            case TypeInference.F_CONST_STRING:
            case TypeInference.F_CONST_CLASS:
            case TypeInference.F_CONST_METHOD_HANDLE:
            case TypeInference.F_CONST_METHOD_TYPE:
                markDef(def, base, in.a(), wA, regs, words, hasDef, i);
                break;
            case TypeInference.F_MONITOR_ENTER:
            case TypeInference.F_MONITOR_EXIT:
            case TypeInference.F_CHECK_CAST:
            case TypeInference.F_THROW:
            case TypeInference.F_SWITCH:
            case TypeInference.F_IFZ:
            case TypeInference.F_FILL_ARRAY_DATA:
                markUse(use, base, in.a(), false, regs, words);
                break;
            case TypeInference.F_INSTANCE_OF:
            case TypeInference.F_ARRAY_LEN:
            case TypeInference.F_NEW_ARRAY:
                markDef(def, base, in.a(), false, regs, words, hasDef, i);
                markUse(use, base, in.b(), false, regs, words);
                break;
            case TypeInference.F_NEW_INSTANCE:
            case TypeInference.F_STATIC_GET:
                markDef(def, base, in.a(), wA, regs, words, hasDef, i);
                break;
            case TypeInference.F_STATIC_PUT:
                markUse(use, base, in.a(), wA, regs, words);
                break;
            case TypeInference.F_FILLED_NEW_ARRAY:
                for (int r : in.argRegisters()) markUse(use, base, r, false, regs, words);
                break;
            case TypeInference.F_CMP:
                markDef(def, base, in.a(), false, regs, words, hasDef, i);
                markUse(use, base, in.b(), wB, regs, words);
                markUse(use, base, in.c(), wC, regs, words);
                break;
            case TypeInference.F_IF:
                markUse(use, base, in.a(), false, regs, words);
                markUse(use, base, in.b(), false, regs, words);
                break;
            case TypeInference.F_ARRAY_GET:
                markDef(def, base, in.a(), wA, regs, words, hasDef, i);
                markUse(use, base, in.b(), false, regs, words);
                markUse(use, base, in.c(), false, regs, words);
                break;
            case TypeInference.F_ARRAY_PUT:
                markUse(use, base, in.a(), wA, regs, words);
                markUse(use, base, in.b(), false, regs, words);
                markUse(use, base, in.c(), false, regs, words);
                break;
            case TypeInference.F_INSTANCE_GET:
                markDef(def, base, in.a(), wA, regs, words, hasDef, i);
                markUse(use, base, in.b(), false, regs, words);
                break;
            case TypeInference.F_INSTANCE_PUT:
                markUse(use, base, in.a(), wA, regs, words);
                markUse(use, base, in.b(), false, regs, words);
                break;
            case TypeInference.F_INVOKE_VIRTUAL:
            case TypeInference.F_INVOKE_SUPER:
            case TypeInference.F_INVOKE_DIRECT:
            case TypeInference.F_INVOKE_STATIC:
            case TypeInference.F_INVOKE_INTERFACE:
            case TypeInference.F_INVOKE_CUSTOM:
            case TypeInference.F_INVOKE_POLYMORPHIC:
                for (int r : in.argRegisters()) markUse(use, base, r, false, regs, words);
                break;
            case TypeInference.F_UNARY_OP:
                markDef(def, base, in.a(), wA, regs, words, hasDef, i);
                markUse(use, base, in.b(), wB, regs, words);
                break;
            case TypeInference.F_BINARY_OP:
                markDef(def, base, in.a(), wA, regs, words, hasDef, i);
                if (op >= 0xb0 && op <= 0xcf) {
                    markUse(use, base, in.a(), wA, regs, words);
                    markUse(use, base, in.b(), wB, regs, words);
                } else {
                    markUse(use, base, in.b(), wB, regs, words);
                    markUse(use, base, in.c(), wC, regs, words);
                }
                break;
            case TypeInference.F_BINARY_OP_CONST:
                markDef(def, base, in.a(), wA, regs, words, hasDef, i);
                markUse(use, base, in.b(), wB, regs, words);
                break;
            default:
                for (int r = 0; r < in.argCount(); r++) {
                    markUse(use, base, in.argRegisters()[r], true, regs, words);
                }
                markUse(use, base, in.a(), true, regs, words);
                markUse(use, base, in.b(), true, regs, words);
                markUse(use, base, in.c(), true, regs, words);
                break;
        }
    }

    private static void markUse(long[] mask, int base, int reg, boolean wide, int regs, int words) {
        setBit(mask, base, reg, regs, words);
        if (wide) setBit(mask, base, reg + 1, regs, words);
    }

    private static void markDef(long[] mask, int base, int reg, boolean wide, int regs, int words,
                                boolean[] hasDef, int idx) {
        setBit(mask, base, reg, regs, words);
        if (wide) setBit(mask, base, reg + 1, regs, words);
        hasDef[idx] = true;
    }

    private static void setBit(long[] mask, int base, int reg, int regs, int words) {
        if (reg < 0 || reg >= regs) return;
        mask[base + (reg >>> 6)] |= 1L << (reg & 63);
    }

    private static void orInto(long[] dst, long[] src, int srcBase, int words) {
        for (int w = 0; w < words; w++) dst[w] |= src[srcBase + w];
    }

    private static void addTarget(List<Integer> ss, int[] addrToIdx, int addr) {
        if (addr >= 0 && addr < addrToIdx.length) {
            int idx = addrToIdx[addr];
            if (idx >= 0) ss.add(idx);
        }
    }

    private static int lowerBound(List<Instruction> list, int address) {
        int lo = 0, hi = list.size();
        while (lo < hi) {
            int mid = (lo + hi) >>> 1;
            if (list.get(mid).address() < address) lo = mid + 1;
            else hi = mid;
        }
        return lo;
    }

    private static int[] appendEdge(int[] old, int edge) {
        if (old == null) return new int[]{edge};
        for (int x : old) if (x == edge) return old;
        int[] out = Arrays.copyOf(old, old.length + 1);
        out[old.length] = edge;
        return out;
    }
}
