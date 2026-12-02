import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
JAVA = ROOT / "android/app/src/main/java/dev/peanuts"

class ArchiveLimits(unittest.TestCase):
    def test_limits(self):
        with tempfile.TemporaryDirectory() as d:
            tmp = pathlib.Path(d)
            sources = []

            for group, name in [
                ("mods", "ModStore"),
                ("mods", "ModImporter"),
                ("mii", "MiiStore"),
                ("mii", "MiiImport"),
            ]:
                text = (JAVA / group / (name + ".java")).read_text()

                if name == "ModImporter":
                    assert "8L << 30" in text
                    assert "ZIP_MAX_ENTRIES = 100000" in text
                    text = text.replace("8L << 30", "65536L", 1)
                    text = text.replace(
                        "ZIP_MAX_ENTRIES = 100000",
                        "ZIP_MAX_ENTRIES = 4", 1)

                if name == "MiiImport":
                    assert "512L << 20" in text
                    assert "ZIP_MAX_ENTRIES = 100000" in text
                    text = text.replace("512L << 20", "65536L", 1)
                    text = text.replace(
                        "ZIP_MAX_ENTRIES = 100000",
                        "ZIP_MAX_ENTRIES = 4", 1)

                p = tmp / (name + ".java")
                p.write_text(text)
                sources.append(str(p))

            runner = tmp / "ArchiveTest.java"
            runner.write_text(r'''
import java.io.*;
import java.nio.file.*;
import java.util.zip.*;
import dev.peanuts.mods.ModImporter;
import dev.peanuts.mii.MiiImport;

public class ArchiveTest {
    interface Action {
        void run() throws Exception;
    }

    static void reject(String label, String expected,
                       Action action) throws Exception {
        try {
            action.run();
        } catch (IOException e) {
            if (!e.getMessage().contains(expected))
                throw new AssertionError(label, e);
            System.out.println("PASS: " + label);
            return;
        }
        throw new AssertionError("Accepted: " + label);
    }

    static byte[] zip(int entries, int bytes)
            throws Exception {
        ByteArrayOutputStream b = new ByteArrayOutputStream();
        try (ZipOutputStream z = new ZipOutputStream(b)) {
            for (int i = 0; i < entries; i++) {
                z.putNextEntry(new ZipEntry("romfs/file" + i));
                z.write(new byte[bytes]);
                z.closeEntry();
            }
        }
        return b.toByteArray();
    }

    static byte[] named(String name, int bytes)
            throws Exception {
        ByteArrayOutputStream b = new ByteArrayOutputStream();
        try (ZipOutputStream z = new ZipOutputStream(b)) {
            z.putNextEntry(new ZipEntry(name));
            z.write(new byte[bytes]);
            z.closeEntry();
        }
        return b.toByteArray();
    }

    static void mod(byte[] data) throws Exception {
        File dir = Files.createTempDirectory(
            Path.of(System.getProperty("java.io.tmpdir")),
            "mod-limit-").toFile();

        ModImporter.extractZip(
            new ByteArrayInputStream(data), dir, 0, null);
    }

    static void mii(byte[] data) throws Exception {
        MiiImport.read(new ByteArrayInputStream(data));
    }

    public static void main(String[] args) throws Exception {
        mod(zip(4, 16384));
        System.out.println("PASS: Mod exact byte and entry limits");

        reject("Mod byte overflow", "ZIP extraction limit",
            () -> mod(zip(2, 32769)));

        reject("Mod entry overflow", "Too many ZIP entries",
            () -> mod(zip(5, 1)));

        reject("Mod path traversal", "unsafe entry name",
            () -> mod(named("../outside", 1)));

        reject("Mod directory payload", "Invalid ZIP directory",
            () -> mod(named("romfs/", 10)));

        mii(zip(4, 16384));
        System.out.println("PASS: Mii exact byte and entry limits");

        reject("Mii byte overflow", "ZIP processing limit",
            () -> mii(zip(2, 32769)));

        reject("Mii entry overflow", "Too many ZIP entries",
            () -> mii(zip(5, 1)));

        System.out.println("PASS: All eight boundary checks");
    }
}
''')

            subprocess.run(
                ["javac", "-encoding", "UTF-8",
                 "-d", d, *sources, str(runner)],
                check=True, timeout=60)

            subprocess.run(
                ["java", "-Xmx128m",
                 "-Djava.io.tmpdir=" + d,
                 "-cp", d, "ArchiveTest"],
                check=True, timeout=60)

if __name__ == "__main__":
    unittest.main()
