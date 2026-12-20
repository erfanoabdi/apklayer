package hello.credprovider;

import android.app.PendingIntent;
import android.app.slice.Slice;
import android.app.slice.SliceSpec;
import android.content.Intent;
import android.credentials.Credential;
import android.credentials.GetCredentialException;
import android.net.Uri;
import android.os.CancellationSignal;
import android.os.OutcomeReceiver;
import android.service.credentials.BeginCreateCredentialRequest;
import android.service.credentials.BeginCreateCredentialResponse;
import android.service.credentials.BeginGetCredentialOption;
import android.service.credentials.BeginGetCredentialRequest;
import android.service.credentials.BeginGetCredentialResponse;
import android.service.credentials.ClearCredentialStateRequest;
import android.credentials.CreateCredentialException;
import android.service.credentials.CreateEntry;
import android.service.credentials.CredentialEntry;
import android.service.credentials.CredentialProviderService;
import java.util.List;

/**
 * The credential provider of tests/vm/credentials.py: one saved password (alice) and a passkey it makes itself (software EC key in its preferences).
 * Entries are slices with a title and the PendingIntent of Entry, which answers with the credential. Prints `[cp] ...` lines the test reads.
 */
public class Provider extends CredentialProviderService {
    static final String PASSWORD = Credential.TYPE_PASSWORD_CREDENTIAL, PASSKEY = "androidx.credentials.TYPE_PUBLIC_KEY_CREDENTIAL";

    @Override public void onCreate() { super.onCreate(); System.out.println("[cp] onCreate"); }

    @Override public void onBeginGetCredential(BeginGetCredentialRequest request, CancellationSignal signal, OutcomeReceiver<BeginGetCredentialResponse, GetCredentialException> receiver) {
        System.out.println("[cp] begin get called");
        System.out.println("[cp] begin get caller=" + request.getCallingAppInfo().getPackageName() + " cert=" + Entry.cert(request.getCallingAppInfo()) + " options=" + request.getBeginGetCredentialOptions().size());
        BeginGetCredentialResponse.Builder out = new BeginGetCredentialResponse.Builder();
        for (BeginGetCredentialOption option : request.getBeginGetCredentialOptions()) {
            if (PASSWORD.equals(option.getType())) out.addCredentialEntry(new CredentialEntry(option, slice("password alice", entry("get", "password"))));
            else if (PASSKEY.equals(option.getType()) && Entry.prefs(this).contains("passkey")) out.addCredentialEntry(new CredentialEntry(option, slice("passkey " + Entry.prefs(this).getString("rp", "?"), entry("get", "passkey"))));
        }
        receiver.onResult(out.build());
    }

    @Override public void onBeginCreateCredential(BeginCreateCredentialRequest request, CancellationSignal signal, OutcomeReceiver<BeginCreateCredentialResponse, CreateCredentialException> receiver) {
        System.out.println("[cp] begin create type=" + request.getType() + " caller=" + request.getCallingAppInfo().getPackageName());
        String kind = PASSKEY.equals(request.getType()) ? "passkey" : "password";
        receiver.onResult(new BeginCreateCredentialResponse.Builder().addCreateEntry(new CreateEntry(slice("save " + kind + " to credential-provider", entry("create", kind)))).build());
    }

    @Override public void onClearCredentialState(ClearCredentialStateRequest request, CancellationSignal signal, OutcomeReceiver<Void, android.credentials.ClearCredentialStateException> receiver) { receiver.onResult(null); }

    private PendingIntent entry(String action, String kind) {
        Intent intent = new Intent(this, Entry.class).setAction(action + "-" + kind).putExtra("kind", kind);
        return PendingIntent.getActivity(this, (action + kind).hashCode(), intent, PendingIntent.FLAG_MUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
    }

    private static Slice slice(String title, PendingIntent intent) {
        SliceSpec spec = new SliceSpec("CredentialEntry", 1);
        Slice action = new Slice.Builder(Uri.parse("hello:action"), spec).build();
        return new Slice.Builder(Uri.parse("hello:entry"), spec).addText(title, null, List.of("title")).addAction(intent, action, null).build();
    }
}
