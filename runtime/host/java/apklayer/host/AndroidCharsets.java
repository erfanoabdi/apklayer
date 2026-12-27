package apklayer.host;

import java.nio.charset.Charset;
import java.nio.charset.spi.CharsetProvider;
import java.util.Collections;
import java.util.Iterator;

/** Android (ICU) reads "UTF_8" as "UTF-8"; the JDK does not. Asked only for names the JDK itself does not know. */
public final class AndroidCharsets extends CharsetProvider {
    @Override public Charset charsetForName(String name) {
        String dashed = name.replace('_', '-');
        return !dashed.equals(name) && Charset.isSupported(dashed) ? Charset.forName(dashed) : null;
    }

    @Override public Iterator<Charset> charsets() { return Collections.emptyIterator(); }
}
