package hello.clip;

import android.app.Activity;
import android.content.ClipData;
import android.content.ClipDescription;
import android.content.ClipboardManager;
import android.net.Uri;
import android.os.Bundle;
import android.widget.TextView;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.security.MessageDigest;
import java.util.Random;
import java.util.zip.CRC32;
import java.util.zip.Deflater;

/** tests/vm/clipboard-rich.py: logs every clip it sees (text, HTML, image size and sha1), and, after a text clip "go-html" / "go-image", copies an HTML / an image clip at the next key press. */
public class Main extends Activity {
    static String hex(byte[] b) throws Exception {
        StringBuilder s = new StringBuilder();
        for (byte x : MessageDigest.getInstance("SHA-1").digest(b)) s.append(String.format("%02x", x));
        return s.toString();
    }

    static void chunk(java.io.ByteArrayOutputStream out, String type, byte[] data) throws Exception {
        CRC32 crc = new CRC32();
        crc.update(type.getBytes());
        crc.update(data);
        out.write(java.nio.ByteBuffer.allocate(4).putInt(data.length).array());
        out.write(type.getBytes());
        out.write(data);
        out.write(java.nio.ByteBuffer.allocate(4).putInt((int) crc.getValue()).array());
    }

    /** a 200x200 RGB PNG of seeded noise (about 120 KB: over the inline message size) */
    static byte[] png() throws Exception {
        int w = 200;
        byte[] raw = new byte[(w * 3 + 1) * w];
        new Random(7).nextBytes(raw);
        for (int y = 0; y < w; y++) raw[y * (w * 3 + 1)] = 0;
        Deflater d = new Deflater();
        d.setInput(raw);
        d.finish();
        byte[] z = new byte[raw.length + 1024];
        int n = d.deflate(z);
        java.io.ByteArrayOutputStream out = new java.io.ByteArrayOutputStream();
        out.write(new byte[] {(byte) 0x89, 'P', 'N', 'G', 13, 10, 26, 10});
        chunk(out, "IHDR", java.nio.ByteBuffer.allocate(13).putInt(w).putInt(w).put((byte) 8).put((byte) 2).put((byte) 0).put((byte) 0).put((byte) 0).array());
        chunk(out, "IDAT", java.util.Arrays.copyOf(z, n));
        chunk(out, "IEND", new byte[0]);
        return out.toByteArray();
    }

    private String pending;  // what the next key press copies: a copy needs the user's input serial at the compositor (the shell's set_selection)

