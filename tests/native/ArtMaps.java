import java.io.*;
import java.nio.file.*;

/** A real HotSpot process must present ART to app file APIs without losing its mappings. */
class ArtMaps {
    public static void main(String[] args) throws Exception {
        String art = "/apex/com.android.art/" + (System.getProperty("sun.arch.data.model").equals("64") ? "lib64" : "lib") + "/libopenjdkjvm.so";
        for (String path : new String[]{"/proc/self/maps", "/proc/thread-self/maps"}) {
            StringBuilder maps = new StringBuilder();
            try (BufferedReader in = new BufferedReader(new FileReader(path))) {
                String line;
                while ((line = in.readLine()) != null) maps.append(line).append('\n');
            }
            String text = maps.toString();
            if (!text.contains(art) || text.contains("libjvm.so") ||
                text.contains("libjava.so") || text.contains("/lib/modules") || text.contains(".jsa"))
                throw new AssertionError("Runtime maps identity: " + path);
            try (InputStream in = Files.newInputStream(Path.of(path))) {
                if (!new String(in.readAllBytes()).contains(art))
                    throw new AssertionError("NIO runtime identity");
            }
        }
        byte[] exe = Files.readAllBytes(Path.of("/proc/self/exe"));  // the app_process64 stand-in (proc_view.c), not the JDK's launcher
        if (exe.length > 256 || exe[0] != 0x7f || exe[1] != 'E')
            throw new AssertionError("/proc/self/exe opens the host's java: " + exe.length + " bytes");
        System.out.println("PASS real JVM: FileReader and NIO see ART without JDK mappings");
    }
}
