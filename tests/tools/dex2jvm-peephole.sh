#!/bin/sh
# dex2jvm: the oversize retry's transforms, forced on for small methods, keep behaviour (-Xverify:all, output as the plain JVM's):
# a catch handler reads a register the throwing instruction writes (profiling calls stripped), a try block holding only a profiling call, and f(g(x)) chains cut by the splitter.
# Needs a JDK and d8 (D8=, else the newest Android SDK build-tools). Runs on the build host.
set -e
repo=$(cd "$(dirname "$0")/../.." && pwd); t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
D8=${D8:-$(ls -d "${ANDROID_HOME:-$HOME/Library/Android/sdk}"/build-tools/*/d8 | tail -1)}
mkdir "$t/da"
echo 'package com.facebook.redex.dynamicanalysis; public class DynamicAnalysis { public static void hit(int x) {} }' > "$t/da/DynamicAnalysis.java"
python3 - "$t/T.java" <<'P'
import sys
chain = ''.join('a += g(f(g(f(a + %d)))); b = lf(lf(b + a)); ' % i for i in range(40))
branchy = ''.join('if ((a & %d) != 0) { a = g(f(g(a))); } else { b = lf(lf(lf(b))); a += (int) (b %% 7); } ' % (1 << i % 12) for i in range(40))
open(sys.argv[1], 'w').write('''import com.facebook.redex.dynamicanalysis.DynamicAnalysis;
public class T {
  static int f(int x) { return x * 31 + 7; } static int g(int x) { return x ^ (x >>> 3); } static long lf(long x) { return x * 1000003L + 1; }
  static String straight(int a) { long b = 3; %s return a + " " + b; }
  static String branchy(int a) { long b = 3; %s return a + " " + b; }
  static int handler(int[] arr, int i) {
    DynamicAnalysis.hit(1);
    int x = i * 3 + 1;
    try { x = arr[i]; DynamicAnalysis.hit(2); x = arr[x]; } catch (ArrayIndexOutOfBoundsException e) { return x; }
    return x + 1000;
  }
  static int only(int a) { try { DynamicAnalysis.hit(a); } catch (RuntimeException e) { System.out.println(e); a = 7; } return a + 1; }
  public static void main(String[] s) {
    for (int i = 0; i < 12; i++) System.out.println(straight(i * 97) + " " + branchy(i * 1013) + " " + handler(new int[]{3, 9, 1, 100, 2, 0, 5, 4}, i) + " " + only(i));
  }
}''' % (chain, branchy))
P
javac -nowarn --release 17 -d "$t/k" "$t/T.java" "$t/da/DynamicAnalysis.java"
mkdir "$t/kd"; "$D8" --release --output "$t/kd" $(find "$t/k" -name '*.class')
java -cp "$t/k" T > "$t/want"
for knob in retry 300; do
  rm -rf "$t/src" "$t/d2j"; mkdir "$t/src"; cp "$repo"/runtime/dex2jvm/io/github/kksimp/dex2jvm/*.java "$t/src"
  if [ $knob = retry ]; then f=DexConverter; sed 's/if (MethodOutliner.forced() || MethodSplitter.forced()) {/if (true) {/' "$t/src/$f.java" > "$t/forced"
  else f=MethodSplitter; sed "s/private static final int FORCE = -1;/private static final int FORCE = $knob;/" "$t/src/$f.java" > "$t/forced"; fi
  cmp -s "$t/forced" "$t/src/$f.java" && { echo "FAIL: the $f knob moved"; exit 1; }
  mv "$t/forced" "$t/src/$f.java"
  javac -nowarn -d "$t/d2j" "$t"/src/*.java 2>/dev/null
  java -cp "$t/d2j" io.github.kksimp.dex2jvm.Main "$t/kd/classes.dex" "$t/out.jar" >/dev/null
  java -Xverify:all -cp "$t/out.jar" T > "$t/got" && cmp -s "$t/want" "$t/got" && echo "PASS peephole ($knob)" || { echo "FAIL ($knob)"; diff "$t/want" "$t/got" | head; exit 1; }
done
