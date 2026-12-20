package org.apklayer.tts;

import android.media.AudioFormat;
import android.speech.tts.SynthesisCallback;
import android.speech.tts.SynthesisRequest;
import android.speech.tts.TextToSpeech;
import android.speech.tts.TextToSpeechService;
import android.speech.tts.Voice;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;

/** Android TTS engine that speaks through speech-dispatcher's SSIP socket (Ssip): live speech with index marks per word (onRangeStart), stop and flush through
 *  CANCEL, voices from the daemon; synthesizeToFile renders a WAV with `espeak-ng --stdout` (speech-dispatcher gives no audio data). */
public class Engine extends TextToSpeechService {
    private static final int RATE = 22050;
    private volatile Ssip speaking;
    private volatile boolean stopped;
    private String language = "eng", country = "", variant = "";
    private List<Voice> voices;

    /** The daemon's synthesis voices without variants (14 000 rows with them): NAME LANGUAGE VARIANT as tab separated rows. */
    private synchronized List<Voice> voices() {
        if (voices != null) return voices;
        List<Voice> list = new ArrayList<>(); Set<String> seen = new HashSet<>();
        try (Ssip ssip = Ssip.connect()) {
            ssip.command("SET SELF CLIENT_NAME apklayer:tts:voices");
            for (String row : ssip.command("LIST SYNTHESIS_VOICES")) {
                if (!row.startsWith("249-")) continue;
                String[] t = row.substring(4).split("\t");
                if (t.length < 3 || !t[2].equals("none")) continue;
                Locale locale = Locale.forLanguageTag(t[1].replace('_', '-'));
                if (locale.getLanguage().isEmpty() || !seen.add(t[0])) continue;
                list.add(new Voice(t[0], locale, Voice.QUALITY_NORMAL, Voice.LATENCY_NORMAL, false, new HashSet<String>()));
            }
        } catch (IOException e) { android.util.Log.w("apklayer-tts", "no speech-dispatcher voices (asked again next time)", e); }
        return list.isEmpty() ? list : (voices = list);
    }

    /** TextToSpeech names languages and countries by their ISO 3 codes ("eng", "USA"): the 2-letter language of one, as voices and spd-say have it. */
    private static String iso2(String lang) {
        if (lang == null || lang.length() != 3) return lang == null ? "" : lang;
        for (String code : Locale.getISOLanguages()) if (new Locale(code).getISO3Language().equals(lang)) return code;
        return lang;
    }

    private static boolean sameCountry(Locale locale, String ctry) {
        try { return locale.getCountry().equalsIgnoreCase(ctry) || locale.getISO3Country().equalsIgnoreCase(ctry); } catch (java.util.MissingResourceException none) { return false; }
    }

    private int available(String lang, String ctry) {
        String l = iso2(lang);
        int best = TextToSpeech.LANG_NOT_SUPPORTED;
        for (Voice v : voices()) if (v.getLocale().getLanguage().equals(l)) {
            if (ctry != null && !ctry.isEmpty() && sameCountry(v.getLocale(), ctry)) return TextToSpeech.LANG_COUNTRY_AVAILABLE;
            best = TextToSpeech.LANG_AVAILABLE;
        }
        return best;
    }

    @Override protected int onIsLanguageAvailable(String lang, String ctry, String var) { return available(lang, ctry); }
    @Override protected String[] onGetLanguage() { return new String[] {language, country, variant}; }
    @Override protected int onLoadLanguage(String lang, String ctry, String var) {
        int r = available(lang, ctry);
        if (r != TextToSpeech.LANG_NOT_SUPPORTED) { language = lang; country = ctry == null ? "" : ctry; variant = var == null ? "" : var; }
        return r;
    }
    @Override public List<Voice> onGetVoices() { return voices(); }
    @Override public String onGetDefaultVoiceNameFor(String lang, String ctry, String var) {
        String l = iso2(lang);
        for (Voice v : voices()) if (v.getLocale().getLanguage().equals(l) && (ctry == null || ctry.isEmpty() || sameCountry(v.getLocale(), ctry))) return v.getName();
        for (Voice v : voices()) if (v.getLocale().getLanguage().equals(l)) return v.getName();  // no voice of that country (German is "de"): the language's
        return null;
    }
    @Override public int onIsValidVoiceName(String name) {
        for (Voice v : voices()) if (v.getName().equals(name)) return TextToSpeech.SUCCESS;
        return TextToSpeech.ERROR;
    }
    @Override public int onLoadVoice(String name) {
        for (Voice v : voices()) if (v.getName().equals(name)) { language = v.getLocale().getISO3Language(); country = v.getLocale().getISO3Country(); variant = ""; return TextToSpeech.SUCCESS; }
        return TextToSpeech.ERROR;
    }

