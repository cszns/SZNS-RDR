package dev.nxnative.android;

import android.content.Context;

import dev.peanuts.build.RdrDesktopPrep;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.LinkedHashSet;
import java.util.Set;
import java.util.TreeSet;

/** Build-time checks for the RDR update qualified in O24. No shader records ship in the APK. */
final class RdrPreparedMetadata {
    static final String TITLE = "01007820196A6000";
    private static final String INPUTS = "d79f08e3435e";
    private static final String KEYSET = "2cf2bf76a282daf62626d1fbed37fd0049a64ea8197dc548b98f924c0ec3a84f";
    private static final int KEY_COUNT = 3583;
    private static final int PAIR_COUNT = 90;
    private static final String[][] GENERATED = {
        {"shader_map.tsv", "f5db7f7c21345719250e1a7e3d7288179d4f45510c8a6698138fa590f9650668"},
        {"shader_facts.tsv", "f2ba7b14c9b0912d59d94603955272d90ab8f1b5b538d5f541340e5c62f089cb"},
        {"shader_pairs.tsv", "44494cb6989f1bc8abe9509451766f24ec3178ec3a50ad4d6c8e44f422f182af"},
        {"pso_pairs.tsv", "f7ff7877621c87f2aad2cfbdd8d307f55c6b02161dd3e80adb19a3eb2f668d57"}
    };
    private static final String[][] AUXILIARY = {
        {"shader_map.tsv.conflicts.tsv", "9027ebaa0013f171b19fac84a1cb371690776f242a887db69164ff3084449568"},
        {"bf_want.tsv", "8e91845e3b2e8793a97b7a0e7c33c58ad92761e7d2ed7ffe60f8fb0e196649cf"}
    };

    private RdrPreparedMetadata() {}

    static boolean enabled(String title) {
        return BuildConfig.NX_RDR_ON_DEVICE_PREP && TITLE.equalsIgnoreCase(title);
    }

    private static IOException bad(String detail) {
        return new IOException("RDR shader compatibility check: " + detail
                + ". Use a complete, unmodified Red Dead Redemption 1.0.4 and tap Retry.");
    }

    static File root(File split) { return new File(split, "rdr-profiles"); }

    static void project(File split, File authored) throws IOException {
        File profile = new File(root(split), TITLE);
        Files.createDirectories(profile.toPath());
        copy(new File(authored, "game.tsv"), new File(profile, "game.tsv"));
        File patches = new File(authored, "patches.py");
        if (patches.isFile()) copy(patches, new File(profile, "patches.py"));
        for (String[] row : GENERATED) checkedCopy(new File(split, row[0]), profile, row);
        for (String[] row : AUXILIARY) {
            File generated = new File(split, row[0]);
            checkedCopy(generated.isFile() ? generated : new File(authored, row[0]), profile, row);
        }
        for (String name : new String[] {"geo_mesh.tsv", "dual_want.tsv"}) {
            if (new File(split, name).exists() || new File(authored, name).exists()
                    || new File(profile, name).exists()) throw bad("unexpected " + name);
        }
        Set<String> keys = new TreeSet<>();
        for (String line : Files.readAllLines(new File(profile, "shader_map.tsv").toPath())) {
            if (line.isEmpty() || line.startsWith("#") || line.startsWith("package\t")) continue;
            String[] fields = line.split("\\t", 5);
            if (fields.length < 4 || !key(fields[3])) throw bad("invalid shader map row");
            keys.add(fields[3]);
        }
        checkKeys(keys);
        Set<String> seen = new LinkedHashSet<>();
        for (String name : new String[] {"shader_pairs.tsv", "pso_pairs.tsv"}) {
            for (String line : Files.readAllLines(new File(profile, name).toPath())) {
                String value = line.trim();
                if (value.isEmpty() || value.startsWith("#")) continue;
                String[] pair = value.split("\\s+");
                if (pair.length != 2 || !keys.contains(pair[0]) || !keys.contains(pair[1]))
                    throw bad("invalid shader pair");
                seen.add(pair[0] + pair[1]);
            }
        }
        ByteArrayOutputStream encoded = new ByteArrayOutputStream(PAIR_COUNT * 16);
        for (String pair : seen) {
            for (int index = 0; index < pair.length(); index += 2)
                encoded.write(Integer.parseInt(pair.substring(index, index + 2), 16));
        }
        byte[] pairs = encoded.toByteArray();
        if (seen.size() != PAIR_COUNT || !hash(pairs).equals(BuildConfig.NX_RDR_DESKTOP_PAIRS))
            throw bad("ordered shader pairs did not match the approved 90 pairs");
        Files.write(new File(root(split), "shader.pairs").toPath(), pairs);
    }

