// Build (PixelOS tree): javac -cp out/soong/.intermediates/frameworks/base/framework/android_common/turbine-combined/framework.jar,
// then d8 --min-api 33. Run: adb push classes.dex /data/local/tmp/gpstest.dex; CLASSPATH=/data/local/tmp/gpstest.dex
// app_process / GpsTest <seconds>. The shell is a background app: exempt it while testing
// (settings put global location_background_throttle_package_whitelist com.android.shell; delete afterwards).
import android.location.*;
import android.os.*;
import java.util.List;

// app_process test: GNSS status, NMEA and GPS locations through the framework, as the shell package.
public class GpsTest {
    static int nmea = 0;
    public static void main(String[] a) throws Exception {
        Looper.prepareMainLooper();
        ILocationManager lm = ILocationManager.Stub.asInterface(ServiceManager.getService("location"));
        String pkg = "com.android.shell";
        lm.registerGnssStatusCallback(new IGnssStatusListener.Stub() {
            public void onGnssStarted() { System.out.println("gnss started"); }
            public void onGnssStopped() { System.out.println("gnss stopped"); }
            public void onFirstFix(int ttff) { System.out.println("first fix after " + ttff + " ms"); }
            public void onSvStatusChanged(GnssStatus s) {
                int used = 0, tracked = 0; StringBuilder b = new StringBuilder();
                for (int i = 0; i < s.getSatelliteCount(); i++) {
                    if (s.usedInFix(i)) used++;
                    if (s.getCn0DbHz(i) > 0) { tracked++; b.append(" c").append(s.getConstellationType(i)).append("/").append(s.getSvid(i)).append("=").append((int) s.getCn0DbHz(i)); }
                }
                System.out.println("sv status: " + s.getSatelliteCount() + " in view, " + tracked + " tracked, " + used + " used:" + b);
            }
        }, pkg, null, "gpstest-status");
        lm.registerGnssNmeaCallback(new IGnssNmeaListener.Stub() {
            public void onNmeaReceived(long t, String s) { if (nmea++ < 3 || s.contains("RMC")) System.out.println("nmea: " + s.trim()); }
        }, pkg, null, "gpstest-nmea");
        LocationRequest req = new LocationRequest.Builder(1000).setQuality(LocationRequest.QUALITY_HIGH_ACCURACY).build();
        lm.registerLocationListener(LocationManager.GPS_PROVIDER, req, new ILocationListener.Stub() {
            public void onLocationChanged(List<Location> l, IRemoteCallback cb) {
                for (Location x : l) System.out.println("location: acc " + x.getAccuracy() + " m, alt " + x.getAltitude() + ", sats " + x.getExtras());
            }
            public void onProviderEnabledChanged(String p, boolean e) { System.out.println("provider " + p + " " + e); }
            public void onFlushComplete(int c) {}
        }, pkg, null, "gpstest-loc");
        System.out.println("registered");
        new Handler(Looper.getMainLooper()).postDelayed(() -> System.exit(0), Long.parseLong(a.length > 0 ? a[0] : "20") * 1000);
        Looper.loop();
    }
}
