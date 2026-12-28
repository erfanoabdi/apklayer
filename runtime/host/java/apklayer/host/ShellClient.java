package apklayer.host;

import java.io.IOException;
import java.net.UnixDomainSocketAddress;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.SocketChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.concurrent.ConcurrentLinkedQueue;

/**
 * Pure-Java client of apklayer-shell (bridge/shell/shell.h documents the protocol): takes over the input, state and size of the instance's
 * display window (the frames are SurfaceFlinger's, shown by the shell from dmabufs), and relays input, clipboard, IME and vsync.
 */
final class ShellClient {
    private static final int HELLO = 1, ATTACH_INPUT = 9, WINDOW_SIZE = 10;
    /** The title the display HAL gives its window (bridge/hals/graphics display, opened by the composer). */
    private static final byte[] DISPLAY_WINDOW = System.getProperty("apklayer.displaywindow", "apklayer").getBytes(StandardCharsets.UTF_8);
    private static final int INPUT = 101, CLOSE = 103, KEY = 105, SCROLL = 106, TABLET = 117,
            CONFIGURE = 107, STATE = 108, CLIPBOARD = 109, CLIPBOARD_SET = 5, CLIPBOARD_RICH = 130, CLIPBOARD_SET_RICH = 60, DRAG_OUT = 61, DRAG_ICON = 62, DROP = 131, DRAG = 132, PRIMARY_SET = 63, PRIMARY_PASTE = 133, TEXT_INPUT = 6, IME = 110, TOUCH = 111,
            LAYOUT = 118, PAD_DEVICE = 119, PAD_EVENT = 120, PAD_RUMBLE = 19, DISPLAY = 112, VSYNC = 113, VSYNC_REQUEST = 7, DECOR_DARK = 13, WINDOW_MODE = 15, NAVBAR = 16, FULLSCREEN = 18;
    private static final int POINTER_CAPTURE = 20, MOUSE = 121;
    private static final int WINDOW_ID = 1;

    private final SocketChannel channel;
    private final ConcurrentLinkedQueue<int[]> input = new ConcurrentLinkedQueue<>();
    private final ConcurrentLinkedQueue<Object[]> imeIn = new ConcurrentLinkedQueue<>();
    private final ConcurrentLinkedQueue<String> clipboardIn = new ConcurrentLinkedQueue<>();
    /** A selection with HTML and/or an image (type 130): the text and the paths of the files the shell wrote (empty: absent). */
    record ClipRich(String text, String htmlPath, String imageMime, String imagePath, String textPath, String filesDir) {}
    private final ConcurrentLinkedQueue<ClipRich> clipboardRichIn = new ConcurrentLinkedQueue<>();
    record Hover(boolean over, int x, int y, String mime) {}
    private final ConcurrentLinkedQueue<Hover> hoverIn = new ConcurrentLinkedQueue<>();
    private final ConcurrentLinkedQueue<Paste> pasteIn = new ConcurrentLinkedQueue<>();
    private final ConcurrentLinkedQueue<Drop> dropIn = new ConcurrentLinkedQueue<>();
    private final ConcurrentLinkedQueue<String> layoutIn = new ConcurrentLinkedQueue<>();
    private volatile boolean closed;
    private volatile int refreshMhz;
    private HostVsync vsync;
    private int width, height;

    private ShellClient(SocketChannel channel) {
        this.channel = channel;
    }

    /** Connects to the session's shell, or returns null if none is running (headless). */
    static ShellClient connect(String pkg) {
        String path = System.getProperty("apklayer.shell");
        if (path == null) {
            String rt = System.getenv("XDG_RUNTIME_DIR");
            if (rt == null) return null;
            path = rt + "/apklayer/shell.sock";
        }
        if (!Files.exists(Path.of(path))) return null;
        try {
            SocketChannel ch = SocketChannel.open(UnixDomainSocketAddress.of(path));
            ShellClient c = new ShellClient(ch);
            byte[] name = pkg.getBytes(StandardCharsets.UTF_8);
            c.send(HELLO, buf(4 + name.length).putInt((int) ProcessHandle.current().pid()).put(name));
            c.vsync = HostVsync.start(c);
            Thread reader = new Thread(c::readLoop, "apklayer-shell-reader");
            reader.setDaemon(true);
            reader.start();
            return c;
        } catch (IOException e) {
            System.out.println("[apklayer] shell unavailable: " + e);
            return null;
        }
    }

