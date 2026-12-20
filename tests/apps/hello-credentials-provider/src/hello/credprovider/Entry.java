package hello.credprovider;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.credentials.CreateCredentialResponse;
import android.credentials.Credential;
import android.credentials.CredentialOption;
import android.credentials.GetCredentialResponse;
import android.os.Bundle;
import android.service.credentials.CallingAppInfo;
import android.service.credentials.CreateCredentialRequest;
import android.service.credentials.CredentialProviderService;
import android.service.credentials.GetCredentialRequest;
import java.security.KeyFactory;
import java.security.KeyPair;
import java.security.KeyPairGenerator;
import java.security.MessageDigest;
import java.security.PrivateKey;
import java.security.Signature;
import java.security.spec.PKCS8EncodedKeySpec;
import java.util.Base64;

/** The screen a picked entry opens (the hub starts its PendingIntent with the provider request as extra); it answers with the credential at once. */
public class Entry extends Activity {
    static final String ID = "androidx.credentials.BUNDLE_KEY_ID", PASSWORD = "androidx.credentials.BUNDLE_KEY_PASSWORD", REQUEST_JSON = "androidx.credentials.BUNDLE_KEY_REQUEST_JSON",
            REGISTRATION = "androidx.credentials.BUNDLE_KEY_REGISTRATION_RESPONSE_JSON", AUTHENTICATION = "androidx.credentials.BUNDLE_KEY_AUTHENTICATION_RESPONSE_JSON";

    static SharedPreferences prefs(Context c) { return c.getSharedPreferences("credentials", MODE_PRIVATE); }

    /** The SHA-256 of the caller's first signing certificate, as CallingAppInfo carries it. */
    static String cert(CallingAppInfo info) {
        try {
            byte[] der = info.getSigningInfo().getApkContentsSigners()[0].toByteArray();
            StringBuilder hex = new StringBuilder();
            for (byte b : MessageDigest.getInstance("SHA-256").digest(der)) hex.append(String.format("%02x", b));
            return hex.toString();
        } catch (Exception unreadable) { android.content.pm.SigningInfo si = info.getSigningInfo(); return "none " + unreadable + " scheme=" + (si == null ? "null" : si.getSchemeVersion() + " signers=" + java.util.Arrays.toString(si.getApkContentsSigners()) + " multi=" + si.hasMultipleSigners()); }
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        Intent in = getIntent(), out = new Intent();
        String kind = in.getStringExtra("kind");
        try {
            if (in.getAction().startsWith("get-")) {
                GetCredentialRequest request = in.getParcelableExtra(CredentialProviderService.EXTRA_GET_CREDENTIAL_REQUEST, GetCredentialRequest.class);
                System.out.println("[cp] ENTRY get " + kind + " calling=" + getCallingPackage() + " app=" + request.getCallingAppInfo().getPackageName() + " cert=" + cert(request.getCallingAppInfo()));
                Bundle data = new Bundle();
                Credential credential;
                if ("password".equals(kind)) {
                    data.putString(ID, "alice@example.com"); data.putString(PASSWORD, "s3cret!");
                    credential = new Credential(Credential.TYPE_PASSWORD_CREDENTIAL, data);
                } else {
                    String challenge = null;
                    for (CredentialOption option : request.getCredentialOptions()) if (Provider.PASSKEY.equals(option.getType())) challenge = option.getCredentialRetrievalData().getString(REQUEST_JSON);
                    SharedPreferences p = prefs(this);
                    PrivateKey key = KeyFactory.getInstance("EC").generatePrivate(new PKCS8EncodedKeySpec(Base64.getDecoder().decode(p.getString("passkey", ""))));
                    Signature signer = Signature.getInstance("SHA256withECDSA");
                    signer.initSign(key);
                    signer.update(String.valueOf(challenge).getBytes());
                    data.putString(AUTHENTICATION, "{\"id\":\"" + p.getString("id", "") + "\",\"signature\":\"" + Base64.getEncoder().encodeToString(signer.sign()) + "\"}");
                    credential = new Credential(Provider.PASSKEY, data);
                }
                out.putExtra(CredentialProviderService.EXTRA_GET_CREDENTIAL_RESPONSE, new GetCredentialResponse(credential));
            } else {
                CreateCredentialRequest request = in.getParcelableExtra(CredentialProviderService.EXTRA_CREATE_CREDENTIAL_REQUEST, CreateCredentialRequest.class);
                System.out.println("[cp] ENTRY create " + kind + " calling=" + getCallingPackage() + " app=" + request.getCallingAppInfo().getPackageName() + " cert=" + cert(request.getCallingAppInfo()));
                Bundle response = new Bundle();
                if ("password".equals(kind)) {
                    prefs(this).edit().putString("saved-id", request.getData().getString(ID)).putString("saved-password", request.getData().getString(PASSWORD)).apply();
                    System.out.println("[cp] SAVED password " + request.getData().getString(ID));
                    response.putString(ID, request.getData().getString(ID));
                } else {
                    KeyPairGenerator generator = KeyPairGenerator.getInstance("EC");
                    generator.initialize(256);
                    KeyPair pair = generator.generateKeyPair();
                    String id = Base64.getUrlEncoder().withoutPadding().encodeToString(MessageDigest.getInstance("SHA-256").digest(pair.getPublic().getEncoded()));
                    prefs(this).edit().putString("passkey", Base64.getEncoder().encodeToString(pair.getPrivate().getEncoded())).putString("id", id)
                            .putString("rp", String.valueOf(request.getData().getString(REQUEST_JSON))).apply();
                    System.out.println("[cp] SAVED passkey " + id);
                    response.putString(REGISTRATION, "{\"id\":\"" + id + "\",\"publicKey\":\"" + Base64.getEncoder().encodeToString(pair.getPublic().getEncoded()) + "\"}");
                }
                out.putExtra(CredentialProviderService.EXTRA_CREATE_CREDENTIAL_RESPONSE, new CreateCredentialResponse(response));
            }
            setResult(RESULT_OK, out);
        } catch (Exception failed) {
            System.out.println("[cp] ENTRY failed " + failed);
            setResult(RESULT_CANCELED);
        }
        finish();
    }
}
