// java StripHashes.java <extracted modules> <jar dir>: each module as a modular jar without its ModuleHashes attribute (JDK 24+; jdk-image.sh builds an
// image from the jimage's modules without jmods). One JVM for all of them: two per module took minutes of a phone's first launch after an update.
import java.lang.classfile.*;
import java.lang.classfile.attribute.*;
import java.nio.file.*;
import java.util.spi.ToolProvider;

void main(String[] a) throws Exception {
    var cf = ClassFile.of();
    var jar = ToolProvider.findFirst("jar").orElseThrow();
    try (var modules = Files.newDirectoryStream(Path.of(a[0]))) {
        for (Path m : modules) {
            var info = m.resolve("module-info.class");
            Files.write(info, cf.transformClass(cf.parse(info), ClassTransform.dropping(e -> e instanceof ModuleHashesAttribute)));
            if (jar.run(System.out, System.err, "--create", "--file", a[1] + "/" + m.getFileName() + ".jar", "-C", m.toString(), ".") != 0) System.exit(1);
        }
    }
}
