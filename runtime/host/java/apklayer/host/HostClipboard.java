package apklayer.host;

import android.content.ClipData;
import android.content.ClipDescription;
import android.database.Cursor;
import android.net.Uri;
import android.provider.OpenableColumns;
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
 * Rich clips (HTML, an image, a long text, copied files) between the app's ClipboardManager and the shell's selection (bridge/shell/clipboard_rich.c). The
 * bodies travel as files in $XDG_RUNTIME_DIR (or /tmp)/apklayer-clip-&lt;uid&gt;/, the directory the shell uses (same environment, same path); in the per-app
 * sandbox (APKLAYER_SANDBOX=1) the app's uid cannot use the user's 0700 directory and both sides use apklayer-clip-shared (0777, bound into the app's view
 * by cli/sandbox.cpp). An incoming image or file is copied into the app's cache as one of the files HostOpenedFiles serves, and the clip's Uri is
 * content://apklayer.opened/&lt;token&gt;/&lt;name&gt;. Items: the first carries text, HTML and the image, every copied file is an item of its own, both ways.
 */
final class HostClipboard {
    /** The label of a clip made from the system selection: its change is no copy by the app. */
    static final String SYSTEM = "apklayer-system";
    // the shell's caps (CLIP_*_MAX); a part over its cap is left out, the rest of the clip still goes; the text rides inline up to 50 KB (< 60 KB message), above as a file
    static final int HTML_MAX = 4 << 20, IMAGE_MAX = 16 << 20, TEXT_MAX = 50_000, TEXT_FILE_MAX = 4 << 20, FILE_MAX = 64 << 20, FILES_MAX = 128 << 20, FILES_N = 32;
    ShellClient shell;
    private volatile int lastSig;                // of the last rich clip exchanged either way: no echo, no repeat
    private final List<File> lastFolders = new ArrayList<>();  // the previous incoming clip's folders in the cache, deleted with the next
    private final List<File> dropFolders = new ArrayList<>();  // the same of the previous drop: a selection change must not delete a drop's files
    private final ExecutorService io = Executors.newSingleThreadExecutor(r -> { Thread t = new Thread(r, "apklayer-clipboard"); t.setDaemon(true); return t; });

    private static boolean shared() { return "1".equals(System.getenv("APKLAYER_SANDBOX")); }

    private static Path dir() throws IOException {
        String x = System.getenv("XDG_RUNTIME_DIR");
        String base = x == null || x.isEmpty() ? "/tmp" : x;
        Path d = Path.of(base, shared() ? "apklayer-clip-shared" : "apklayer-clip-" + Files.getAttribute(Path.of("/proc/self"), "unix:uid"));
        if (!Files.isDirectory(d, LinkOption.NOFOLLOW_LINKS))
            Files.createDirectory(d, PosixFilePermissions.asFileAttribute(PosixFilePermissions.fromString(shared() ? "rwxrwxrwx" : "rwx------")));
        return d;
    }

    private static void open(Path p) throws IOException {  // in the shared directory the shell's uid and the app's both read and delete
        if (shared()) Files.setPosixFilePermissions(p, PosixFilePermissions.fromString(Files.isDirectory(p) ? "rwxrwxrwx" : "rw-rw-rw-"));
    }

    /** A file the shell wrote (inside the clip directory only), read and unlinked; null when absent, over the cap or refused. */
    static byte[] take(String path, int cap) {
        if (path.isEmpty()) return null;
        try {
            Path p = Path.of(path);
            if (!p.getParent().equals(dir())) return null;  // the path-escape refusal: nothing outside the clip directory, whatever the message says
            try { return Files.size(p) <= cap ? Files.readAllBytes(p) : null; } finally { Files.deleteIfExists(p); }
        } catch (IOException | RuntimeException e) {
            return null;
        }
    }

    /** A files-* directory of the clip directory: its regular files by name (symlinks refused); the caller deletes it with {@link #drop}. */
    private static List<Path> listFiles(String dirPath) {
        List<Path> files = new ArrayList<>();
        try {
            Path d = Path.of(dirPath);
            if (dirPath.isEmpty() || !d.getParent().equals(dir()) || !d.getFileName().toString().startsWith("files-")
                    || !Files.isDirectory(d, LinkOption.NOFOLLOW_LINKS)) return files;
            try (var s = Files.list(d)) {
                s.filter(f -> Files.isRegularFile(f, LinkOption.NOFOLLOW_LINKS)).sorted().limit(FILES_N).forEach(files::add);
            }
        } catch (IOException | RuntimeException e) { /* none */ }
        return files;
    }