    /** The window is the display of the instance's SurfaceFlinger (shown by its HWC); this app takes over that window's input, state and size. */
    void createWindow(int w, int h, String title) throws IOException {
        width = w;
        height = h;
        send(ATTACH_INPUT, buf(4 + DISPLAY_WINDOW.length).putInt(WINDOW_ID).put(DISPLAY_WINDOW));
    }

    /** Next input event {type, a, b, 0} (see shell.c), or null. */
    int[] poll() {
        return input.poll();
    }

    /** Text the system selection changed to (from the shell), or null. */
    String pollClipboard() {
        return clipboardIn.poll();
    }

    /** A rich selection from the shell, or null. */
    ClipRich pollClipboardRich() {
        return clipboardRichIn.poll();
    }

    /** A drag and drop from the desktop: where (window pixels) and what. */
    record Drop(int x, int y, ClipRich clip) {}

    /** A middle click: where (window pixels) and the primary selection's text. */
    record Paste(int x, int y, String text) {}

    Paste pollPaste() {
        return pasteIn.poll();
    }

    /** The app's text selection: the shell owns the primary selection. */
    void sendPrimary(String text) {
        try {
            byte[] utf8 = text.getBytes(StandardCharsets.UTF_8);
            if (utf8.length <= 60000) send(PRIMARY_SET, buf(utf8.length).put(utf8));
        } catch (IOException e) {
            System.out.println("[apklayer] primary selection send failed: " + e);
        }
    }

    Hover pollHover() {
        return hoverIn.poll();
    }

    Drop pollDrop() {
        return dropIn.poll();
    }

    /** {u32 text len} text, html path, image mime, image path, text path, files dir (NUL terminated), at `from`; null when short. */
    private static ClipRich clipRich(ByteBuffer body, int from, int len) {
        byte[] raw = body.array();
        int tl = Math.min(body.getInt(from), len - from - 4), text = from + 4;
        String[] rest = new String(raw, text + tl, len - text - tl, StandardCharsets.UTF_8).split("\0", -1);
        return rest.length < 5 ? null : new ClipRich(new String(raw, text, tl, StandardCharsets.UTF_8), rest[0], rest[1], rest[2], rest[3], rest[4]);
    }

    /** The language tag of the keyboard layout now in use (the shell's xkb group), or null. */
    String pollLayout() {
        return layoutIn.poll();
    }

    /** The app copied text: the shell becomes the selection owner. */
    void sendClipboard(String text) {
        try {
            byte[] utf8 = text.getBytes(StandardCharsets.UTF_8);
            send(CLIPBOARD_SET, buf(utf8.length).put(utf8));
        } catch (IOException e) {
            System.out.println("[apklayer] clipboard send failed: " + e);
        }
    }

    /** The app copied HTML and/or an image: files in the shell's clip directory (HostClipboard); the shell reads and unlinks them. */
    /** The picture the desktop drag about to start shows; pixels: w * h premultiplied RGBA in the clip directory. */
    void sendDragIcon(int w, int h, int x, int y, String pixels) {
        try {
            byte[] path = (pixels + "\0").getBytes(StandardCharsets.UTF_8);
            send(DRAG_ICON, buf(16 + path.length).putInt(w).putInt(h).putInt(x).putInt(y).put(path));
        } catch (IOException e) {
            System.out.println("[apklayer] drag icon not sent: " + e);
        }
    }

    /** drag: not a copy, the app's drag going on to the desktop. */
    void sendClipboardRich(String text, String htmlPath, String imageMime, String imagePath, String textPath, String filesDir, boolean drag) {
        try {
            byte[] t = text.getBytes(StandardCharsets.UTF_8), rest = (htmlPath + "\0" + imageMime + "\0" + imagePath + "\0" + textPath + "\0" + filesDir + "\0").getBytes(StandardCharsets.UTF_8);
            send(drag ? DRAG_OUT : CLIPBOARD_SET_RICH, buf(4 + t.length + rest.length).putInt(t.length).put(t).put(rest));
        } catch (IOException e) {
            System.out.println("[apklayer] clipboard send failed: " + e);
        }
    }

