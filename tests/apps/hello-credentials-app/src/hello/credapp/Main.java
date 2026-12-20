package hello.credapp;

import android.app.Activity;
import android.content.pm.PackageManager;
import android.credentials.CreateCredentialRequest;
import android.credentials.CreateCredentialResponse;
import android.credentials.Credential;
import android.credentials.CredentialManager;
import android.credentials.CredentialOption;
import android.credentials.GetCredentialRequest;
import android.credentials.GetCredentialResponse;
import android.os.Bundle;
import android.os.OutcomeReceiver;
import android.widget.TextView;
import java.security.KeyFactory;
import java.security.MessageDigest;
import java.security.Signature;
import java.security.spec.X509EncodedKeySpec;
import java.util.Base64;

/**
 * The relying-party app of tests/vm/credentials.py: asks the platform CredentialManager. Extra `act`: password-create, password-get, passkey (create a passkey,
 * then sign in with it and check the signature against the public key the creation returned). Prints `[cred] ...` lines; `[cred] cert=` is this app's own
 * signing certificate, to compare with what the provider saw in CallingAppInfo.
 */
public class Main extends Activity {
    private static final String PASSKEY = "androidx.credentials.TYPE_PUBLIC_KEY_CREDENTIAL", REQUEST_JSON = "androidx.credentials.BUNDLE_KEY_REQUEST_JSON";

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        TextView text = new TextView(this);
        text.setText("credential-client");
        setContentView(text);
        try {
            byte[] der = getPackageManager().getPackageInfo(getPackageName(), PackageManager.GET_SIGNING_CERTIFICATES).signingInfo.getApkContentsSigners()[0].toByteArray();
            StringBuilder hex = new StringBuilder();
            for (byte b : MessageDigest.getInstance("SHA-256").digest(der)) hex.append(String.format("%02x", b));
            System.out.println("[cred] cert=" + hex);
        } catch (Exception unreadable) { System.out.println("[cred] cert=none " + unreadable); }
        CredentialManager manager = getSystemService(CredentialManager.class);
        System.out.println("[cred] manager=" + (manager != null));
        try {
            String act = String.valueOf(getIntent().getStringExtra("act"));
            if (act.equals("password-create")) {
                Bundle data = new Bundle();
                data.putString("androidx.credentials.BUNDLE_KEY_ID", "carol@example.com");
                data.putString("androidx.credentials.BUNDLE_KEY_PASSWORD", "c4rol-pw");
                create(manager, Credential.TYPE_PASSWORD_CREDENTIAL, data, null);
            } else if (act.equals("password-get")) {
                get(manager, Credential.TYPE_PASSWORD_CREDENTIAL, new Bundle(), null);
            } else if (act.equals("passkey")) {
                Bundle data = new Bundle();
                data.putString(REQUEST_JSON, "example.com");
                create(manager, PASSKEY, data, publicKey -> {
                    Bundle request = new Bundle();
                    request.putString(REQUEST_JSON, "challenge-42");
                    get(manager, PASSKEY, request, publicKey);
                });
            }
        } catch (Throwable e) { System.out.println("[cred] GET FAILED no credential service " + e); }
    }

    private void create(CredentialManager manager, String type, Bundle data, java.util.function.Consumer<String> then) {
        CreateCredentialRequest request = new CreateCredentialRequest.Builder(type, data, new Bundle()).setIsSystemProviderRequired(false).build();
        manager.createCredential(this, request, null, getMainExecutor(), new OutcomeReceiver<CreateCredentialResponse, android.credentials.CreateCredentialException>() {
            @Override public void onResult(CreateCredentialResponse response) {
                String json = response.getData().getString("androidx.credentials.BUNDLE_KEY_REGISTRATION_RESPONSE_JSON");
                System.out.println("[cred] CREATED " + (type.equals(PASSKEY) ? "passkey " + json : "password " + response.getData().getString("androidx.credentials.BUNDLE_KEY_ID")));
                if (then != null) then.accept(json.split("\"publicKey\":\"")[1].split("\"")[0]);
            }
            @Override public void onError(android.credentials.CreateCredentialException e) { System.out.println("[cred] CREATE FAILED " + e.getType() + " " + e.getMessage()); }
        });
    }

    private void get(CredentialManager manager, String type, Bundle retrieval, String publicKey) {
        GetCredentialRequest request = new GetCredentialRequest.Builder(new Bundle()).addCredentialOption(new CredentialOption.Builder(type, retrieval, new Bundle()).setIsSystemProviderRequired(false).build()).build();
        manager.getCredential(this, request, null, getMainExecutor(), new OutcomeReceiver<GetCredentialResponse, android.credentials.GetCredentialException>() {
            @Override public void onResult(GetCredentialResponse response) {
                Credential credential = response.getCredential();
                if (publicKey == null) {
                    System.out.println("[cred] GOT password " + credential.getData().getString("androidx.credentials.BUNDLE_KEY_ID") + "/" + credential.getData().getString("androidx.credentials.BUNDLE_KEY_PASSWORD"));
                    return;
                }
                try {
                    String json = credential.getData().getString("androidx.credentials.BUNDLE_KEY_AUTHENTICATION_RESPONSE_JSON");
                    byte[] signature = Base64.getDecoder().decode(json.split("\"signature\":\"")[1].split("\"")[0]);
                    Signature verifier = Signature.getInstance("SHA256withECDSA");
                    verifier.initVerify(KeyFactory.getInstance("EC").generatePublic(new X509EncodedKeySpec(Base64.getDecoder().decode(publicKey))));
                    verifier.update(retrieval.getString(REQUEST_JSON).getBytes());
                    System.out.println("[cred] GOT passkey verified=" + verifier.verify(signature));
                } catch (Exception bad) { System.out.println("[cred] GOT passkey verified=false " + bad); }
            }
            @Override public void onError(android.credentials.GetCredentialException e) { System.out.println("[cred] GET FAILED " + e.getType() + " " + e.getMessage()); }
        });
    }
}
