package hello.system;

import android.content.Context;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.os.VibratorManager;

/** A desktop has no vibrator: the framework's own answer, and vibrate() is a quiet no-op (games and keyboards call it unconditionally). */
final class VibratorCheck implements Check {
    @Override public String run(Context context) throws Exception {
        Vibrator vibrator = context.getSystemService(Vibrator.class);
        VibratorManager manager = context.getSystemService(VibratorManager.class);
        if (Boolean.getBoolean("hello.device")) {  // a phone: vibrators = device
            Check.require(vibrator.hasVibrator(), "no device vibrator");
            vibrator.vibrate(VibrationEffect.createOneShot(400, VibrationEffect.DEFAULT_AMPLITUDE));
            Thread.sleep(600);
            return "device vibrator, vibrated";
        }
        Check.require(!vibrator.hasVibrator() && manager.getVibratorIds().length == 0, "hasVibrator " + vibrator.hasVibrator() + ", vibrators " + manager.getVibratorIds().length);
        vibrator.vibrate(VibrationEffect.createOneShot(50, VibrationEffect.DEFAULT_AMPLITUDE));
        vibrator.cancel();
        return "no vibrator (" + vibrator.getClass().getSimpleName() + "), vibrate is a no-op";
    }
}