    /** IME event {delete_before, delete_after, commit, preedit}, or null. */
    Object[] pollIme() {
        return imeIn.poll();
    }

    /** The app wants its window this logical shape (orientation request): the shell fits it to the screen and answers with a configure. */
    void sendWindowSize(int w, int h) {
        try {
            send(WINDOW_SIZE, buf(12).putInt(WINDOW_ID).putInt(w).putInt(h));
        } catch (IOException e) {
            // shell gone: the read loop notices
        }
    }

    /** The window style (HostConfiguration.windowMode of this app: auto, desktop or mobile): the shell lays the window out in it, live. */
    void sendWindowMode(String mode, String navbar) {
        try {
            send(WINDOW_MODE, buf(12).putInt(WINDOW_ID).putInt(mode.equals("mobile") ? 2 : mode.equals("desktop") ? 1 : 0)
                    .putInt(navbar.equals("on") ? 1 : navbar.equals("off") ? 2 : 0));
        } catch (IOException e) {
            // shell gone: the read loop notices
        }
    }

    /** The app hides or shows the navigation bar (immersive mode, WindowInsetsController). */
    void sendNavigationBar(boolean visible) {
        try {
            send(NAVBAR, buf(8).putInt(WINDOW_ID).putInt(visible ? 1 : 0));
        } catch (IOException e) {
            // shell gone: the read loop notices
        }
    }

    /** A gamepad's rumble (InputDevice.getVibratorManager): strong and weak motor 0..65535 for ms (0: stop). */
    void sendPadRumble(int dev, int strong, int weak, int ms) {
        try {
            send(PAD_RUMBLE, buf(16).putInt(dev).putInt(strong).putInt(weak).putInt(ms));
        } catch (IOException e) {
            // shell gone: the read loop notices
        }
    }

    /** The app captures the mouse (View.requestPointerCapture) or lets it go: the shell locks the pointer to the window. */
    void sendPointerCapture(boolean on) {
        try {
            send(POINTER_CAPTURE, buf(8).putInt(WINDOW_ID).putInt(on ? 1 : 0));
        } catch (IOException e) {
            // shell gone: the read loop notices
        }
    }

    /** The app goes fullscreen (hides the status bar) or leaves it: the shell asks the compositor for a fullscreen window. */
    /** MSG_ACTIVATE for this client's own window (activation.c). */
    void sendActivate() {
        try { send(12, buf(5).put((byte) 0).putInt(WINDOW_ID)); }
        catch (IOException gone) { System.out.println("[apklayer] window not raised: " + gone); }
    }

    void sendFullscreen(boolean on) {
        try {
            send(FULLSCREEN, buf(8).putInt(WINDOW_ID).putInt(on ? 1 : 0));
        } catch (IOException e) {
            // shell gone: the read loop notices
        }
    }

    /** The instance's colour scheme (HostConfiguration): the shell draws the window's title bar to match. */
    void sendDecorDark(boolean dark) {
        try {
            send(DECOR_DARK, buf(8).putInt(WINDOW_ID).putInt(dark ? 2 : 1));
        } catch (IOException e) {
            // shell gone: the read loop notices
        }
    }

    /** The focused field's text around the cursor (UTF-16 cursor and anchor in it, as Qt's): state 3 of TEXT_INPUT, then the UTF-8 text. */
    void sendSurrounding(int cursor, int anchor, String text) {
        try {
            byte[] utf8 = text.getBytes(StandardCharsets.UTF_8);
            send(TEXT_INPUT, buf(16 + utf8.length).putInt(WINDOW_ID).putInt(3).putInt(cursor).putInt(anchor).put(utf8));
        } catch (IOException e) {
            System.out.println("[apklayer] text input send failed: " + e);
        }
    }

