// apklayer.host.JdkPatch's HttpURLConnection: a streaming POST answered with 302 follows as a GET, as Android's does (NewPipe's videos got "Response code:
// 302"); 307 keeps the method and the body, so it still cannot be followed. Run by meson (suite bionic) with the built jdk-patch.
import com.sun.net.httpserver.HttpServer;
import java.net.*;
public class RedirectTest {
    public static void main(String[] args) throws Exception {
        HttpServer server = HttpServer.create(new InetSocketAddress("127.0.0.1", 0), 0);
        server.createContext("/", x -> {
            x.getRequestBody().readAllBytes();
            String path = x.getRequestURI().getPath();
            if (path.equals("/end")) x.sendResponseHeaders(x.getRequestMethod().equals("GET") ? 200 : 500, -1);
            else { x.getResponseHeaders().add("Location", "/end"); x.sendResponseHeaders(Integer.parseInt(path.substring(1)), -1); }
            x.close();
        });
        server.start();
        for (int[] want : new int[][] {{301, 200}, {302, 200}, {303, 200}, {307, 307}}) {
            HttpURLConnection c = (HttpURLConnection) new URL("http://127.0.0.1:" + server.getAddress().getPort() + "/" + want[0]).openConnection();
            c.setRequestMethod("POST");
            c.setDoOutput(true);
            c.setFixedLengthStreamingMode(2);
            c.getOutputStream().write(new byte[] {'x', 0});
            if (c.getResponseCode() != want[1]) throw new AssertionError(want[0] + " -> " + c.getResponseCode());
        }
        server.stop(0);
        System.out.println("PASS");
    }
}
