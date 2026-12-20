package apklayer.host;

import android.content.ClipData;
import android.content.ClipDescription;
import android.net.Uri;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.attribute.PosixFilePermissions;
import java.security.SecureRandom;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Objects;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import org.robolectric.RuntimeEnvironment;

/**
 * Rich clips (HTML, one image) between the app's ClipboardManager and the shell's selection (bridge/shell/clipboard_rich.c). The bodies travel as files in
 * $XDG_RUNTIME_DIR (or /tmp)/apklayer-clip-&lt;uid&gt;/, the directory the shell uses (same environment, same path; an app whose uid or mount namespace does
 * not see it, as in sandbox mode, gets text only). An incoming image is copied into the app's cache as one of the files HostOpenedFiles serves, and the
 * clip's Uri is content://apklayer.opened/&lt;token&gt;/clip.&lt;ext&gt;.
 */
final class HostClipboard {
    /** The label of a clip made from the system selection: its change is no copy by the app. */
    static final String SYSTEM = "apklayer-system";
    private static final int HTML_MAX = 4 << 20, IMAGE_MAX = 16 << 20, TEXT_MAX = 50_000;  // the shell's caps; the text rides inline (< 60 KB)
    ShellClient shell;
    private volatile int lastSig;                // of the last rich clip exchanged either way: no echo, no repeat
    private File lastImage;                      // the previous incoming image's folder in the cache, deleted with the next
    private final ExecutorService io = Executors.newSingleThreadExecutor(r -> { Thread t = new Thread(r, "apklayer-clipboard"); t.setDaemon(true); return t; });

    private static Path dir() throws IOException {
        String x = System.getenv("XDG_RUNTIME_DIR");
        Path d = Path.of(x == null || x.isEmpty() ? "/tmp" : x, "apklayer-clip-" + Files.getAttribute(Path.of("/proc/self"), "unix:uid"));
        if (!Files.isDirectory(d, LinkOption.NOFOLLOW_LINKS))
            Files.createDirectory(d, java.nio.file.attribute.PosixFilePermissions.asFileAttribute(PosixFilePermissions.fromString("rwx------")));
        return d;
    }

    /** A file the shell wrote (inside the clip directory only), read and unlinked; null when absent. */
    private static byte[] take(String path, int cap) {
        if (path.isEmpty()) return null;
        try {
            Path p = Path.of(path);
            if (!p.getParent().equals(dir())) return null;
            try { return Files.size(p) <= cap ? Files.readAllBytes(p) : null; } finally { Files.deleteIfExists(p); }
        } catch (IOException | RuntimeException e) {
            return null;
        }
    }

    private static int sig(String text, String html, byte[] image) {
        return Objects.hash(text, html, image == null ? 0 : Arrays.hashCode(image));
    }

    private static String extension(String mime) {
        String sub = mime.substring(mime.indexOf('/') + 1);
        return sub.equals("jpeg") ? "jpg" : sub.replaceAll("[^a-z0-9]", "");
    }

    /** The system selection has HTML and/or an image: one ClipData with all of them. */
    void in(ShellClient.ClipRich r) {
        byte[] htmlBytes = take(r.htmlPath(), HTML_MAX), image = take(r.imagePath(), IMAGE_MAX);
        String html = htmlBytes == null ? null : new String(htmlBytes, StandardCharsets.UTF_8), text = r.text();
        if (html == null && image == null && text.isEmpty()) return;
        if (text.isEmpty() && html != null) text = android.text.Html.fromHtml(html, android.text.Html.FROM_HTML_MODE_LEGACY).toString();
        int sig = sig(text, html, image);
        if (sig == lastSig) return;
        lastSig = sig;
        android.app.Application app = RuntimeEnvironment.getApplication();
        List<String> types = new ArrayList<>();
        if (!text.isEmpty()) types.add(ClipDescription.MIMETYPE_TEXT_PLAIN);
        if (html != null) types.add(ClipDescription.MIMETYPE_TEXT_HTML);
        Uri uri = null;
        if (image != null && r.imageMime().startsWith("image/")) {
            try {
                String token = String.format("%016x", new SecureRandom().nextLong());
                File folder = new File(app.getCacheDir(), "opened/" + token);
                Files.createDirectories(folder.toPath());
                Files.write(new File(folder, "data").toPath(), image);
                Files.writeString(new File(folder, "type").toPath(), r.imageMime());
                deleteFolder(lastImage);
                lastImage = folder;
                uri = Uri.parse("content://" + HostOpenedFiles.AUTHORITY + "/" + token + "/clip." + extension(r.imageMime()));
                types.add(r.imageMime());
            } catch (IOException e) {
                System.out.println("[apklayer] clipboard image not kept: " + e);
            }
        }
        if (types.isEmpty()) return;
        ClipData.Item item = new ClipData.Item(text.isEmpty() ? null : text, html, null, uri);
        System.out.println("[apklayer] clipboard from the system: " + types);
        app.getSystemService(android.content.ClipboardManager.class)
                .setPrimaryClip(new ClipData(new ClipDescription(SYSTEM, types.toArray(new String[0])), item));
    }

