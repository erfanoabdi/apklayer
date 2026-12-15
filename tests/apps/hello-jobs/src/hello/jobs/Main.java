package hello.jobs;

import android.app.Activity;
import android.app.job.JobInfo;
import android.app.job.JobScheduler;
import android.content.ComponentName;
import android.os.Bundle;
import android.os.PersistableBundle;
import android.widget.TextView;

/** Phase from -Dhello.jobs: "all" (the default: jobs 21-26, see tests/vm/jobs.py) or "persist" (job 27, persisted, 6 s: the test closes the app first). */
public class Main extends Activity {
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        setContentView(new TextView(this));
        JobScheduler js = getSystemService(JobScheduler.class);
        ComponentName svc = new ComponentName(this, TestJob.class);
        String phase = System.getProperty("hello.jobs", "all");
        if (phase.equals("idle")) return;  // starts the hub only (the persisted job of an earlier run is restored by it)
        if (phase.equals("persist") || phase.equals("persist8")) {
            js.schedule(new JobInfo.Builder(27, svc).setMinimumLatency(phase.equals("persist") ? 6000 : 8000).setPersisted(true).build());
            System.out.println("[jobs] PERSIST-SET");
            return;
        }
        getSharedPreferences("retry", MODE_PRIVATE).edit().clear().commit();
        PersistableBundle at = new PersistableBundle();
        at.putLong("set", System.currentTimeMillis());
        js.schedule(new JobInfo.Builder(21, svc).setExtras(at).build());
        js.schedule(new JobInfo.Builder(22, svc).setExtras(at).setMinimumLatency(2000).build());
        js.schedule(new JobInfo.Builder(23, svc).setExtras(at).setRequiredNetworkType(JobInfo.NETWORK_TYPE_CELLULAR).setOverrideDeadline(3000).build());
        js.schedule(new JobInfo.Builder(24, svc).setExtras(at).setPeriodic(15 * 60 * 1000).build());
        js.schedule(new JobInfo.Builder(25, svc).setExtras(at).setRequiredNetworkType(JobInfo.NETWORK_TYPE_ANY).build());
        js.schedule(new JobInfo.Builder(26, svc).setExtras(at).setBackoffCriteria(10000, JobInfo.BACKOFF_POLICY_LINEAR).build());
        JobInfo periodic = js.getPendingJob(24);
        System.out.println("[jobs] PENDING24 " + (periodic != null && periodic.isPeriodic()));
        js.cancel(24);
        System.out.println("[jobs] CANCELLED24 pending=" + (js.getPendingJob(24) != null) + " listed=" + js.getAllPendingJobs().stream().anyMatch(j -> j.getId() == 24));
        System.out.println("[jobs] SET");
    }
}
