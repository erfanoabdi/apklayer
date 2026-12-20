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

    /** SPEECHD_ADDRESS (unix_socket:path=...), else $XDG_RUNTIME_DIR/speech-dispatcher/speechd.sock, else the old ~/.cache/speech-dispatcher one. */
    private static String socketPath() {
        String address = System.getenv("SPEECHD_ADDRESS");
        if (address != null && address.startsWith("unix_socket:path=")) return address.substring("unix_socket:path=".length());
        String run = System.getenv("XDG_RUNTIME_DIR");
        if (run != null && !run.isEmpty()) return run + "/speech-dispatcher/speechd.sock";
        return System.getProperty("user.home") + "/.cache/speech-dispatcher/speechd.sock";
    }

    private static SocketChannel open(String path) throws IOException {
        try {  // java.net.UnixDomainSocketAddress is in the JVM the app runs on, not in the SDK's android.jar
            SocketAddress address = (SocketAddress) Class.forName("java.net.UnixDomainSocketAddress").getMethod("of", String.class).invoke(null, path);
            return SocketChannel.open(address);
        } catch (ReflectiveOperationException e) { throw new IOException(e); }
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
                    ProcessBuilder pb = new ProcessBuilder(daemon, "--spawn").redirectErrorStream(true);
                    pb.redirectOutput(ProcessBuilder.Redirect.DISCARD).redirectInput(new File("/dev/null"));
                    pb.start().waitFor();
                } catch (IOException | InterruptedException e) { throw new IOException("speech-dispatcher cannot start", e); }
            }
            try { Thread.sleep(100); } catch (InterruptedException e) { throw new IOException(e); }
        }
        throw failure;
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
