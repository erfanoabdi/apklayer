package hello.tone;

import android.app.Activity;
import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;
import android.os.Bundle;
import android.util.Log;

/** Plays a 440 Hz sine (48 kHz stereo, USAGE_MEDIA, as another app of the phone would) until the process ends: the source of tests/vm/android-auto-audio.py. */
public class Main extends Activity {
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        new Thread(() -> {
            AudioTrack track = new AudioTrack.Builder()
                    .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA).setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
                    .setAudioFormat(new AudioFormat.Builder().setSampleRate(48000).setChannelMask(AudioFormat.CHANNEL_OUT_STEREO).setEncoding(AudioFormat.ENCODING_PCM_16BIT).build())
                    .setBufferSizeInBytes(16384).setTransferMode(AudioTrack.MODE_STREAM).build();
            track.play();
            Log.i("hello-tone", "playing 440 Hz");
            short[] pcm = new short[1920];
            long frame = 0;
            while (true) {
                for (int n = 0; n < 960; n++, frame++) pcm[2 * n] = pcm[2 * n + 1] = (short) (Math.sin(2 * Math.PI * 440 * frame / 48000) * 8000);
                track.write(pcm, 0, pcm.length, AudioTrack.WRITE_BLOCKING);
            }
        }, "tone").start();
    }
}
