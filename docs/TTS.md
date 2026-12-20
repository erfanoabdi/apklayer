# Text-to-speech

Apps that call `android.speech.tts.TextToSpeech` (e-book readers, navigation, accessibility) get an engine that speaks through the desktop's
speech-dispatcher.

## Parts
- **Engine app `org.apklayer.tts`** (source `tests/apps/apklayer-tts-engine/`): a `TextToSpeechService` ("System voices"). `Ssip.java` is an SSIP client on
  speech-dispatcher's Unix socket (`$XDG_RUNTIME_DIR/speech-dispatcher/speechd.sock`; the daemon is started with `speech-dispatcher --spawn` when nobody listens).
  Per utterance: `SET SELF` language/voice/rate/pitch/volume, SSML mode with a `<mark name="start:end"/>` before each word, `NOTIFICATION ALL`, `SPEAK`.
  `BEGIN` -> onStart, each index mark -> `onRangeStart(start, end)`, `END` -> onDone. `onStop` sends `CANCEL SELF` (audio stops; QUEUE_FLUSH uses it).
  The range markers are timed by the frames the playback queue plays, so the engine feeds it silence matching the daemon's elapsed time (the daemon plays the sound itself).
  `synthesizeToFile` (the framework's `FileSynthesisCallback`) renders a WAV with `espeak-ng --stdout` and hands over its PCM.
  Voices: `LIST SYNTHESIS_VOICES` without variants (ISO 3 codes of Android are mapped to 2-letter ones).
- **Shipped** as a system app of the runtime bundle: `tools/release/runtime-bundle.sh` builds the APK into `system-apps/`, `apklayer setup` installs it, and
  `tools/sysapps.list` marks it system. A system engine is what `TextToSpeech` picks when `Settings.Secure.tts_default_synth` is unset.
  Needs `speech-dispatcher` and `espeak-ng` (apt) on the host.
- **`texttospeech` system service** (`runtime/host/java/apklayer/host/HostTextToSpeech.java`, looked up in `ShadowHostServiceManager`): Android 16's
  `TextToSpeech` reaches a system engine through `ITextToSpeechManager.createSession`; the class binds the engine for the app and hands over its binder.
- `HostPlainShadows.TextToSpeech`: Robolectric's `ShadowTextToSpeech` (a recorder that never calls `onInit`) is replaced by the framework's own class.

## Mapping
Android rate/pitch 100 = normal become spd -100..100 (value minus 100, clamped); volume 0..1 becomes -100..0.

## Test
`tests/run tts` (`tests/vm/tts.sh`, `tests/vm/tts-check.py`): the real daemon plays into a PulseAudio null sink, `parec` records its monitor, and the checks
are on samples (audible speech, silence after stop and flush), onRangeStart per word, the WAV of synthesizeToFile, languages and voices.
