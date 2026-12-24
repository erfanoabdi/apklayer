package hello.nsc;

import android.app.Application;
import android.content.Context;
import java.security.KeyStore;
import java.security.cert.CertificateException;
import java.security.cert.CertificateFactory;
import java.security.cert.X509Certificate;
import javax.net.ssl.TrustManagerFactory;
import javax.net.ssl.X509TrustManager;

/** The default trust manager as an HTTP client takes it, in a content provider and in Application.onCreate: it has the CA of the app's network_security_config, and no other private one. */
public class App extends Application {
    @Override public void onCreate() { super.onCreate(); report("onCreate", this); }

    static void report(String where, Context context) {
        String result;
        try {
            TrustManagerFactory factory = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm());
            factory.init((KeyStore) null);
            X509TrustManager manager = (X509TrustManager) factory.getTrustManagers()[0];
            result = "own=" + trusts(manager, context, "leaf") + " other=" + trusts(manager, context, "other_leaf");
        } catch (Exception e) { result = "failed: " + e; }
        System.out.println("[nsc] " + (getProcessName().endsWith(":bg") ? "bg" : "main") + " " + where + " " + result);
    }

    private static boolean trusts(X509TrustManager manager, Context context, String name) throws Exception {
        X509Certificate leaf;
        try (java.io.InputStream in = context.getResources().openRawResource(context.getResources().getIdentifier(name, "raw", "hello.nsc"))) {
            leaf = (X509Certificate) CertificateFactory.getInstance("X.509").generateCertificate(in);
        }
        try { manager.checkServerTrusted(new X509Certificate[] {leaf}, "RSA"); return true; }
        catch (CertificateException refused) { return false; }
    }
}