    /** The text cursor (x, top, bottom in the app's screen pixels): state 5 of TEXT_INPUT. */
    void sendCursor(int x, int top, int bottom) {
        try {
            send(TEXT_INPUT, buf(20).putInt(WINDOW_ID).putInt(5).putInt(x).putInt(top).putInt(bottom));
        } catch (IOException e) {
            System.out.println("[apklayer] text input send failed: " + e);
        }
    }

    /** state 1: a text field took focus (its EditorInfo's inputType, imeOptions), 0: none has it, 2: show the keyboard again (showSoftInput), 4: hide it (hideSoftInputFromWindow; the field keeps focus). */
    void sendTextInput(int state, int inputType, int imeOptions) {
        try {
            send(TEXT_INPUT, buf(16).putInt(WINDOW_ID).putInt(state).putInt(inputType).putInt(imeOptions));
        } catch (IOException e) {
            System.out.println("[apklayer] text input send failed: " + e);
        }
    }

    /** The native Choreographer wants the next frame: the shell answers with the compositor's frame callback. */
    void sendVsyncRequest() {
        sendVsyncRequest(WINDOW_ID);
    }

    /** The same under another id, which the answer carries (HostFrames: the Java Choreographer's). */
    void sendVsyncRequest(int id) {
        try {
            send(VSYNC_REQUEST, buf(4).putInt(id));
        } catch (IOException e) {
            // shell gone: the read loop notices
        }
    }

    boolean closed() {
        return closed;
    }

    int refreshMhz() {
        return refreshMhz;
    }

