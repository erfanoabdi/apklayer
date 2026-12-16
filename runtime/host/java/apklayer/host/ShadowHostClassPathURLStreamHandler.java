package apklayer.host;

import java.io.File;
import java.io.IOException;
import java.util.jar.JarFile;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.annotation.RealObject;
import org.robolectric.util.ReflectionHelpers;

/**
 * apklayer patch: {@code libcore.io.ClassPathURLStreamHandler} opens its backing jar with Android's
 * three-argument {@code java.util.jar.JarFile(String name, boolean verify, boolean chainCheck)}
 * constructor, which OpenJDK's {@code JarFile} does not have -- so on the host JVM the real
 * constructor throws {@code NoSuchMethodError: JarFile.<init>(String, boolean, boolean)}.
 *
 * <p>That handler backs resource lookups that go through a {@code dalvik.system.DexPathList}
 * element (Class/ClassLoader.getResourceAsStream). DroidGuard's {@code <clinit>} reads its runtime
 * resource exactly that way; the NoSuchMethodError makes its static init fail ("Stored in static
 * init"), the DroidGuard VM never comes up, and Play Integrity attestation returns INTERNAL_ERROR
 * (-100). Reopen the jar with a constructor the host JVM actually has; {@code verify} is carried
 * through (the only caller passes false), so behaviour is unchanged where the method existed.
 */
@Implements(className = "libcore.io.ClassPathURLStreamHandler", isInAndroidSdk = false)
public class ShadowHostClassPathURLStreamHandler {
    @RealObject Object real;

    @Implementation
    protected void __constructor__(String classPathEntry, boolean verify) throws IOException {
        JarFile jar = new JarFile(new File(classPathEntry), verify);
        ReflectionHelpers.setField(real, "jarFile", jar);
        ReflectionHelpers.setField(real, "fileUri", new File(classPathEntry).toURI().toString());
    }
}
