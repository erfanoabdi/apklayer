#!/bin/sh
# dex2jvm: a static Class field whose value is only in the DEX static_values (R8 leaves it out of <clinit>) is set, with and without a <clinit>.
# The dex is written with the Android SDK's dexlib2 (cmdline-tools), as javac and d8 cannot produce it. Needs a JDK. Runs on the build host.
set -e
repo=$(cd "$(dirname "$0")/../.." && pwd); t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
lib=${ANDROID_HOME:-$HOME/Library/Android/sdk}/cmdline-tools/latest/lib/external/com
cp=$(find "$lib/android/tools/smali" "$lib/google/guava" -name '*.jar' | tr '\n' ':')
cat > "$t/Gen.java" <<'J'
import com.android.tools.smali.dexlib2.*;
import com.android.tools.smali.dexlib2.immutable.*;
import com.android.tools.smali.dexlib2.immutable.instruction.*;
import com.android.tools.smali.dexlib2.immutable.reference.*;
import com.android.tools.smali.dexlib2.immutable.value.ImmutableTypeEncodedValue;
import java.util.List;
public class Gen {
    static final String C = "Ljava/lang/Class;";
    static ImmutableField field(String cls, String name, String value) {
        return new ImmutableField(cls, name, C, 9, new ImmutableTypeEncodedValue(value), null, null);
    }
    static ImmutableMethod method(String cls, String name, int flags, List<? extends ImmutableInstruction> code) {
        return new ImmutableMethod(cls, name, List.of(), "V", flags, null, null, new ImmutableMethodImplementation(1, code, null, null));
    }
    static ImmutableClassDef cls(String name, List<ImmutableField> fields, List<ImmutableMethod> methods) {
        return new ImmutableClassDef(name, 1, "Ljava/lang/Object;", null, null, null, fields, methods);
    }
    public static void main(String[] a) throws Exception {
        var plain = cls("LPlain;", List.of(field("LPlain;", "A", "[Ljava/lang/String;"), field("LPlain;", "P", "I"), field("LPlain;", "T", "LPlain;")), List.of());
        // <clinit> copies T, so the value must be there before its first instruction
        var init = cls("LInit;", List.of(field("LInit;", "T", "LPlain;"), new ImmutableField("LInit;", "COPY", C, 9, null, null, null)),
            List.of(method("LInit;", "<clinit>", 0x10008, List.of(
                new ImmutableInstruction21c(Opcode.SGET_OBJECT, 0, new ImmutableFieldReference("LInit;", "T", C)),
                new ImmutableInstruction21c(Opcode.SPUT_OBJECT, 0, new ImmutableFieldReference("LInit;", "COPY", C)),
                new ImmutableInstruction10x(Opcode.RETURN_VOID)))));
        DexFileFactory.writeDexFile(a[0], new ImmutableDexFile(Opcodes.forApi(28), List.of(plain, init)));
    }
}
J
cat > "$t/Check.java" <<'J'
public class Check {
    public static void main(String[] a) throws Exception {
        String got = "";
        for (String f : new String[]{"Plain.A", "Plain.P", "Plain.T", "Init.T", "Init.COPY"}) {
            String[] n = f.split("\\.");
            got += Class.forName(n[0]).getField(n[1]).get(null) + ";";
        }
        String want = "class [Ljava.lang.String;;int;class Plain;class Plain;class Plain;";
        if (!got.equals(want)) throw new AssertionError(got);
        System.out.println("PASS static Class values");
    }
}
J
javac -nowarn -cp "$cp" -d "$t/g" "$t/Gen.java"
java -cp "$cp$t/g" Gen "$t/classes.dex"
javac -nowarn -d "$t/d2j" "$repo"/runtime/dex2jvm/io/github/kksimp/dex2jvm/*.java 2>/dev/null
java -cp "$t/d2j" io.github.kksimp.dex2jvm.Main "$t/classes.dex" "$t/out.jar" >/dev/null
javac -nowarn -d "$t/c" "$t/Check.java"
java -Xverify:all -cp "$t/out.jar:$t/c" Check