    private static void deleteFolder(File folder) {
        if (folder == null) return;
        File[] files = folder.listFiles();
        if (files != null) for (File f : files) f.delete();
        folder.delete();
    }

    /** The app's primary clip changed: true when it has HTML or an image (sent as a rich copy), false for the plain text path. */
    boolean out(ClipData clip) {
        ClipData.Item item = clip.getItemAt(0);
        String html = item.getHtmlText(), mime = null;
        Uri uri = item.getUri();
        android.content.ContentResolver cr = RuntimeEnvironment.getApplication().getContentResolver();
        if (uri != null) {
            ClipDescription d = clip.getDescription();
            for (int i = 0; mime == null && i < d.getMimeTypeCount(); i++) if (d.getMimeType(i).startsWith("image/")) mime = d.getMimeType(i);
            if (mime == null) try { String t = cr.getType(uri); if (t != null && t.startsWith("image/")) mime = t; } catch (RuntimeException e) { /* no type */ }
        }
        if (html == null && mime == null) return false;
        CharSequence t = item.getText();
        String text = t != null ? t.toString() : html != null ? android.text.Html.fromHtml(html, android.text.Html.FROM_HTML_MODE_LEGACY).toString() : "";
        // shortcut: a plain text over 50 KB is left out of a rich copy (it rides inline in the shell message, < 60 KB); the HTML or image carries the content
        if (text.getBytes(StandardCharsets.UTF_8).length > TEXT_MAX) text = "";
        String plain = text, imageMime = mime;
        io.execute(() -> {  // reading a Uri may block on its provider: not on the main thread
            try {
                byte[] image = null;
                if (imageMime != null) try (InputStream in = cr.openInputStream(uri)) {
                    image = in == null ? null : in.readNBytes(IMAGE_MAX + 1);
                    if (image != null && image.length > IMAGE_MAX) image = null;  // shortcut: an image over 16 MB is not copied; lift the cap with the shell's
                }
                byte[] htmlBytes = html == null ? null : html.getBytes(StandardCharsets.UTF_8);
                if (htmlBytes != null && htmlBytes.length > HTML_MAX) htmlBytes = null;
                if (htmlBytes == null && image == null) return;
                int sig = sig(plain, html, image);
                if (sig == lastSig) return;
                lastSig = sig;
                Path d = dir();
                String htmlPath = "", imagePath = "";
                if (htmlBytes != null) { Path p = Files.createTempFile(d, "out-", ".html"); Files.write(p, htmlBytes); htmlPath = p.toString(); }
                if (image != null) { Path p = Files.createTempFile(d, "out-", ".img"); Files.write(p, image); imagePath = p.toString(); }
                System.out.println("[apklayer] clipboard to the system (rich: " + plain.length() + " chars, html " + (htmlBytes == null ? 0 : htmlBytes.length)
                        + " bytes, image " + (image == null ? 0 : image.length) + " bytes)");
                if (shell != null) shell.sendClipboardRich(plain, htmlPath, image == null ? "" : imageMime, imagePath);
            } catch (IOException | RuntimeException e) {
                System.out.println("[apklayer] clipboard copy not sent: " + e);
            }
        });
        return true;
    }
}