    @Override public boolean onKeyDown(int code, android.view.KeyEvent e) {
        if (pending == null) return super.onKeyDown(code, e);
        try {
            ClipboardManager cm = getSystemService(ClipboardManager.class);
            if (pending.equals("html")) {
                cm.setPrimaryClip(ClipData.newHtmlText("h", "app bold", "<b>app bold</b>"));
                System.out.println("[hello-clip] set html");
            } else if (pending.equals("files")) {  // text, a provider's content Uri (alpha.txt) and a file Uri (beta.bin)
                File dir = new File(getCacheDir(), "shared");
                dir.mkdirs();
                byte[] alpha = "alpha file\n".getBytes(), beta = new byte[70000];
                new Random(3).nextBytes(beta);
                try (FileOutputStream o = new FileOutputStream(new File(dir, "alpha.txt"))) { o.write(alpha); }
                File betaFile = new File(getCacheDir(), "beta.bin");
                try (FileOutputStream o = new FileOutputStream(betaFile)) { o.write(beta); }
                ClipData clip = ClipData.newPlainText("f", "note text");
                clip.addItem(new ClipData.Item(Uri.parse("content://hello.clip.files/alpha.txt")));
                clip.addItem(new ClipData.Item(Uri.fromFile(betaFile)));
                cm.setPrimaryClip(clip);
                System.out.println("[hello-clip] set files alpha=" + hex(alpha) + " beta=" + hex(beta));
            } else if (pending.equals("bigtext")) {  // 120 KB of text beside HTML (over the 60 KB message)
                StringBuilder t = new StringBuilder();
                for (int i = 0; t.length() < 120000; i++) t.append("line ").append(i).append('\n');
                cm.setPrimaryClip(ClipData.newHtmlText("t", t, "<b>big text</b>"));
                System.out.println("[hello-clip] set bigtext len=" + t.length() + " sha=" + hex(t.toString().getBytes()));
            } else if (pending.equals("bightml")) {  // 5 MB HTML (over the 4 MB cap) with a small text
                StringBuilder h = new StringBuilder("<p>");
                while (h.length() < 5 << 20) h.append("0123456789abcdef");
                cm.setPrimaryClip(ClipData.newHtmlText("h", "small text of a big html", h.toString()));
                System.out.println("[hello-clip] set bightml");
            } else if (pending.equals("bigimage")) {  // 17 MB image (over the 16 MB cap) with a small text
                File f = new File(getCacheDir(), "big.png");
                try (FileOutputStream o = new FileOutputStream(f)) { o.write(new byte[17 << 20]); }
                cm.setPrimaryClip(new ClipData(new ClipDescription("i", new String[] {"text/plain", "image/png"}), new ClipData.Item("small text of a big image", null, null, Uri.fromFile(f))));
                System.out.println("[hello-clip] set bigimage");
            } else {
                byte[] b = png();
                File f = new File(getCacheDir(), "clip.png");
                try (FileOutputStream o = new FileOutputStream(f)) { o.write(b); }
                cm.setPrimaryClip(new ClipData(new ClipDescription("i", new String[] {"image/png"}), new ClipData.Item(Uri.fromFile(f))));
                System.out.println("[hello-clip] set image len=" + b.length + " sha=" + hex(b));
            }
        } catch (Exception ex) {
            System.out.println("[hello-clip] error " + ex);
        }
        pending = null;
        return true;
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        TextView view = new TextView(this);
        view.setText("clip-check");
        setContentView(view);
        ClipboardManager cm = getSystemService(ClipboardManager.class);
        cm.addPrimaryClipChangedListener(() -> {
            try {
                ClipData clip = cm.getPrimaryClip();
                if (clip == null || clip.getItemCount() == 0) return;
                ClipData.Item item = clip.getItemAt(0);
                ClipDescription d = clip.getDescription();
                StringBuilder types = new StringBuilder();
                for (int i = 0; i < d.getMimeTypeCount(); i++) types.append(i > 0 ? "," : "").append(d.getMimeType(i));
                int count = clip.getItemCount();
                String text = item.getText() == null ? null : item.getText().toString();
                if (text != null && text.length() > 200) text = "(long) textlen=" + text.length() + " textsha=" + hex(text.getBytes());
                String html = item.getHtmlText();
                if (html != null && html.length() > 200) html = "(long) htmllen=" + html.length();
                String image = "";
                if (item.getUri() != null) try (InputStream in = getContentResolver().openInputStream(item.getUri())) {
                    byte[] b = in.readAllBytes();
                    image = " image=" + b.length + " sha=" + hex(b) + " uri=" + item.getUri().getScheme() + "/" + getContentResolver().getType(item.getUri());
                }
                System.out.println("[hello-clip] got types=" + types + " text=" + text + " html=" + html + image + " items=" + count);
                for (int i = 1; i < count; i++) {  // the other items: the copied files
                    Uri u = clip.getItemAt(i).getUri();
                    String name = null;
                    try (android.database.Cursor c = getContentResolver().query(u, null, null, null, null)) { if (c != null && c.moveToFirst()) name = c.getString(c.getColumnIndex("_display_name")); }
                    try (InputStream in = getContentResolver().openInputStream(u)) {
                        byte[] b = in.readAllBytes();
                        System.out.println("[hello-clip] item " + i + " name=" + name + " type=" + getContentResolver().getType(u) + " len=" + b.length + " sha=" + hex(b));
                    }
                }
                if (text != null && text.startsWith("go-html")) pending = "html";
                else if (text != null && text.startsWith("go-image")) pending = "image";
                else if (text != null && text.startsWith("go-files")) pending = "files";
                else if (text != null && text.startsWith("go-bigtext")) pending = "bigtext";
                else if (text != null && text.startsWith("go-bightml")) pending = "bightml";
                else if (text != null && text.startsWith("go-bigimage")) pending = "bigimage";
                if (pending != null) System.out.println("[hello-clip] armed " + pending);
            } catch (Exception e) {
                System.out.println("[hello-clip] error " + e);
            }
        });
        System.out.println("[hello-clip] ready");
    }
}