    private static void drop(String dirPath) {
        try {
            Path d = Path.of(dirPath);
            if (dirPath.isEmpty() || !d.getParent().equals(dir()) || !d.getFileName().toString().startsWith("files-")) return;
            for (Path f : listFiles(dirPath)) Files.deleteIfExists(f);
            Files.deleteIfExists(d);
        } catch (IOException | RuntimeException e) { /* gone */ }
    }

    private static int sig(String text, String html, byte[] image, String files) {
        return Objects.hash(text, html, image == null ? 0 : Arrays.hashCode(image), files);
    }

    private static String extension(String mime) {
        String sub = mime.substring(mime.indexOf('/') + 1);
        return sub.equals("jpeg") ? "jpg" : sub.replaceAll("[^a-z0-9]", "");
    }

    /** A copy of `source` (or `bytes`) in the app's cache as an opened file: its Uri. */
    private static Uri keep(List<File> folders, File cache, byte[] bytes, Path source, String type, String name) throws IOException {
        String token = String.format("%016x", new SecureRandom().nextLong());
        File folder = new File(cache, "opened/" + token);
        Files.createDirectories(folder.toPath());
        if (bytes != null) Files.write(new File(folder, "data").toPath(), bytes); else Files.copy(source, new File(folder, "data").toPath());
        Files.writeString(new File(folder, "type").toPath(), type);
        folders.add(folder);
        return Uri.parse("content://" + HostOpenedFiles.AUTHORITY + "/" + token + "/" + Uri.encode(name));
    }

    /** The system selection has text, HTML, an image and/or files: it becomes the app's primary clip. */
    void in(ShellClient.ClipRich r) {
        ClipData clip = read(r, false);
        if (clip == null) return;
        System.out.println("[apklayer] clipboard from the system: " + clip.getDescription() + " items " + clip.getItemCount());
        RuntimeEnvironment.getApplication().getSystemService(android.content.ClipboardManager.class).setPrimaryClip(clip);
    }

    /** One ClipData with all the parts of a selection or a drop (their files read and removed); null when there is nothing, or the selection is a repeat. */
    ClipData read(ShellClient.ClipRich r, boolean drop) {
        byte[] htmlBytes = take(r.htmlPath(), HTML_MAX), image = take(r.imagePath(), IMAGE_MAX), textBytes = take(r.textPath(), TEXT_FILE_MAX);
        List<Path> files = listFiles(r.filesDir());
        String html = htmlBytes == null ? null : new String(htmlBytes, StandardCharsets.UTF_8);
        String text = textBytes != null ? new String(textBytes, StandardCharsets.UTF_8) : r.text();
        StringBuilder fileSig = new StringBuilder();
        for (Path f : files) fileSig.append(f.getFileName()).append(f.toFile().length()).append(';');
        // a file selection also offers its uri-list as text (wl-copy, file managers): that is the files' names, not text to paste
        if (!files.isEmpty() && html == null && image == null && text.lines().allMatch(l -> l.isBlank() || l.startsWith("file://"))) text = "";
        if (html == null && image == null && text.isEmpty() && files.isEmpty()) { drop(r.filesDir()); return null; }
        if (text.isEmpty() && html != null) text = android.text.Html.fromHtml(html, android.text.Html.FROM_HTML_MODE_LEGACY).toString();
        if (!drop) {
            int sig = sig(text, html, image, fileSig.toString());
            if (sig == lastSig) { drop(r.filesDir()); return null; }
            lastSig = sig;
        }
        android.app.Application app = RuntimeEnvironment.getApplication();
        File cache = app.getCacheDir();
        List<File> folders = drop ? dropFolders : lastFolders;
        for (File old : folders) deleteFolder(old);
        folders.clear();
        List<String> types = new ArrayList<>();
        if (!text.isEmpty()) types.add(ClipDescription.MIMETYPE_TEXT_PLAIN);
        if (html != null) types.add(ClipDescription.MIMETYPE_TEXT_HTML);
        Uri uri = null;
        if (image != null && r.imageMime().startsWith("image/")) {
            try {
                uri = keep(folders, cache, image, null, r.imageMime(), "clip." + extension(r.imageMime()));
                types.add(r.imageMime());
            } catch (IOException e) {
                System.out.println("[apklayer] clipboard image not kept: " + e);
            }
        }
        List<ClipData.Item> items = new ArrayList<>();
        if (!text.isEmpty() || html != null || uri != null) items.add(new ClipData.Item(text.isEmpty() ? null : text, html, null, uri));
        for (Path f : files) {
            try {
                String type = Files.probeContentType(f);
                if (type == null) type = "application/octet-stream";
                items.add(new ClipData.Item(keep(folders, cache, null, f, type, f.getFileName().toString())));
                if (!types.contains(type)) types.add(type);
            } catch (IOException e) {
                System.out.println("[apklayer] clipboard file not kept: " + f.getFileName() + ": " + e);
            }
        }
        drop(r.filesDir());
        if (items.isEmpty()) return null;
        ClipData clip = new ClipData(new ClipDescription(SYSTEM, types.toArray(new String[0])), items.get(0));
        for (int i = 1; i < items.size(); i++) clip.addItem(items.get(i));
        return clip;
    }

