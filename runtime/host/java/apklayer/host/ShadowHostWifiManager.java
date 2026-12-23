package apklayer.host;

import android.net.wifi.ScanResult;
import android.net.wifi.WifiManager;
import java.util.ArrayList;
import java.util.List;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.shadows.ShadowWifiManager;

/** Robolectric's Wi-Fi, but no scan results is an empty list as on a device, not null (Settings' Internet page ended on it with Wi-Fi on). */
@Implements(WifiManager.class)
public class ShadowHostWifiManager extends ShadowWifiManager {
    @Implementation
    @Override protected List<ScanResult> getScanResults() {
        List<ScanResult> results = super.getScanResults();
        return results == null ? new ArrayList<>() : results;
    }
}