    // The library is created by the regular Vulkan builder using the validated profile.
    // Require the exact qualified keyset again, including when reusing a local job output.
    static void library(File shaderRoot) throws IOException {
        File directory = new File(shaderRoot, "v-" + BuildConfig.NX_DMSH_VK_CHAIN);
        File stamp = new File(directory, "inputs.tsv");
        if (!stamp.isFile() || stamp.length() > 4096) throw bad("missing shader inputs stamp");
        if (!INPUTS.equals(BuildConfig.NX_RDR_DESKTOP_INPUTS)) throw bad("incorrect application inputs pin");
        int games = 0, inputs = 0;
        for (String line : Files.readAllLines(stamp.toPath())) {
            if (line.startsWith("game\t")) {
                games++;
                if (!line.equals("game\t" + TITLE)) throw bad("incorrect shader stamp title");
            }
            if (line.startsWith("inputs\t")) {
                inputs++;
                if (!line.equals("inputs\t" + INPUTS)) throw bad("incorrect shader inputs stamp");
            }
        }
        if (games != 1 || inputs != 1) throw bad("ambiguous shader inputs stamp");
        try (RandomAccessFile file = new RandomAccessFile(new File(directory, "dmsh_vk.lib"), "r")) {
            byte[] header = new byte[128];
            file.readFully(header);
            if (!field(header, 0, 4, "MSVK") || header[4] != 1 || header[5] != 0
                    || header[6] != 0 || header[7] != 0
                    || !field(header, 24, 16, BuildConfig.NX_DMSH_VK_CHAIN)
                    || !field(header, 40, 16, TITLE) || !field(header, 56, 16, INPUTS)
                    || !field(header, 116, 12, BuildConfig.NX_DMSH_VK_ABI))
                throw bad("incorrect Vulkan library header");
            java.nio.ByteBuffer words = java.nio.ByteBuffer.wrap(header)
                    .order(java.nio.ByteOrder.LITTLE_ENDIAN);
            int count = words.getInt(72), entries = words.getInt(76);
            if (count != KEY_COUNT || entries < 128 || (long) entries + 64L * count > file.length())
                throw bad("incorrect shader library index");
            Set<String> keys = new TreeSet<>();
            for (int i = 0; i < count; i++) {
                file.seek((long) entries + 64L * i);
                long raw = Long.reverseBytes(file.readLong());
                keys.add(String.format(java.util.Locale.ROOT, "%016x", raw));
            }
            checkKeys(keys);
        }
    }

    static void install(Context c, File split, File pack) throws IOException {
        byte[] profile;
        try (java.io.DataInputStream asset = new java.io.DataInputStream(
                c.getAssets().open("profiles/" + TITLE + ".profile.bin"))) {
            profile = new byte[12200];
            asset.readFully(profile);
            if (asset.read() != -1) throw bad("incorrect runtime profile size");
        }
        if (!hash(profile).equals(BuildConfig.NX_RDR_DESKTOP_PROFILE))
            throw bad("incorrect signed runtime profile");
        File pairFile = new File(root(split), "shader.pairs");
        byte[] pairs = verified(pairFile, BuildConfig.NX_RDR_DESKTOP_PAIRS, PAIR_COUNT * 16);
        library(new File(pack, "shaders"));
        replace(profile, new File(pack, "profile.bin"));
        replace(pairs, new File(pack, "shader.pairs"));
        RdrDesktopPrep.validate(pack);
    }

    private static boolean field(byte[] header, int offset, int n, String value) {
        byte[] expected = value.getBytes(StandardCharsets.US_ASCII);
        if (expected.length > n) return false;
        for (int i = 0; i < n; i++) {
            if (header[offset + i] != (i < expected.length ? expected[i] : 0)) return false;
        }
        return true;
    }

    private static boolean key(String key) { return key.matches("[0-9a-f]{16}"); }

    private static void checkKeys(Set<String> keys) throws IOException {
        byte[] text = (String.join("\n", keys) + "\n").getBytes(StandardCharsets.US_ASCII);
        if (keys.size() != KEY_COUNT || !hash(text).equals(KEYSET))
            throw bad("keyset differs from the approved 3583 shaders");
    }

    private static void checkedCopy(File source, File directory, String[] row) throws IOException {
        Files.write(new File(directory, row[0]).toPath(), verified(source, row[1], 4 << 20));
    }

    private static byte[] verified(File file, String wanted, int limit) throws IOException {
        if (!file.isFile() || file.length() > limit) throw bad("missing or oversized " + file.getName());
        byte[] bytes = Files.readAllBytes(file.toPath());
        if (bytes.length > limit || !wanted.equals(hash(bytes))) throw bad("digest mismatch for " + file.getName());
        return bytes;
    }

    private static String hash(byte[] bytes) {
        try {
            byte[] digest = MessageDigest.getInstance("SHA-256").digest(bytes);
            StringBuilder text = new StringBuilder(64);
            for (byte b : digest) {
                text.append(Character.forDigit((b >>> 4) & 15, 16));
                text.append(Character.forDigit(b & 15, 16));
            }
            return text.toString();
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }

    private static void copy(File from, File to) throws IOException {
        Files.copy(from.toPath(), to.toPath(), StandardCopyOption.REPLACE_EXISTING);
    }

    private static void replace(byte[] bytes, File file) throws IOException {
        File temp = File.createTempFile(file.getName(), ".partial", file.getParentFile());
        try {
            try (java.io.FileOutputStream stream = new java.io.FileOutputStream(temp)) {
                stream.write(bytes);
                stream.getFD().sync();
            }
            Files.move(temp.toPath(), file.toPath(), StandardCopyOption.ATOMIC_MOVE,
                    StandardCopyOption.REPLACE_EXISTING);
        } finally {
            Files.deleteIfExists(temp.toPath());
        }
    }
}