    @Override protected void onStop() {
        stopped = true;
        Ssip s = speaking;
        if (s != null) try { s.write("CANCEL SELF\r\n"); } catch (IOException ignored) { /* the utterance ends by itself */ }
    }

    private static int clamp(int v) { return Math.max(-100, Math.min(100, v)); }

    private static String xml(CharSequence s) { return s.toString().replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;"); }

    /** SSML with a mark before each word; the mark's name is the word's range in the text ("start:end"), what onRangeStart reports. */
    private static String ssml(String text) {
        StringBuilder b = new StringBuilder("<speak>");
        java.util.regex.Matcher m = java.util.regex.Pattern.compile("\\S+").matcher(text);
        int last = 0;
        while (m.find()) {
            b.append(xml(text.substring(last, m.start()).replace('\n', ' '))).append("<mark name=\"").append(m.start()).append(':').append(m.end()).append("\"/>").append(xml(m.group()));
            last = m.end();
        }
        return b.append("</speak>").toString();
    }

    /** The file callback of synthesizeToFile (the framework's FileSynthesisCallback): the service API has no flag for it, so by its type. */
    private static boolean toFile(SynthesisCallback callback) {
        try { return Class.forName("android.speech.tts.FileSynthesisCallback").isInstance(callback); } catch (ClassNotFoundException e) { return false; }
    }

    /** The espeak voice of the request: the locale tag of the named voice (en-us), else the language. */
    private String espeakVoice(SynthesisRequest request, String lang) {
        for (Voice v : voices()) if (v.getName().equals(request.getVoiceName())) return v.getLocale().toLanguageTag().toLowerCase(Locale.ROOT);
        String c = request.getCountry();
        return iso2(lang) + (c == null || c.isEmpty() ? "" : "-" + new Locale("", c).getCountry().toLowerCase(Locale.ROOT));
    }

    /** `espeak-ng --stdout` into the callback: the WAV's PCM after its header, in the callback's buffer size. */
    private void synthesizeToFile(SynthesisRequest request, SynthesisCallback callback, String lang) {
        String bin = new java.io.File("/usr/bin/espeak-ng").canExecute() ? "/usr/bin/espeak-ng" : "espeak-ng";
        float volume = request.getParams() != null ? request.getParams().getFloat(TextToSpeech.Engine.KEY_PARAM_VOLUME, 1f) : 1f;
        List<String> cmd = new ArrayList<>(Arrays.asList(bin, "--stdout", "-v", espeakVoice(request, lang), "-s", String.valueOf(Math.max(80, Math.min(450, 175 * request.getSpeechRate() / 100))),
            "-p", String.valueOf(Math.max(0, Math.min(99, request.getPitch() / 2))), "-a", String.valueOf(Math.round(100 * volume)), "--", String.valueOf(request.getCharSequenceText())));
        try {
            Process p = new ProcessBuilder(cmd).redirectError(ProcessBuilder.Redirect.DISCARD).start();
            java.io.DataInputStream in = new java.io.DataInputStream(p.getInputStream());
            byte[] header = new byte[44];
            in.readFully(header);  // RIFF, fmt (16 bytes), data: espeak-ng's header is this fixed one
            java.nio.ByteBuffer h = java.nio.ByteBuffer.wrap(header).order(java.nio.ByteOrder.LITTLE_ENDIAN);
            callback.start(h.getInt(24), AudioFormat.ENCODING_PCM_16BIT, h.getShort(22));
            byte[] buf = new byte[callback.getMaxBufferSize()];
            int n;
            while ((n = in.read(buf)) > 0) if (callback.audioAvailable(buf, 0, n) != TextToSpeech.SUCCESS) { p.destroy(); return; }
            callback.done();
        } catch (IOException e) { callback.error(TextToSpeech.ERROR_SERVICE); }
    }

    /** Reports a spoken word to the app. The daemon plays the sound, so the callback has no audio to time a range mark by (its playback queue
     *  reports marks only as audio plays, and a silent track only delays onDone): the framework's own dispatcher of the utterance gets the call. */
    private static void rangeStart(SynthesisCallback callback, int frame, int start, int end) {
        try {
            java.lang.reflect.Field f = callback.getClass().getDeclaredField("mDispatcher");
            f.setAccessible(true);
            Object dispatcher = f.get(callback);
            java.lang.reflect.Method m = Class.forName("android.speech.tts.TextToSpeechService$UtteranceProgressDispatcher").getMethod("dispatchOnRangeStart", int.class, int.class, int.class);
            m.setAccessible(true);
            m.invoke(dispatcher, start, end, frame);
        } catch (ReflectiveOperationException | RuntimeException e) { callback.rangeStart(frame, start, end); }  // the public call: heard only with audio
    }

    @Override protected void onSynthesizeText(SynthesisRequest request, SynthesisCallback callback) {
        String lang = request.getLanguage();
        if (lang == null || lang.isEmpty()) lang = language;
        if (available(lang, request.getCountry()) == TextToSpeech.LANG_NOT_SUPPORTED) { callback.error(TextToSpeech.ERROR_NOT_INSTALLED_YET); return; }
        if (toFile(callback)) { synthesizeToFile(request, callback, lang); return; }
        String text = String.valueOf(request.getCharSequenceText());
        float volume = request.getParams() != null ? request.getParams().getFloat(TextToSpeech.Engine.KEY_PARAM_VOLUME, 1f) : 1f;
        stopped = false;
        try (Ssip ssip = Ssip.connect()) {
            speaking = ssip;
            ssip.command("SET SELF CLIENT_NAME apklayer:tts:speak");
            ssip.command("SET SELF LANGUAGE " + iso2(lang));
            String voice = request.getVoiceName();
            if (voice != null && !voice.isEmpty()) ssip.command("SET SELF SYNTHESIS_VOICE " + voice);
            ssip.command("SET SELF RATE " + clamp(request.getSpeechRate() - 100));  // Android 100 = normal, speech-dispatcher 0 = normal
            ssip.command("SET SELF PITCH " + clamp(request.getPitch() - 100));
            ssip.command("SET SELF VOLUME " + clamp(Math.round(volume * 100) - 100));
            ssip.command("SET SELF SSML_MODE on");
            ssip.command("SET SELF NOTIFICATION ALL on");
            ssip.command("SPEAK");
            ssip.write(ssml(text).replace("\r", "").replaceAll("(?m)^\\.", "..") + "\r\n.\r\n");
            callback.start(RATE, AudioFormat.ENCODING_PCM_16BIT, 1);
            if (stopped) ssip.write("CANCEL SELF\r\n");  // stop() came before the connection was known
            long begin = System.nanoTime(); int written = 0; boolean ended = false;
            for (List<String> g; (g = ssip.read()) != null; ) {
                String code = g.get(0).substring(0, 3);
                if (code.equals("701")) begin = System.nanoTime();
                else if (code.equals("700") && g.size() >= 3) {  // INDEX MARK: the name is "start:end"
                    String name = g.get(2).substring(4);
                    int colon = name.indexOf(':');
                    if (colon < 0) continue;
                    written = (int) ((System.nanoTime() - begin) * RATE / 1_000_000_000L);
                    rangeStart(callback, written, Integer.parseInt(name.substring(0, colon)), Integer.parseInt(name.substring(colon + 1)));
                } else if (code.equals("702") || code.equals("703")) { ended = code.equals("702"); break; }  // END, CANCEL
            }
            if (!ended && !stopped) callback.error(TextToSpeech.ERROR_SERVICE); else callback.done();
        } catch (IOException | RuntimeException e) {
            android.util.Log.w("apklayer-tts", "speech failed", e);
            if (!stopped) callback.error(TextToSpeech.ERROR_SERVICE);
        } finally { speaking = null; }
    }
}
