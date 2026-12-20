# Text-to-speech

Apps that call `android.speech.tts.TextToSpeech` (e-book readers, navigation, accessibility) get an engine that speaks through the desktop's
speech-dispatcher.

## Parts
- **Engine app `org.apklayer.tts`** (source `tests/apps/apklayer-tts-engine/`, built with `tests/apps/build.sh apklayer-tts-engine`): a
  `TextToSpeechService` ("System voices"). Per utterance it runs `spd-say -w -l <lang> [-y <voice>] -r <rate> -p <pitch> -i <volume> -- <text>`
  (`-w` returns when the speech ended: that is `done`; `onStop` ends the process and runs `spd-say -S`). Install it as a system app:
  `apklayer install --system apklayer-tts-engine.apk`. A system engine is what `TextToSpeech` picks when `Settings.Secure.tts_default_synth` is unset.
- **`texttospeech` system service** (`runtime/host/java/apklayer/host/HostTextToSpeech.java`, looked up in `ShadowHostServiceManager`): Android 16's
  `TextToSpeech` reaches a system engine through `ITextToSpeechManager.createSession`; the class binds the engine for the app and hands over its binder.
- `HostPlainShadows.TextToSpeech`: Robolectric's `ShadowTextToSpeech` (a recorder that never calls `onInit`) is replaced by the framework's own class.

## Mapping
Android rate/pitch 100 = normal become spd -100..100 (value minus 100, clamped); volume 0..1 becomes -100..0. Voices come from `spd-say -L`
(name, language); `onIsLanguageAvailable`, `onLoadLanguage`, `onLoadVoice`, `onGetDefaultVoiceNameFor` use them (ISO 3 codes of Android are
mapped to the 2-letter ones). The command is found at `/usr/bin/spd-say` (the app's PATH is Android's); the instance property
`apklayer.tts.speech` (`apklayer prop set`, from the instance's next start) names another command: the test's recording sink.

## Not supported
- Per-word progress (`onRangeStart`): `spd-say` gives no index marks; an SSIP socket client with `SET self NOTIFICATION index_marks on` would.
- `synthesizeToFile`: spd-say makes no audio data; the engine reports `ERROR_SYNTHESIS`.
- Real audible speech is not checked by the tests (headless VM): `tests/vm/tts.sh` (group `tts`) replaces spd-say by a script that records its arguments.
- The engine APK is not yet part of the runtime bundle or `tools/sysapps.list` (that list names outputs of the LineageOS tree).
