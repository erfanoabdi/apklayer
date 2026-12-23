package apklayer.host;

import java.io.File;
import java.io.IOException;
import java.nio.MappedByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.file.StandardOpenOption;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;

/**
 * The platform's aconfig flag storage, which exported flags are read from (android.os.flagging.AconfigPackage; without it every one of them is
 * false). A device's aconfigd copies each partition's etc/aconfig to /metadata/aconfig/{maps,boot}; there is no /metadata here, so the framework's
 * reader maps the build's own files under android-root (tools/stage root): maps/<c>.package.map and .flag.map, boot/<c>.val are
 * <c>/etc/aconfig/package.map, flag.map and flag.val. A missing file is the framework's own case: that container has no flags.
 */
@Implements(className = "android.os.flagging.PlatformAconfigPackage", isInAndroidSdk = false)
public class ShadowHostAconfig {
    @Implementation protected static MappedByteBuffer mapStorageFile(String path) throws IOException {
        String name = path.substring(path.lastIndexOf('/') + 1);  // "system.package.map", "system.val"
        int dot = name.indexOf('.');
        String container = name.substring(0, dot), file = name.substring(dot + 1), root = System.getenv("ANDROID_ROOT");  // <native>/android-root/system
        if (root == null) throw new IOException("no ANDROID_ROOT");
        File dir = new File(container.equals("system") ? new File(root) : new File(new File(root).getParentFile(), container), "etc/aconfig");
        try (FileChannel channel = FileChannel.open(new File(dir, file.equals("val") ? "flag.val" : file).toPath(), StandardOpenOption.READ)) {
            return channel.map(FileChannel.MapMode.READ_ONLY, 0, channel.size());
        }
    }

    /** In place of Robolectric's ShadowAconfigPackage (every package empty, every flag its default): the framework's own reader runs. */
    @Implements(className = "android.os.flagging.AconfigPackage", isInAndroidSdk = false)
    public static class Reader {}
}
