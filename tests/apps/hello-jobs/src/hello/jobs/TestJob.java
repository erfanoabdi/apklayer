package hello.jobs;

import android.app.job.JobParameters;
import android.app.job.JobService;
import android.content.SharedPreferences;

/** Logs each run ("[jobs] RUN <id> elapsed=<ms since schedule>"); job 26 asks to be rescheduled once (jobFinished(true)) and ends on its second run. */
public class TestJob extends JobService {
    @Override public boolean onStartJob(JobParameters p) {
        long elapsed = System.currentTimeMillis() - p.getExtras().getLong("set");
        System.out.println("[jobs] RUN " + p.getJobId() + " elapsed=" + elapsed);
        if (p.getJobId() != 26) return false;
        SharedPreferences s = getSharedPreferences("retry", MODE_PRIVATE);
        int runs = s.getInt("runs", 0) + 1;
        s.edit().putInt("runs", runs).commit();
        if (runs >= 2) System.out.println("[jobs] DONE 26");
        jobFinished(p, runs < 2);
        return true;
    }

    @Override public boolean onStopJob(JobParameters p) { return false; }
}
