#!/bin/sh
# dex2jvm: large fill-array-data tables (WhatsApp's X/08m.A02 did not fit one JVM method) are filled by helpers with the right values.
# Also: constant-store elision (the rescue for oversize methods, WhatsApp's X/JAk.A04) forced on, on branchy loops whose output
# must be the plain JVM's.
# Needs a JDK and d8 (D8=, else the newest Android SDK build-tools). Runs on the build host.
set -e
repo=$(cd "$(dirname "$0")/../.." && pwd); t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
D8=${D8:-$(ls -d "${ANDROID_HOME:-$HOME/Library/Android/sdk}"/build-tools/*/d8 | tail -1)}
python3 - "$t/Fill.java" <<'P'
import sys
def table(t, name, n, f): return 'static %s[] %s() { return new %s[] {%s}; }\n' % (t, name, t, ','.join(f(i) for i in range(n)))
open(sys.argv[1], 'w').write('public class Fill {\n' + table('int', 'ints', 6000, lambda i: str(i * 100003 - 1)) + table('long', 'longs', 3000, lambda i: '%dL' % (i * 9999999967)) +
    table('double', 'doubles', 1500, lambda i: '%d.5' % i) + '''public static void main(String[] a) {
  int[] is = ints(); long[] ls = longs(); double[] ds = doubles();
  for (int i = 0; i < is.length; i++) if (is[i] != i * 100003 - 1) throw new AssertionError("int " + i);
  for (int i = 0; i < ls.length; i++) if (ls[i] != i * 9999999967L) throw new AssertionError("long " + i);
  for (int i = 0; i < ds.length; i++) if (ds[i] != i + 0.5) throw new AssertionError("double " + i);
  System.out.println("PASS " + is.length + " " + ls.length + " " + ds.length); } }''')
P
javac -nowarn --release 17 -d "$t/c" "$t/Fill.java"
"$D8" --output "$t" "$t/c/Fill.class"
javac -nowarn -d "$t/d2j" "$repo"/runtime/dex2jvm/io/github/kksimp/dex2jvm/*.java 2>/dev/null
java -cp "$t/d2j" io.github.kksimp.dex2jvm.Main "$t/classes.dex" "$t/out.jar" >/dev/null
unzip -p "$t/out.jar" Fill.class | grep -qa 'fill\$' || { echo "FAIL: no fill helpers"; exit 1; }
java -Xverify:all -cp "$t/out.jar" Fill

cat > "$t/Consts.java" <<'J'
public class Consts {
  static float f(float x, int i) { return x * 31 + i; }
  static double run(int n) {
    double acc = 0; int k = 7; float g = 1.5f; long w = 3; Object o = null;
    for (int i = 0; i < n; i++) {
      switch (i % 5) {
        case 0: k = 4543; g = 4543f; break;
        case 1: k = 100000; if (i > 7) g = 2.25f; else w = 1234567890123L; break;
        case 2: g = f(g % 1000, k); k = 12345; o = "s"; break;
        case 3: k = 0; g = 0; o = null; break;
        default: w = k > 0 ? 99999L : -99999L; acc += 0.125;
      }
      try { if (i % 11 == 3) k = 7 / (i % 2); } catch (ArithmeticException e) { k = 31337; g = 31337f; }
      acc = (acc * 3 + k + g + w + (o == null ? 1 : 2)) % 1000003;
    }
    return acc;
  }
  public static void main(String[] a) { for (int n = 0; n < 400; n += 7) System.out.println(run(n)); }
}
J
mkdir "$t/src" "$t/k" "$t/kd"
cp "$repo"/runtime/dex2jvm/io/github/kksimp/dex2jvm/*.java "$t/src"
sed 's/&& false;$/|| true;/' "$t/src/ConstReadingElision.java" > "$t/forced" && mv "$t/forced" "$t/src/ConstReadingElision.java"
grep -q '|| true;$' "$t/src/ConstReadingElision.java" || { echo "FAIL: the FORCE constant moved"; exit 1; }
javac -nowarn -d "$t/d2j-forced" "$t"/src/*.java 2>/dev/null
javac -nowarn --release 17 -d "$t/k" "$t/Consts.java"
"$D8" --output "$t/kd" "$t/k/Consts.class"
java -cp "$t/d2j-forced" io.github.kksimp.dex2jvm.Main "$t/kd/classes.dex" "$t/consts.jar" >/dev/null
java -cp "$t/k" Consts > "$t/want"
java -Xverify:all -cp "$t/consts.jar" Consts > "$t/got"
cmp "$t/want" "$t/got" && echo "PASS consts with forced elision" || { echo "FAIL consts"; diff "$t/want" "$t/got" | head; exit 1; }
