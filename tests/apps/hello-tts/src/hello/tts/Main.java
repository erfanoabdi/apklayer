package hello.tts;

import android.app.Activity;
import android.os.Bundle;
import android.speech.tts.TextToSpeech;
import android.speech.tts.UtteranceProgressListener;
import android.speech.tts.Voice;
import java.util.Locale;

/** Inits TextToSpeech, logs the engine and voices, speaks two queued utterances: "[tts] ..." lines (tests/vm/tts.sh). */
public class Main extends Activity {
    static void put(String s) { System.out.println("[tts] " + s); }
    private TextToSpeech tts;
    private int done;

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        tts = new TextToSpeech(this, status -> {
            put("init status=" + status);
            if (status != TextToSpeech.SUCCESS) { put("DONE"); return; }
            put("engine=" + tts.getDefaultEngine());
            put("language=" + tts.setLanguage(Locale.US));
            int n = 0; for (Voice v : tts.getVoices()) if (n++ < 3) put("voice " + v.getName() + " " + v.getLocale());
            put("voices=" + n);
            tts.setSpeechRate(1.5f); tts.setPitch(1.2f);
            tts.setOnUtteranceProgressListener(new UtteranceProgressListener() {
                @Override public void onStart(String id) { put("onStart " + id); }
                @Override public void onDone(String id) { put("onDone " + id); if (++done == 2) put("DONE"); }
                @Override public void onError(String id) { put("onError " + id); put("DONE"); }
            });
            put("speak1=" + tts.speak("First sentence.", TextToSpeech.QUEUE_ADD, null, "u1"));
            put("speak2=" + tts.speak("Second sentence.", TextToSpeech.QUEUE_ADD, null, "u2"));
        });
    }

    @Override protected void onDestroy() { if (tts != null) tts.shutdown(); super.onDestroy(); }
}
