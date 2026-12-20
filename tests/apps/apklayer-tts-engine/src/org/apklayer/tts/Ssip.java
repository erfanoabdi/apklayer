package org.apklayer.tts;

import java.io.Closeable;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.SocketAddress;
import java.nio.channels.Channels;
import java.nio.channels.SocketChannel;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

/** A speech-dispatcher SSIP client over its Unix socket (spd-say has no index marks): one connection, replies and notifications as line groups. */
final class Ssip implements Closeable {
    private final SocketChannel channel;
    private final InputStream in;
    private final OutputStream out;

    private Ssip(SocketChannel channel) throws IOException {
        this.channel = channel;
        in = Channels.newInputStream(channel);
        out = Channels.newOutputStream(channel);
    }

    /** The instance property apklayer.tts.socket (`apklayer prop set`: a private daemon, the test's), SPEECHD_ADDRESS (unix_socket:path=...),
     *  else the daemon's default $XDG_RUNTIME_DIR/speech-dispatcher/speechd.sock (the app has no XDG_RUNTIME_DIR: /run/user/<uid>). */
    private static String socketPath() {
        try {
            String v = (String) Class.forName("android.os.SystemProperties").getMethod("get", String.class, String.class).invoke(null, "apklayer.tts.socket", "");
            if (!v.isEmpty()) return v;
        } catch (ReflectiveOperationException | RuntimeException hidden) { /* the default */ }
        String address = System.getenv("SPEECHD_ADDRESS");
        if (address != null && address.startsWith("unix_socket:path=")) return address.substring("unix_socket:path=".length());
        return runDir() + "/speech-dispatcher/speechd.sock";
    }

    /** The desktop session's runtime dir: the app's environment has none, but the daemon needs it to find the sound server (PulseAudio/PipeWire). */
    private static String runDir() {
        String run = System.getenv("XDG_RUNTIME_DIR");
        if (run != null && !run.isEmpty()) return run;
        try { return "/run/user/" + java.nio.file.Files.getAttribute(java.nio.file.Path.of("/proc/self"), "unix:uid"); } catch (IOException | RuntimeException e) { return "/run/user/1000"; }
    }

    private static SocketChannel open(String path) throws IOException {
        try {  // java.net.UnixDomainSocketAddress is in the JVM the app runs on, not in the SDK's android.jar
            SocketAddress address = (SocketAddress) Class.forName("java.net.UnixDomainSocketAddress").getMethod("of", String.class).invoke(null, path);
            return SocketChannel.open(address);
        } catch (ReflectiveOperationException e) { throw new IOException(e); }
    }

    /** `--spawn`, and for a socket of the property apklayer.tts.socket its own --socket-path. */
    private static List<String> daemonArgs(String daemon, String path) {
        List<String> a = new ArrayList<>(List.of(daemon, "--spawn"));  // --spawn refuses another socket path: -d (detach) then
        if (!path.endsWith("/speech-dispatcher/speechd.sock")) a = new ArrayList<>(List.of(daemon, "-d", "-c", "unix_socket", "-S", path));
        return a;
    }

    /** Connects to the daemon, starting it (`speech-dispatcher --spawn`; the daemon ends itself when no client is left) when nobody listens. */
    static Ssip connect() throws IOException {
        String path = socketPath();
        IOException failure = null;
        for (int attempt = 0; attempt < 30; attempt++) {
            try { return new Ssip(open(path)); } catch (IOException e) { failure = e; }
            if (attempt == 0) {
                String daemon = new File("/usr/bin/speech-dispatcher").canExecute() ? "/usr/bin/speech-dispatcher" : "speech-dispatcher";  // the app's PATH is Android's
                try {
                    ProcessBuilder pb = new ProcessBuilder(daemonArgs(daemon, path)).redirectErrorStream(true);
                    pb.redirectInput(new File("/dev/null"));
                    pb.environment().putIfAbsent("XDG_RUNTIME_DIR", runDir());
                    if (daemonArgs(daemon, path).contains("-d")) {  // a private daemon: its own pid file (one daemon per runtime dir), the session's sound server
                        pb.environment().putIfAbsent("PULSE_SERVER", "unix:" + runDir() + "/pulse/native");
                        pb.environment().put("XDG_RUNTIME_DIR", new File(path).getParent());
                    }
                    Process p = pb.start();
                    String said = new String(p.getInputStream().readAllBytes(), StandardCharsets.UTF_8).trim();
                    int rc = p.waitFor();
                    if (rc != 0) throw new IOException("speech-dispatcher --spawn exited " + rc + ": " + said);
                } catch (IOException | InterruptedException e) { throw new IOException("speech-dispatcher cannot start", e); }
            }
            try { Thread.sleep(100); } catch (InterruptedException e) { throw new IOException(e); }
        }
        throw new IOException("no speech-dispatcher socket at " + path, failure);
    }

    synchronized void write(String s) throws IOException { out.write(s.getBytes(StandardCharsets.UTF_8)); out.flush(); }

    /** The next reply or notification: its lines ("249-text" ... "249 OK ..."), one group by status code. Null at end of stream. */
    List<String> read() throws IOException {
        List<String> group = new ArrayList<>();
        while (true) {
            int c;
            java.io.ByteArrayOutputStream bytes = new java.io.ByteArrayOutputStream();
            while ((c = in.read()) != '\n') { if (c < 0) return null; if (c != '\r') bytes.write(c); }
            String l = bytes.toString("UTF-8");
            group.add(l);
            if (l.length() >= 4 && l.charAt(3) == ' ') return group;
        }
    }

    /** A command and its reply; an IOException for a 4xx/5xx status. */
    List<String> command(String c) throws IOException {
        write(c + "\r\n");
        List<String> g;
        do { g = read(); if (g == null) throw new IOException("speech-dispatcher closed the connection"); } while (g.get(0).charAt(0) == '7');  // notifications of an earlier message
        String status = g.get(g.size() - 1);
        if (status.charAt(0) == '4' || status.charAt(0) == '5') throw new IOException(c + ": " + status);
        return g;
    }

    @Override public void close() { try { channel.close(); } catch (IOException ignored) { /* closing */ } }
}
