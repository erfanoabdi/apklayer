package apklayer.host;

import android.app.job.JobInfo;
import android.os.Parcel;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.List;

/**
 * The persisted jobs (JobInfo.isPersisted) kept in the instance's data directory, so they outlive the hub as JobStore's jobs.xml does system_server:
 * the package, the JobInfo (extras included), the wall time it was scheduled at, its delay and the delay of its deadline then. The file is written anew
 * (a temporary file renamed over it) at each change, as HubNotificationChannels does.
 */
final class HubJobStore {
    /** A stored job: delays are relative to {@code at} (wall clock ms). */
    record Entry(String pkg, JobInfo info, long at, long delayMs, long deadlineMs) {}

    private final Path file;
    private final List<Entry> entries = new ArrayList<>();

    HubJobStore(Path file) { this.file = file; }

    synchronized List<Entry> load() {
        entries.clear();
        byte[] bytes;
        try { bytes = Files.exists(file) ? Files.readAllBytes(file) : null; }
        catch (IOException unreadable) { System.out.println("[apklayer-hub] " + file + ": " + unreadable); return List.of(); }
        if (bytes == null) return List.of();
        Parcel parcel = Parcel.obtain();
        try {
            parcel.unmarshall(bytes, 0, bytes.length);
            parcel.setDataPosition(0);
            for (int n = parcel.readInt(); n > 0; n--)
                entries.add(new Entry(parcel.readString(), parcel.readTypedObject(JobInfo.CREATOR), parcel.readLong(), parcel.readLong(), parcel.readLong()));
        } catch (RuntimeException corrupt) { System.out.println("[apklayer-hub] " + file + " unreadable, no persisted jobs: " + corrupt); entries.clear(); }
        finally { parcel.recycle(); }
        return List.copyOf(entries);
    }

    /** The job replaces the one of the same package and id. */
    synchronized void put(Entry entry) {
        entries.removeIf(e -> e.pkg().equals(entry.pkg()) && e.info().getId() == entry.info().getId());
        entries.add(entry);
        write();
    }

    synchronized void remove(String pkg, int jobId) {
        if (entries.removeIf(e -> e.pkg().equals(pkg) && e.info().getId() == jobId)) write();
    }

    private void write() {
        Parcel parcel = Parcel.obtain();
        try {
            parcel.writeInt(entries.size());
            for (Entry e : entries) { parcel.writeString(e.pkg()); parcel.writeTypedObject(e.info(), 0); parcel.writeLong(e.at()); parcel.writeLong(e.delayMs()); parcel.writeLong(e.deadlineMs()); }
            Files.createDirectories(file.getParent());
            Path tmp = file.resolveSibling(file.getFileName() + ".tmp");
            Files.write(tmp, parcel.marshall());
            Files.move(tmp, file, StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
        } catch (IOException failure) { System.out.println("[apklayer-hub] cannot write " + file + ": " + failure); }
        finally { parcel.recycle(); }
    }
}
