#!/usr/bin/env python3
"""A real Gradle build against `apklayer adb on`: JDK 21 + Gradle + the Android SDK (cmdline-tools, platform, build-tools; platform-tools/adb is the host's adb) are
downloaded under this tree's .adbgradle, a tiny app is built and installed with `gradlew installDebug`, and `gradlew connectedDebugAndroidTest` runs its
instrumented tests (androidx.test's AndroidJUnitRunner through `am instrument`) on the instance. Heavy (a few GB, minutes): the group is optional.
aapt2 is the distribution's own arm64 one (apt: aapt) where the machine is not x86_64: AGP's Maven aapt2 is x86_64 only. Everything it downloads is removed at the end."""
import os
import re
import shutil
import subprocess
import sys
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)

ROOT = Path.cwd()
WORK = ROOT / '.adbgradle'
SDK = WORK / 'sdk'
HOME = WORK / 'gradle-home'
PROJECT = WORK / 'tiny'
JAVA21 = next((p for p in ('/usr/lib/jvm/java-21-openjdk-arm64', '/usr/lib/jvm/java-21-openjdk-amd64') if Path(p).is_dir()), None)
CMDLINE = 'https://dl.google.com/android/repository/commandlinetools-linux-11076708_latest.zip'
GRADLE = 'https://services.gradle.org/distributions/gradle-8.9-bin.zip'
ENV = dict(instance.ENV, ANDROID_ADB_SERVER_PORT=str(5400 + os.getuid() % 100 + sum(map(ord, instance.INSTANCE)) % 90), JAVA_HOME=JAVA21 or '',
           ANDROID_HOME=str(SDK), ANDROID_SDK_ROOT=str(SDK), GRADLE_USER_HOME=str(HOME))
ENV['PATH'] = JAVA21 + '/bin:' + ENV['PATH']


def sh(*cmd, cwd=None, check=True, **kw):
    print('$ ' + ' '.join(map(str, cmd)), flush=True)
    r = subprocess.run(list(map(str, cmd)), cwd=cwd, env=ENV, text=True, **kw)
    assert not check or r.returncode == 0, 'exit %d: %s' % (r.returncode, cmd)
    return r


def download(url, to):
    if not to.exists():
        to.parent.mkdir(parents=True, exist_ok=True)
        urllib.request.urlretrieve(url, to)


def df():
    return shutil.disk_usage('/').free // (1 << 20)


def setup():
    assert JAVA21, 'no JDK 21 (apt: openjdk-21-jdk)'
    assert df() > 3500, 'the VM has %d MB free: a Gradle build needs about 3 GB' % df()
    WORK.mkdir(exist_ok=True)
    download(GRADLE, WORK / 'gradle.zip')
    download(CMDLINE, WORK / 'cmdline.zip')
    sh('unzip', '-q', '-o', WORK / 'cmdline.zip', '-d', WORK / 'cmd-tmp')  # unzip keeps the executable bits
    (SDK / 'cmdline-tools').mkdir(parents=True, exist_ok=True)
    shutil.move(str(WORK / 'cmd-tmp/cmdline-tools'), str(SDK / 'cmdline-tools/latest'))
    (WORK / 'cmdline.zip').unlink()
    sdkmanager = SDK / 'cmdline-tools/latest/bin/sdkmanager'
    subprocess.run('yes | %s --sdk_root=%s --licenses >/dev/null' % (sdkmanager, SDK), shell=True, env=ENV, check=False)
    sh(sdkmanager, '--sdk_root=' + str(SDK), 'platforms;android-34', 'build-tools;34.0.0')
    (SDK / 'platform-tools').mkdir(exist_ok=True)
    (SDK / 'platform-tools/adb').symlink_to(shutil.which('adb'))  # the host's adb (Google's platform-tools are x86_64 only)
    sh('unzip', '-q', '-o', WORK / 'gradle.zip', '-d', WORK / 'dist')


