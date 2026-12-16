package hello.cipher;

import android.app.Activity;
import android.os.Bundle;
import javax.crypto.Cipher;
import javax.crypto.SecretKeyFactory;
import javax.crypto.spec.IvParameterSpec;
import javax.crypto.spec.PBEKeySpec;
import javax.crypto.spec.SecretKeySpec;

/** The Google Play licensing library's AESObfuscator pattern: one Cipher per direction, reused; a decrypt of garbage (BadPadding) first, then ordinary use. */
public class Main extends Activity {
    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        try {
            SecretKeySpec key = new SecretKeySpec(SecretKeyFactory.getInstance("PBEWITHSHAAND256BITAES-CBC-BC")
                    .generateSecret(new PBEKeySpec("pw".toCharArray(), new byte[] {1, 2, 3, 4, 5, 6, 7, 8}, 1024, 256)).getEncoded(), "AES");
            byte[] iv = new byte[16];
            Cipher enc = Cipher.getInstance("AES/CBC/PKCS5Padding"), dec = Cipher.getInstance("AES/CBC/PKCS5Padding");
            enc.init(Cipher.ENCRYPT_MODE, key, new IvParameterSpec(iv));
            dec.init(Cipher.DECRYPT_MODE, key, new IvParameterSpec(iv));
            try { dec.doFinal(new byte[32]); System.out.println("[cipher] " + "garbage decrypted?"); } catch (java.security.GeneralSecurityException e) { System.out.println("[cipher] " + "garbage: " + e); }
            byte[] c = enc.doFinal("hello".getBytes());
            System.out.println("[cipher] " + "enc " + c.length);
            System.out.println("[cipher] " + "dec " + new String(dec.doFinal(c)));
            System.out.println("[cipher] " + "enc2 " + enc.doFinal("again".getBytes()).length);
            System.out.println("[cipher] " + "RESULT PASS");
        } catch (Throwable t) { System.out.println("[cipher] RESULT FAIL " + t); t.printStackTrace(System.out); }
        finish();
    }
}
