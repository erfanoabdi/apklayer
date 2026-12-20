package org.apklayer.tts;

import android.media.AudioFormat;
import android.speech.tts.SynthesisCallback;
import android.speech.tts.SynthesisRequest;
import android.speech.tts.TextToSpeech;
import android.speech.tts.TextToSpeechService;
import android.speech.tts.Voice;
import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;

/** Android TTS engine that speaks through speech-dispatcher's `spd-say` (the property apklayer.tts.speech names another command).
 *  shortcut: spd-say gives no index marks (no per-word progress) and no audio data (no synthesizeToFile): start/done per utterance only; upgrade by an SSIP socket client. */
public class Engine extends TextToSpeechService {
    /** The speech command: the instance property apklayer.tts.speech (`apklayer prop set`; the test's recording sink), else spd-say. */
    private static String spd() {
        try { String v = (String) Class.forName("android.os.SystemProperties").getMethod("get", String.class, String.class).invoke(null, "apklayer.tts.speech", ""); if (!v.isEmpty()) return v; }
        catch (ReflectiveOperationException | RuntimeException hidden) { /* the default */ }
        return new java.io.File("/usr/bin/spd-say").canExecute() ? "/usr/bin/spd-say" : "spd-say";  // the app's PATH is Android's
    }
    private volatile Process speaking;
    private volatile boolean stopped;
    private String language = "eng", country = "", variant = "";
    private List<Voice> voices;

    /** Runs spd-say with args until it ends; its output lines, or null when the command cannot run. */
    private List<String> run(boolean current, String... args) {
        List<String> cmd = new ArrayList<>(); cmd.add(spd()); cmd.addAll(Arrays.asList(args));
        try {
            Process p = new ProcessBuilder(cmd).redirectErrorStream(true).start();
            if (current) speaking = p;
            List<String> lines = new ArrayList<>();
            try (BufferedReader r = new BufferedReader(new InputStreamReader(p.getInputStream()))) { String l; while ((l = r.readLine()) != null) lines.add(l); }
            p.waitFor();
            return lines;
        } catch (Exception e) { return null; } finally { if (current) speaking = null; }
    }

    /** `spd-say -L` rows: NAME LANGUAGE VARIANT (the last two columns; the name may hold spaces); the header row is skipped. */
    private synchronized List<Voice> voices() {
        if (voices != null) return voices;
        List<Voice> list = new ArrayList<>(); Set<String> seen = new HashSet<>();
        List<String> rows = run(false, "-L");
        if (rows != null) for (String row : rows) {
            String[] t = row.trim().split("\\s+");
            if (t.length < 3 || t[0].equals("NAME")) continue;
            String name = String.join(" ", Arrays.copyOfRange(t, 0, t.length - 2));
            Locale locale = Locale.forLanguageTag(t[t.length - 2].replace('_', '-'));
            if (locale.getLanguage().isEmpty() || !seen.add(name)) continue;
            list.add(new Voice(name, locale, Voice.QUALITY_NORMAL, Voice.LATENCY_NORMAL, false, new HashSet<String>()));
        }
        return list.isEmpty() ? list : (voices = list);  // no voices (speech-dispatcher not there yet): ask again next time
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
        Process p = speaking;
        if (p != null) p.destroy();
        run(false, "-S");  // the daemon keeps a message queued after its client died
    }

    private static int clamp(int v) { return Math.max(-100, Math.min(100, v)); }

    @Override protected void onSynthesizeText(SynthesisRequest request, SynthesisCallback callback) {
        // synthesizeToFile hands over a file callback: spd-say produces no audio data
        if (callback.getClass().getSimpleName().contains("File")) { callback.error(TextToSpeech.ERROR_SYNTHESIS); return; }
        String lang = request.getLanguage();
        if (lang == null || lang.isEmpty()) lang = language;
        if (available(lang, request.getCountry()) == TextToSpeech.LANG_NOT_SUPPORTED) { callback.error(TextToSpeech.ERROR_NOT_INSTALLED_YET); return; }
        List<String> args = new ArrayList<>();
        args.add("-w");  // returns when the speech ended: the "done"
        args.add("-l"); args.add(iso2(lang));
        String voice = request.getVoiceName();
        if (voice != null && !voice.isEmpty()) { args.add("-y"); args.add(voice); }
        args.add("-r"); args.add(String.valueOf(clamp(request.getSpeechRate() - 100)));  // Android 100 = normal, spd 0 = normal
        args.add("-p"); args.add(String.valueOf(clamp(request.getPitch() - 100)));
        float volume = request.getParams() != null ? request.getParams().getFloat(TextToSpeech.Engine.KEY_PARAM_VOLUME, 1f) : 1f;
        args.add("-i"); args.add(String.valueOf(clamp(Math.round(volume * 100) - 100)));
        args.add("--"); args.add(String.valueOf(request.getCharSequenceText()));
        stopped = false;
        callback.start(22050, AudioFormat.ENCODING_PCM_16BIT, 1);
        List<String> out = run(true, args.toArray(new String[0]));
        if (out == null && !stopped) callback.error(TextToSpeech.ERROR_SERVICE); else callback.done();
    }
}