    private static void deleteFolder(File folder) {
        if (folder == null) return;
        File[] files = folder.listFiles();
        if (files != null) for (File f : files) f.delete();
        folder.delete();
    }

    private static String typeOf(android.content.ContentResolver cr, Uri uri, ClipData clip, boolean first) {
        String t = null;
        try { t = cr.getType(uri); } catch (RuntimeException e) { /* no type */ }
        if (t == null) t = java.net.URLConnection.guessContentTypeFromName(String.valueOf(uri.getLastPathSegment()));
        ClipDescription d = clip.getDescription();
        for (int i = 0; t == null && first && i < d.getMimeTypeCount(); i++) if (d.getMimeType(i).startsWith("image/")) t = d.getMimeType(i);  // Uri.fromFile has no type
        return t;
    }

    private static String nameOf(android.content.ContentResolver cr, Uri uri) {
        String name = null;
        try (Cursor c = cr.query(uri, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst() && !c.isNull(0)) name = c.getString(0);
        } catch (RuntimeException e) { /* the last segment */ }
        if (name == null || name.isBlank()) name = uri.getLastPathSegment();
        name = name == null ? "file" : name.replaceAll("[^A-Za-z0-9._ -]", "_");
        if (name.startsWith(".")) name = "_" + name;
        return name.length() > 100 ? name.substring(name.length() - 100) : name;
    }

    /** The app's primary clip changed: true when it has HTML, an image or files (sent as a rich copy), false for the plain text path. */
    boolean out(ClipData clip) {
        return out(clip, false);
    }

    /** A drag that left the app's window: the same files and bytes as a copy, text alone too. */
    void dragOut(ClipData clip, android.graphics.Bitmap icon, android.graphics.Point hold) {
        if (shell != null && icon != null) try {
            java.nio.ByteBuffer pixels = java.nio.ByteBuffer.allocate(icon.getByteCount());
            icon.copyPixelsToBuffer(pixels);
            Path file = Files.createTempFile(dir(), "out-", ".icon");
            Files.write(file, pixels.array());
            open(file);
            shell.sendDragIcon(icon.getWidth(), icon.getHeight(), hold.x, hold.y, file.toString());
        } catch (IOException | RuntimeException e) {
            System.out.println("[apklayer] drag icon not made: " + e);
        }
        if (out(clip, true) || shell == null) return;
        StringBuilder text = new StringBuilder();
        for (int i = 0; i < clip.getItemCount(); i++) {
            CharSequence t = clip.getItemAt(i).getText();
            if (t != null) text.append(text.length() > 0 ? "\n" : "").append(t);
        }
        if (text.length() > 0) shell.sendClipboardRich(text.toString(), "", "", "", "", "", true);
    }