def project():
    pkg = PROJECT / 'app/src/main/java/com/example/tiny'
    test = PROJECT / 'app/src/androidTest/java/com/example/tiny'
    pkg.mkdir(parents=True)
    test.mkdir(parents=True)
    aapt2 = shutil.which('aapt2')
    (PROJECT / 'settings.gradle').write_text("pluginManagement { repositories { google(); mavenCentral(); gradlePluginPortal() } }\n"
                                              "dependencyResolutionManagement { repositories { google(); mavenCentral() } }\nrootProject.name = 'tiny'\ninclude ':app'\n")
    (PROJECT / 'build.gradle').write_text("plugins { id 'com.android.application' version '8.5.2' apply false }\n")
    (PROJECT / 'gradle.properties').write_text('android.useAndroidX=true\norg.gradle.jvmargs=-Xmx1536m\n' + ('android.aapt2FromMavenOverride=%s\n' % aapt2 if aapt2 and os.uname().machine != 'x86_64' else ''))
    (PROJECT / 'local.properties').write_text('sdk.dir=%s\n' % SDK)
    (PROJECT / 'app/build.gradle').write_text("""plugins { id 'com.android.application' }
android {
    namespace 'com.example.tiny'
    compileSdk 34
    defaultConfig { applicationId 'com.example.tiny'; minSdk 26; targetSdk 34; versionCode 1; versionName '1.0'
                    testInstrumentationRunner 'androidx.test.runner.AndroidJUnitRunner' }
    compileOptions { sourceCompatibility JavaVersion.VERSION_17; targetCompatibility JavaVersion.VERSION_17 }
}
dependencies {
    androidTestImplementation 'androidx.test:runner:1.5.2'
    androidTestImplementation 'androidx.test.ext:junit:1.1.5'
}
""")
    (PROJECT / 'app/src/main/AndroidManifest.xml').write_text("""<manifest xmlns:android="http://schemas.android.com/apk/res/android">
  <application android:label="tiny"><activity android:name=".Main" android:exported="true">
    <intent-filter><action android:name="android.intent.action.MAIN"/><category android:name="android.intent.category.LAUNCHER"/></intent-filter></activity></application>
</manifest>
""")
    (pkg / 'Main.java').write_text("""package com.example.tiny;
import android.app.Activity;
import android.os.Bundle;
import android.widget.TextView;
public class Main extends Activity {
    public static String greeting() { return "hello gradle"; }
    @Override protected void onCreate(Bundle b) { super.onCreate(b); TextView t = new TextView(this); t.setText(greeting()); setContentView(t); }
}
""")
    (test / 'TinyTest.java').write_text("""package com.example.tiny;
import static org.junit.Assert.assertEquals;
import android.content.Context;
import androidx.test.platform.app.InstrumentationRegistry;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import org.junit.Test;
import org.junit.runner.RunWith;
@RunWith(AndroidJUnit4.class)
public class TinyTest {
    @Test public void targetContextIsTheApp() {
        Context c = InstrumentationRegistry.getInstrumentation().getTargetContext();
        assertEquals("com.example.tiny", c.getPackageName());
    }
    @Test public void appCodeRuns() { assertEquals("hello gradle", Main.greeting()); }
}
""")
    sh(WORK / 'dist/gradle-8.9/bin/gradle', '--no-daemon', 'wrapper', '--gradle-distribution-url', (WORK / 'gradle.zip').as_uri(), cwd=PROJECT)
    shutil.rmtree(WORK / 'dist')  # the wrapper unpacks its own copy


try:
    if not WORK.exists():
        setup()
        project()
    sh('adb', 'start-server')  # also makes ~/.android/adbkey(.pub) on a host that has none
    on = subprocess.run(['bin/apklayer', 'adb', 'on'], env=ENV, capture_output=True, text=True)
    print(on.stdout.strip(), flush=True)
    ENV['ANDROID_SERIAL'] = re.search(r'emulator-\d+', on.stdout).group(0)
    sh('adb', 'wait-for-device')
    gradlew = ['./gradlew', '--no-daemon', '--console=plain', '--stacktrace']
    sh(*gradlew, 'installDebug', cwd=PROJECT)
    listed = subprocess.run(['adb', 'shell', 'pm', 'list', 'packages'], env=ENV, capture_output=True, text=True).stdout
    assert 'package:com.example.tiny' in listed, listed
    print('PASS gradlew installDebug: com.example.tiny is installed on', ENV['ANDROID_SERIAL'], flush=True)
    sh(*gradlew, 'connectedDebugAndroidTest', cwd=PROJECT)
    results = list((PROJECT / 'app/build/outputs/androidTest-results/connected').rglob('*.xml'))
    assert results, 'no result XML'
    xml = results[0].read_text()
    m = re.search(r'tests="(\d+)" failures="(\d+)" errors="(\d+)"', xml)
    assert m and int(m.group(1)) >= 2 and m.group(2) == '0' and m.group(3) == '0', xml[:600]
    print('PASS gradlew connectedDebugAndroidTest: %s tests, 0 failures, through apklayer adb (am instrument)' % m.group(1), flush=True)
finally:
    subprocess.run(['bin/apklayer', 'adb', 'off'], env=ENV, capture_output=True)
    subprocess.run(['adb', 'kill-server'], env=ENV, capture_output=True, timeout=30)
    instance.stop()
    if not os.environ.get('APKLY_KEEP_GRADLE'): shutil.rmtree(WORK, ignore_errors=True)  # the SDK, the distributions and Gradle's caches: gone with the run
