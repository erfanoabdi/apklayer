package hello.installer;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageInfo;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageManager;
import android.os.Bundle;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.TimeUnit;

/**
 * An installer as stores are written (tests/vm/installer.py): PackageInstaller sessions of the payload APKs in its assets, the status through a
 * PendingIntent, the confirmation intent started when the status asks for it. Prints "[inst] PASS|FAIL <step>"; the test answers the dialogs.
 */
public class Main extends Activity {
    private static final String STATUS = "hello.installer.STATUS", PAYLOAD = "hello.payload";
    private final LinkedBlockingQueue<Intent> statuses = new LinkedBlockingQueue<>(), packages = new LinkedBlockingQueue<>();
    private final LinkedBlockingQueue<String> reports = new LinkedBlockingQueue<>(), finishedSessions = new LinkedBlockingQueue<>();
    private final LinkedBlockingQueue<Intent> results = new LinkedBlockingQueue<>();

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        registerReceiver(new BroadcastReceiver() { @Override public void onReceive(Context c, Intent i) { statuses.add(i); } }, new IntentFilter(STATUS), RECEIVER_NOT_EXPORTED);
        IntentFilter changes = new IntentFilter(Intent.ACTION_PACKAGE_ADDED);
        changes.addAction(Intent.ACTION_PACKAGE_REPLACED); changes.addAction(Intent.ACTION_PACKAGE_REMOVED); changes.addDataScheme("package");
        registerReceiver(new BroadcastReceiver() { @Override public void onReceive(Context c, Intent i) {
            System.out.println("[inst] broadcast " + i.getAction() + " " + i.getData() + " replacing=" + i.getBooleanExtra(Intent.EXTRA_REPLACING, false));
            packages.add(i);
        } }, changes, RECEIVER_EXPORTED);
        registerReceiver(new BroadcastReceiver() { @Override public void onReceive(Context c, Intent i) { reports.add(String.valueOf(i.getStringExtra("report"))); } },
                new IntentFilter("hello.payload.REPORT"), RECEIVER_EXPORTED);
        getPackageManager().getPackageInstaller().registerSessionCallback(new PackageInstaller.SessionCallback() {
            @Override public void onCreated(int id) {}
            @Override public void onBadgingChanged(int id) {}
            @Override public void onActiveChanged(int id, boolean active) {}
            @Override public void onProgressChanged(int id, float progress) {}
            @Override public void onFinished(int id, boolean success) { finishedSessions.add(id + "=" + success); }
        }, new android.os.Handler(android.os.Looper.getMainLooper()));
        new Thread(this::steps, "installer-steps").start();
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        results.add(new Intent().putExtra("code", result).putExtra("install", data == null ? Integer.MIN_VALUE : data.getIntExtra("android.intent.extra.INSTALL_RESULT", Integer.MIN_VALUE)));
    }

    private void steps() {
        try {
            System.out.println("[inst] canRequestPackageInstalls=" + getPackageManager().canRequestPackageInstalls());
            PackageInstaller installer = getPackageManager().getPackageInstaller();
            java.util.List<PackageInstaller.SessionInfo> mine = new java.util.ArrayList<>(installer.getMySessions());
            mine.sort(java.util.Comparator.comparing(PackageInstaller.SessionInfo::isCommitted));  // the preapproved one first
            for (PackageInstaller.SessionInfo kept : mine) {
                if (!PAYLOAD.equals(kept.getAppPackageName()) || kept.isCommitted()) continue;
                // the second start (tests/vm/installer.py stopped the instance in between): the session prepared and preapproved before it is still there
                try (PackageInstaller.Session s = installer.openSession(kept.getSessionId())) {
                    check("session kept", java.util.Arrays.asList(s.getNames()).contains("hello-payload.apk"), "names " + java.util.Arrays.toString(s.getNames()));
                    s.commit(sender(kept.getSessionId()).getIntentSender());
                }
                int status = await();
                check("preapproval kept", status == PackageInstaller.STATUS_SUCCESS && getPackageManager().getPackageInfo(PAYLOAD, 0) != null, "status " + status);
                installer.uninstall(PAYLOAD, senderOf(0x7ffe));
                await();
                // the session committed before the restart, still waiting for the person: committed again (a new status receiver), it asks again
                PackageInstaller.SessionInfo waiting = mine.stream().filter(PackageInstaller.SessionInfo::isCommitted).findFirst().orElse(null);
                check("confirmation kept", waiting != null, "sessions " + mine.size());
                if (waiting != null) {
                    try (PackageInstaller.Session s = installer.openSession(waiting.getSessionId())) { s.commit(sender(waiting.getSessionId()).getIntentSender()); }
                    status = await();
                    check("confirmed after restart", status == PackageInstaller.STATUS_SUCCESS && installer.getSessionInfo(waiting.getSessionId()) == null, "status " + status);
                    installer.uninstall(PAYLOAD, senderOf(0x7ffe));
                    await();
                }
                System.out.println("[inst] DONE");
                return;
            }
            int abandoned = installer.createSession(params());
            try (PackageInstaller.Session s = installer.openSession(abandoned)) { write(s, "hello-payload.apk"); s.abandon(); }
            check("abandon", installer.getSessionInfo(abandoned) == null, "the session is still there");
            int status = commit("hello-payload.apk", "hello-payload-split_xxhdpi.apk");
            check("cancel", status == PackageInstaller.STATUS_FAILURE_ABORTED, "status " + status);
            int cancelled = lastSession;
            status = commit("hello-payload.apk", "hello-payload-split_xxhdpi.apk");
            PackageInfo info = status == 0 ? getPackageManager().getPackageInfo(PAYLOAD, 0) : null;
            check("install", info != null && info.getLongVersionCode() == 1 && info.splitNames != null && java.util.Arrays.asList(info.splitNames).contains("config.xxhdpi")
                    && broadcast(Intent.ACTION_PACKAGE_ADDED), "status " + status + " info " + (info == null ? null : info.getLongVersionCode() + " " + java.util.Arrays.toString(info.splitNames)));
            java.util.Set<String> ends = new java.util.HashSet<>();
            for (String end; ends.size() < 3 && (end = finishedSessions.poll(10, TimeUnit.SECONDS)) != null; ) ends.add(end);
            check("session finished", ends.equals(java.util.Set.of(abandoned + "=false", cancelled + "=false", lastSession + "=true")) && installer.getSessionInfo(lastSession) == null, "onFinished " + ends);
            String report = launchPayload();
            check("split resource", report.contains("version=1 split=from split splits=[config.xxhdpi]"), report);
            status = commit("hello-payload2.apk");
            info = status == 0 ? getPackageManager().getPackageInfo(PAYLOAD, 0) : null;
            check("update", info != null && info.getLongVersionCode() == 2 && broadcast(Intent.ACTION_PACKAGE_REPLACED), "status " + status + " version " + (info == null ? null : info.getLongVersionCode()));
            report = launchPayload();
            check("data kept", report.contains("version=2 split=no-id splits=null data=v1"), report);
            status = commit("hello-payload-other.apk");
            check("mismatch", status == PackageInstaller.STATUS_FAILURE_CONFLICT && getPackageManager().getPackageInfo(PAYLOAD, 0).getLongVersionCode() == 2, "status " + status);
            status = commit("hello-payload.apk", "hello-payload-split_xxhdpi.apk");
            check("downgrade", status == PackageInstaller.STATUS_FAILURE_INVALID, "status " + status);
            installer.uninstall(PAYLOAD, senderOf(0x7fff));
            status = await();
            boolean gone;
            try { getPackageManager().getPackageInfo(PAYLOAD, 0); gone = false; } catch (PackageManager.NameNotFoundException removed) { gone = true; }
            check("uninstall", status == 0 && gone && broadcast(Intent.ACTION_PACKAGE_REMOVED), "status " + status + " gone " + gone);
            check("source allowed", getPackageManager().canRequestPackageInstalls(), "canRequestPackageInstalls is false after the person allowed it");
            // the legacy intents: an APK to view (the installer's activity is the confirmation), then the package to delete
            java.io.File apk = new java.io.File(getCacheDir(), "legacy.apk");
            try (InputStream in = getAssets().open("hello-payload2.apk")) { java.nio.file.Files.copy(in, apk.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING); }
            runOnUiThread(() -> startActivity(new Intent(Intent.ACTION_VIEW).setDataAndType(android.net.Uri.fromFile(apk), "application/vnd.android.package-archive").addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)));
            check("view apk", broadcast(Intent.ACTION_PACKAGE_ADDED), "no PACKAGE_ADDED");
            // with EXTRA_RETURN_RESULT the result says how it ended: version 1 over the 2 just installed is a downgrade
            java.io.File older = new java.io.File(getCacheDir(), "older.apk");
            try (InputStream in = getAssets().open("hello-payload.apk")) { java.nio.file.Files.copy(in, older.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING); }
            Intent result = forResult(new Intent(Intent.ACTION_INSTALL_PACKAGE, android.net.Uri.fromFile(older)).putExtra(Intent.EXTRA_RETURN_RESULT, true));
            check("install result", result != null && result.getIntExtra("code", 0) == RESULT_FIRST_USER && result.getIntExtra("install", 0) == -25 /* INSTALL_FAILED_VERSION_DOWNGRADE */,
                    "result " + (result == null ? null : result.getExtras()));
            result = forResult(new Intent(Intent.ACTION_DELETE, android.net.Uri.fromParts("package", PAYLOAD, null)).putExtra(Intent.EXTRA_RETURN_RESULT, true));
            check("delete intent", broadcast(Intent.ACTION_PACKAGE_REMOVED) && result != null && result.getIntExtra("code", 0) == RESULT_OK && result.getIntExtra("install", 0) == 1 /* DELETE_SUCCEEDED */,
                    "result " + (result == null ? null : result.getExtras()));
            // content:// URIs, as browsers and file managers hand them out: ACTION_INSTALL_PACKAGE with a read grant (its result), then ACTION_VIEW
            // whose type only the provider tells; the payload goes again after each
            java.io.File shared = new java.io.File(getCacheDir(), "shared");
            shared.mkdirs();
            try (InputStream in = getAssets().open("hello-payload2.apk")) { java.nio.file.Files.copy(in, new java.io.File(shared, "payload.apk").toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING); }
            android.net.Uri content = android.net.Uri.parse("content://" + ApkProvider.AUTHORITY + "/payload.apk");
            result = forResult(new Intent(Intent.ACTION_INSTALL_PACKAGE, content).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION).putExtra(Intent.EXTRA_RETURN_RESULT, true));
            check("content install", broadcast(Intent.ACTION_PACKAGE_ADDED) && result != null && result.getIntExtra("code", 0) == RESULT_OK && result.getIntExtra("install", 0) == 1 /* INSTALL_SUCCEEDED */,
                    "result " + (result == null ? null : result.getExtras()));
            installer.uninstall(PAYLOAD, senderOf(0x7ffd));
            await();
            broadcast(Intent.ACTION_PACKAGE_REMOVED);
            runOnUiThread(() -> startActivity(new Intent(Intent.ACTION_VIEW, content).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_ACTIVITY_NEW_TASK)));
            check("content view", broadcast(Intent.ACTION_PACKAGE_ADDED), "no PACKAGE_ADDED");
            installer.uninstall(PAYLOAD, senderOf(0x7ffc));
            status = await();
            check("content removed", status == 0 && broadcast(Intent.ACTION_PACKAGE_REMOVED), "status " + status);
            // a store's own confirmation intent: the action and the session id of the one it was given, nothing else; an activity that starts it for a result gets it
            int byId = installer.createSession(params());
            try (PackageInstaller.Session s = installer.openSession(byId)) { write(s, "hello-payload2.apk"); s.commit(sender(byId).getIntentSender()); }
            Intent asked = statuses.poll(150, TimeUnit.SECONDS);
            Intent given = asked == null ? null : asked.getParcelableExtra(Intent.EXTRA_INTENT, Intent.class);
            result = given == null ? null : forResult(new Intent(given.getAction()).putExtra(PackageInstaller.EXTRA_SESSION_ID, byId));
            status = await();
            check("confirm by session id", status == PackageInstaller.STATUS_SUCCESS && result != null && result.getIntExtra("code", 0) == RESULT_OK
                    && broadcast(Intent.ACTION_PACKAGE_ADDED), "status " + status + " result " + (result == null ? null : result.getExtras()));
            check("no preapproval extra", !asked.getBooleanExtra(PackageInstaller.EXTRA_PRE_APPROVAL, false) && !lastPreapproval, "an install's status says it answers a preapproval");
            result = forResult(new Intent(given.getAction()).putExtra(PackageInstaller.EXTRA_SESSION_ID, byId));  // used: no question, no install
            check("used session id", result != null && result.getIntExtra("code", 0) == RESULT_CANCELED, "result " + (result == null ? null : result.getExtras()));
            installer.uninstall(PAYLOAD, senderOf(0x7ffb));
            await();
            broadcast(Intent.ACTION_PACKAGE_REMOVED);
            // a session left for the next start, preapproved: the hub keeps both across the installer's and its own restart
            int kept = installer.createSession(params());
            try (PackageInstaller.Session s = installer.openSession(kept)) {
                write(s, "hello-payload.apk");
                s.requestUserPreapproval(new PackageInstaller.PreapprovalDetails.Builder().setPackageName(PAYLOAD).setLabel("Payload").setLocale(android.icu.util.ULocale.US).build(), sender(kept).getIntentSender());
            }
            status = await();
            check("preapproved", status == PackageInstaller.STATUS_SUCCESS && installer.getSessionInfo(kept) != null, "status " + status);
            check("preapproval extra", lastPreapproval, "the answer to requestUserPreapproval has no EXTRA_PRE_APPROVAL");
            check("committed visible", committedSeen, "a session waiting for the person was not in getSessionInfo as committed");
            // another, committed and left waiting for the person (its confirmation not started): the next start finds it committed
            int waiting = installer.createSession(params());
            try (PackageInstaller.Session s = installer.openSession(waiting)) { write(s, "hello-payload.apk"); s.commit(sender(waiting).getIntentSender()); }
            Intent pendingStatus = statuses.poll(150, TimeUnit.SECONDS);
            check("left waiting", pendingStatus != null && pendingStatus.getIntExtra(PackageInstaller.EXTRA_STATUS, 0) == PackageInstaller.STATUS_PENDING_USER_ACTION
                    && installer.getSessionInfo(waiting).isCommitted(), "status " + (pendingStatus == null ? null : pendingStatus.getExtras()));
            // last: an installer updating itself is stopped like any updated app; the new version's MY_PACKAGE_REPLACED receiver reports (SelfUpdated)
            System.out.println("[inst] updating itself");
            status = commitFor(getPackageName(), "hello-installer2.apk");
            check("self update", false, "still running after its own update, status " + status);
        } catch (Exception failure) {
            System.out.println("[inst] FAIL " + failure);
            failure.printStackTrace(System.out);
        }
        System.out.println("[inst] DONE");
    }

    private static PackageInstaller.SessionParams params() { return params(PAYLOAD); }

    private static PackageInstaller.SessionParams params(String pkg) {
        PackageInstaller.SessionParams p = new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
        p.setAppPackageName(pkg);
        return p;
    }

    /** startActivityForResult of a legacy installer intent: its result. */
    private Intent forResult(Intent intent) throws InterruptedException {
        results.clear();
        runOnUiThread(() -> startActivityForResult(intent, 7));
        return results.poll(150, TimeUnit.SECONDS);
    }

    private void write(PackageInstaller.Session session, String asset) throws Exception {
        try (InputStream in = getAssets().open(asset); OutputStream out = session.openWrite(asset, 0, -1)) { in.transferTo(out); session.fsync(out); }
    }

    /** A session with these assets, committed: its final status (a confirmation it asks for is started on the way). */
    private int commit(String... assets) throws Exception { return commitFor(PAYLOAD, assets); }

    private int lastSession;

    private int commitFor(String pkg, String... assets) throws Exception {
        PackageInstaller installer = getPackageManager().getPackageInstaller();
        int id = lastSession = installer.createSession(params(pkg));
        try (PackageInstaller.Session session = installer.openSession(id)) {
            for (String asset : assets) write(session, asset);
            session.commit(sender(id).getIntentSender());
        }
        return await();
    }

    private PendingIntent sender(int code) {
        return PendingIntent.getBroadcast(this, code, new Intent(STATUS).setPackage(getPackageName()), PendingIntent.FLAG_MUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
    }

    private android.content.IntentSender senderOf(int code) { return sender(code).getIntentSender(); }

    private boolean committedSeen, lastPreapproval;

    private int await() throws InterruptedException {
        for (;;) {
            Intent result = statuses.poll(150, TimeUnit.SECONDS);
            if (result == null) return Integer.MIN_VALUE;
            int status = result.getIntExtra(PackageInstaller.EXTRA_STATUS, Integer.MIN_VALUE);
            System.out.println("[inst] status " + status + " " + result.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE));
            lastPreapproval = result.getBooleanExtra(PackageInstaller.EXTRA_PRE_APPROVAL, false);
            if (status != PackageInstaller.STATUS_PENDING_USER_ACTION) return status;
            PackageInstaller.SessionInfo waiting = getPackageManager().getPackageInstaller().getSessionInfo(result.getIntExtra(PackageInstaller.EXTRA_SESSION_ID, -1));
            if (waiting != null && waiting.isCommitted()) committedSeen = true;  // Android keeps a committed session until its end
            Intent confirm = result.getParcelableExtra(Intent.EXTRA_INTENT, Intent.class);
            runOnUiThread(() -> startActivity(confirm.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)));
        }
    }

    private boolean broadcast(String action) throws InterruptedException {
        for (Intent i; (i = packages.poll(30, TimeUnit.SECONDS)) != null; ) if (action.equals(i.getAction()) && PAYLOAD.equals(i.getData().getSchemeSpecificPart())) return true;
        return false;
    }

    /** Starts the installed payload and returns what it reports about itself. */
    private String launchPayload() throws InterruptedException {
        Intent launch = getPackageManager().getLaunchIntentForPackage(PAYLOAD);
        System.out.println("[inst] launching the payload: " + launch);
        if (launch == null) return "no launch intent";
        reports.clear();
        runOnUiThread(() -> startActivity(launch.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)));
        String report = reports.poll(120, TimeUnit.SECONDS);
        System.out.println("[inst] payload: " + report);
        return String.valueOf(report);
    }

    private static void check(String step, boolean ok, String detail) { System.out.println("[inst] " + (ok ? "PASS " : "FAIL ") + step + (ok ? "" : ": " + detail)); }
}
