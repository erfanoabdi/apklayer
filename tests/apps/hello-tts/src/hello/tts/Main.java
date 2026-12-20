package hello.tts;

import android.app.Activity;
import android.os.Bundle;
import android.speech.tts.TextToSpeech;
import android.speech.tts.UtteranceProgressListener;
import android.speech.tts.Voice;
import java.io.File;
import java.nio.file.Files;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/** Walks TextToSpeech through the system engine: languages and voices, per-word progress, synthesizeToFile, stop, QUEUE_FLUSH. Logs "[tts] T=<epoch ms> ..." lines (tests/vm/tts.sh). */
public class Main extends Activity {
    static void put(String s) { System.out.println("[tts] T=" + System.currentTimeMillis() + " " + s); }
    private TextToSpeech tts;
    private final Map<String, CountDownLatch> ended = new HashMap<>(), started = new HashMap<>();

    private synchronized CountDownLatch latch(Map<String, CountDownLatch> m, String id) { return m.computeIfAbsent(id, k -> new CountDownLatch(1)); }
    private boolean await(Map<String, CountDownLatch> m, String id, int seconds) throws InterruptedException { return latch(m, id).await(seconds, TimeUnit.SECONDS); }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        tts = new TextToSpeech(this, status -> new Thread(() -> {
            try { run(status); } catch (Throwable t) { put("EXCEPTION " + t); }
            put("DONE");
            runOnUiThread(this::finish);
        }).start());
    }

    private void run(int status) throws Exception {
        put("init status=" + status);
        if (status != TextToSpeech.SUCCESS) return;
        put("engine=" + tts.getDefaultEngine());
        tts.setOnUtteranceProgressListener(new UtteranceProgressListener() {
            @Override public void onStart(String id) { put("onStart " + id); latch(started, id).countDown(); }
            @Override public void onDone(String id) { put("onDone " + id); latch(ended, id).countDown(); }
            @Override public void onStop(String id, boolean interrupted) { put("onStop " + id + " interrupted=" + interrupted); latch(ended, id).countDown(); }
            @Override public void onError(String id) { put("onError " + id); latch(ended, id).countDown(); }
            @Override public void onRangeStart(String id, int start, int end, int frame) { put("onRangeStart " + id + " " + start + " " + end); }
        });
        // languages and voices
        Set<Locale> languages = tts.getAvailableLanguages();
        put("languages=" + languages.size());
        int n = 0; for (Voice v : tts.getVoices()) if (n++ < 3) put("voice " + v.getName() + " " + v.getLocale());
        put("voices=" + n);
        for (String tag : new String[] {"en-US", "de-DE", "fr-FR", "es-ES", "it-IT", "ja-JP", "tlh"}) {
            int r = tts.setLanguage(Locale.forLanguageTag(tag));
            put("setLanguage " + tag + "=" + (r >= 0 ? "ok" : "unsupported(" + r + ")") + " voice=" + (tts.getVoice() == null ? null : tts.getVoice().getLocale()));
        }
        // per-word progress, English then German
        tts.setLanguage(Locale.US);
        put("speak1=" + tts.speak("The quick brown fox.", TextToSpeech.QUEUE_ADD, null, "u1"));
        put("u1 done=" + await(ended, "u1", 20));
        tts.setLanguage(Locale.GERMANY);
        put("speak2=" + tts.speak("Guten Tag, wie geht es dir?", TextToSpeech.QUEUE_ADD, null, "u2"));
        put("u2 done=" + await(ended, "u2", 20));
        // synthesizeToFile: a real WAV
        tts.setLanguage(Locale.US);
        File wav = new File(getCacheDir(), "tts.wav");
        put("synth=" + tts.synthesizeToFile("Hello from the file path.", null, wav, "f1"));
        put("f1 done=" + await(ended, "f1", 20));
        byte[] w = wav.exists() ? Files.readAllBytes(wav.toPath()) : new byte[0];
        int peak = 0; for (int i = 44; i + 1 < w.length; i += 2) peak = Math.max(peak, Math.abs((short) ((w[i] & 255) | (w[i + 1] << 8))));
        put("file bytes=" + w.length + " riff=" + (w.length > 12 && new String(w, 0, 4).equals("RIFF") && new String(w, 8, 4).equals("WAVE")) + " peak=" + peak);
        // stop mid-utterance
        String longText = "One two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen sixteen seventeen eighteen nineteen twenty.";
        tts.speak(longText, TextToSpeech.QUEUE_ADD, null, "u4");
        put("u4 started=" + await(started, "u4", 20));
        Thread.sleep(1500);
        put("stop=" + tts.stop());
        put("u4 ended=" + await(ended, "u4", 10));
        Thread.sleep(2500);  // the capture must stay silent from here
        // QUEUE_FLUSH: the second utterance replaces the running first
        tts.speak(longText, TextToSpeech.QUEUE_ADD, null, "u5");
        put("u5 started=" + await(started, "u5", 20));
        Thread.sleep(1000);
        put("flush=" + tts.speak("Short one.", TextToSpeech.QUEUE_FLUSH, null, "u6"));
        put("u5 ended=" + await(ended, "u5", 10));
        put("u6 done=" + await(ended, "u6", 20));
    }

    @Override protected void onDestroy() { if (tts != null) tts.shutdown(); super.onDestroy(); }
}