    private void readLoop() {
        ByteBuffer head = buf(8);
        try {
            while (true) {
                head.clear();
                readFully(head);
                int type = head.getInt(0), len = head.getInt(4);
                ByteBuffer body = buf(len);
                readFully(body);
                if (type == INPUT) {
                    input.add(new int[] {body.getInt(4), body.getInt(8), body.getInt(12), 0});
                } else if (type == KEY) {
                    // {12, action, android keycode, unicode, android meta}
                    input.add(new int[] {12, body.getInt(4), body.getInt(8), body.getInt(12),
                            body.getInt(16)});
                } else if (type == SCROLL) {
                    // {13, x, y, vscroll*10000, hscroll*10000, android meta}
                    input.add(new int[] {13, body.getInt(4), body.getInt(8), body.getInt(12),
                            body.getInt(16), len >= 24 ? body.getInt(20) : 0});
                } else if (type == MOUSE) {
                    // {20, kind, a, b, x, y} (HostMouse)
                    input.add(new int[] {20, body.getInt(4), body.getInt(8), body.getInt(12), body.getInt(16), body.getInt(20)});
                } else if (type == TABLET) {
                    // {17, action, x, y, tool, buttons, pressure*10000, distance*10000, tilt x deg*100, tilt y deg*100, rotation deg*100, slider*10000, tool wheel clicks}
                    int[] ev = new int[13];
                    ev[0] = 17;
                    for (int i = 1; i < 13; i++) ev[i] = body.getInt(4 * i);
                    input.add(ev);
                } else if (type == PAD_DEVICE) {
                    // {18, dev, added, vendor, product, version, naxes, rumble, {code, min, max, flat, value}[naxes], name bytes...}
                    byte[] raw = body.array();
                    int added = len >= 8 ? body.getInt(4) : 0, naxes = added != 0 ? body.getInt(20) : 0, names = added != 0 ? 28 + 20 * naxes : len;
                    int[] ev = new int[(added != 0 ? 8 + 5 * naxes : 3) + Math.max(0, len - names)];
                    ev[0] = 18;
                    for (int i = 1; i < (added != 0 ? 8 + 5 * naxes : 3); i++) ev[i] = body.getInt(4 * (i - 1));
                    for (int i = names; i < len; i++) ev[(added != 0 ? 8 + 5 * naxes : 3) + i - names] = raw[i] & 0xff;
                    input.add(ev);
                } else if (type == PAD_EVENT) {
                    // {19, dev, {evdev type, code, value}*}
                    int[] ev = new int[1 + len / 4];
                    ev[0] = 19;
                    for (int i = 1; i < ev.length; i++) ev[i] = body.getInt(4 * (i - 1));
                    input.add(ev);
                } else if (type == CONFIGURE) {
                    // {14, w, h, scale*100, density dpi (0: 160 x scale), navigation bar px (0: none), output w, h px (0: unknown),
                    //  host keyboard px (0: none), mobile style}
                    input.add(new int[] {14, body.getInt(4), body.getInt(8), body.getInt(12),
                            len >= 24 ? body.getInt(16) : 0, len >= 24 ? body.getInt(20) : 0,
                            len >= 36 ? body.getInt(28) : 0, len >= 36 ? body.getInt(32) : 0, len >= 40 ? body.getInt(36) : 0,
                            len >= 28 ? body.getInt(24) : 0});
                } else if (type == TOUCH) {
                    // {16, action, finger, x, y}
                    input.add(new int[] {16, body.getInt(4), body.getInt(8), body.getInt(12), body.getInt(16)});
                } else if (type == IME) {
                    // {id, delete_before, delete_after} utf8 commit \0 utf8 preedit
                    byte[] raw = body.array();
                    int split = 12;
                    while (split < len && raw[split] != 0) split++;
                    imeIn.add(new Object[] {body.getInt(4), body.getInt(8),
                            new String(raw, 12, split - 12, StandardCharsets.UTF_8),
                            split + 1 <= len ? new String(raw, split + 1, len - split - 1, StandardCharsets.UTF_8) : ""});
                } else if (type == CLIPBOARD) {
                    clipboardIn.add(new String(body.array(), 0, len, StandardCharsets.UTF_8));
                } else if (type == PRIMARY_PASTE && len >= 12) {
                    pasteIn.add(new Paste(body.getInt(4), body.getInt(8), new String(body.array(), 12, len - 12, StandardCharsets.UTF_8)));
                } else if (type == DRAG && len >= 16) {
                    hoverIn.add(new Hover(body.getInt(4) != 0, body.getInt(8), body.getInt(12), new String(body.array(), 16, len - 16, StandardCharsets.UTF_8)));
                } else if (type == DROP && len >= 16) {
                    ClipRich clip = clipRich(body, 12, len);
                    if (clip != null) dropIn.add(new Drop(body.getInt(4), body.getInt(8), clip));
                } else if (type == CLIPBOARD_RICH && len >= 4) {
                    ClipRich clip = clipRich(body, 0, len);
                    if (clip != null) clipboardRichIn.add(clip);
                } else if (type == LAYOUT) {
                    layoutIn.add(new String(body.array(), 4, len - 4, StandardCharsets.UTF_8));
                } else if (type == STATE) {
                    // {15, flags}: bit0 active, bit1 minimized
                    input.add(new int[] {15, body.getInt(4)});
                } else if (type == DISPLAY) {
                    refreshMhz = body.getInt(0);
                    if (vsync != null) vsync.display(refreshMhz);
                } else if (type == VSYNC) {
                    if (body.getInt(0) == HostFrames.REQUEST_ID) HostFrames.frame();
                    else if (vsync != null) vsync.vsync(body.getInt(4));
                } else if (type == CLOSE) {
                    System.out.println("[apklayer] the desktop closed the window");
                    closed = true;
                }
                if (type != VSYNC) LoopWake.wake();  // the run loop takes what was queued (a vsync goes to native code, 60 times a second)
            }
        } catch (IOException e) {
            System.out.println("[apklayer] shell connection lost: " + e.getMessage());
            closed = true; // shell went away
            LoopWake.wake();
        }
    }

    private void readFully(ByteBuffer b) throws IOException {
        while (b.hasRemaining()) {
            if (channel.read(b) < 0) throw new IOException("closed");
        }
    }

    private synchronized void send(int type, ByteBuffer payload) throws IOException {
        payload.flip();
        ByteBuffer msg = buf(8 + payload.remaining()).putInt(type).putInt(payload.remaining()).put(payload);
        msg.flip();
        while (msg.hasRemaining()) channel.write(msg);
    }

    private static ByteBuffer buf(int n) {
        return ByteBuffer.allocate(n).order(ByteOrder.LITTLE_ENDIAN);
    }
}