    private boolean out(ClipData clip, boolean drag) {
        android.content.ContentResolver cr = RuntimeEnvironment.getApplication().getContentResolver();
        String html = null, imageMime = null;
        Uri imageUri = null;
        List<Uri> fileUris = new ArrayList<>();
        StringBuilder texts = new StringBuilder();
        for (int i = 0; i < clip.getItemCount(); i++) {
            ClipData.Item item = clip.getItemAt(i);
            if (html == null) html = item.getHtmlText();
            CharSequence t = item.getText();
            if (t != null && t.length() > 0) texts.append(texts.length() > 0 ? "\n" : "").append(t);
            Uri u = item.getUri();
            if (u == null) continue;
            String type = typeOf(cr, u, clip, i == 0);
            if (imageUri == null && type != null && type.startsWith("image/")) { imageUri = u; imageMime = type; } else fileUris.add(u);
        }
        if (html == null && imageUri == null && fileUris.isEmpty()) return false;
        String plain = texts.length() > 0 ? texts.toString() : html != null ? android.text.Html.fromHtml(html, android.text.Html.FROM_HTML_MODE_LEGACY).toString() : "";
        String htmlText = html, mime = imageMime;
        Uri image = imageUri;
        io.execute(() -> {  // reading a Uri may block on its provider: not on the main thread
            try {
                byte[] imageBytes = null;
                if (image != null) try (InputStream in = cr.openInputStream(image)) {
                    imageBytes = in == null ? null : in.readNBytes(IMAGE_MAX + 1);
                    if (imageBytes != null && imageBytes.length > IMAGE_MAX) imageBytes = null;  // over its cap: left out, the rest still goes (documented in CHANGELOG)
                }
                byte[] htmlBytes = htmlText == null ? null : htmlText.getBytes(StandardCharsets.UTF_8);
                if (htmlBytes != null && htmlBytes.length > HTML_MAX) htmlBytes = null;
                byte[] textBytes = plain.getBytes(StandardCharsets.UTF_8);
                if (textBytes.length > TEXT_FILE_MAX) textBytes = new byte[0];
                Path d = dir();
                // the files: a files-* directory of the clip directory, the shell turns it into a text/uri-list; every file under its cap, together under theirs
                String filesDir = "";
                StringBuilder fileSig = new StringBuilder();
                long total = 0;
                int count = 0;
                if (!fileUris.isEmpty()) {
                    Path fd = Files.createTempDirectory(d, "files-");
                    open(fd);
                    for (Uri u : fileUris) {
                        if (count >= FILES_N) break;
                        String name = nameOf(cr, u);
                        Path target = fd.resolve(name);
                        for (int k = 1; Files.exists(target); k++) target = fd.resolve(k + "-" + name);
                        try (InputStream in = cr.openInputStream(u)) {
                            byte[] b = in == null ? null : in.readNBytes(FILE_MAX + 1);
                            if (b == null || b.length == 0 || b.length > FILE_MAX || total + b.length > FILES_MAX) continue;
                            Files.write(target, b);
                            open(target);
                            total += b.length;
                            count++;
                            fileSig.append(target.getFileName()).append(b.length).append(';');
                        } catch (IOException | RuntimeException e) {
                            System.out.println("[apklayer] clipboard file not copied: " + u + ": " + e);
                        }
                    }
                    if (count == 0) { Files.deleteIfExists(fd); fd = null; }
                    if (fd != null) filesDir = fd.toString();
                }
                if (htmlBytes == null && imageBytes == null && count == 0 && textBytes.length == 0) return;
                int sig = sig(plain, htmlText, imageBytes, fileSig.toString());
                if (!drag) {
                    if (sig == lastSig) { drop(filesDir); return; }
                    lastSig = sig;
                }
                String htmlPath = "", imagePath = "", textPath = "", inline = plain;
                if (htmlBytes != null) { Path p = Files.createTempFile(d, "out-", ".html"); Files.write(p, htmlBytes); open(p); htmlPath = p.toString(); }
                if (imageBytes != null) { Path p = Files.createTempFile(d, "out-", ".img"); Files.write(p, imageBytes); open(p); imagePath = p.toString(); }
                if (textBytes.length > TEXT_MAX) { Path p = Files.createTempFile(d, "out-", ".txt"); Files.write(p, textBytes); open(p); textPath = p.toString(); inline = ""; }
                else if (textBytes.length == 0) inline = "";
                System.out.println("[apklayer] clipboard to the system (rich: " + textBytes.length + " text bytes, html " + (htmlBytes == null ? 0 : htmlBytes.length)
                        + " bytes, image " + (imageBytes == null ? 0 : imageBytes.length) + " bytes, files " + count + ")");
                if (shell != null) shell.sendClipboardRich(inline, htmlPath, imageBytes == null ? "" : mime, imagePath, textPath, filesDir, drag);
            } catch (IOException | RuntimeException e) {
                System.out.println("[apklayer] clipboard copy not sent: " + e);
            }
        });
        return true;
    }
}
