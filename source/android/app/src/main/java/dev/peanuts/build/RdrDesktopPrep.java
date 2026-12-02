package dev.peanuts.build;

import dev.nxnative.android.BuildConfig;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Arrays;
import java.util.List;

/** Validates the private desktop pack against the launcher build's fixed RDR inputs. */
public final class RdrDesktopPrep {
    private static final int NATIVE_KEY_COUNT = 3583;
    private static final String NATIVE_KEYSET =
            "2cf2bf76a282daf62626d1fbed37fd0049a64ea8197dc548b98f924c0ec3a84f";
    private static final String TITLE = "01007820196A6000";
    private static final String REPREPARE = BuildConfig.NX_RDR_ON_DEVICE_PREP
            ? " Use Build or Rebuild on the game page."
            : " Prepare and import a new pack with this version's PC kit.";

    private RdrDesktopPrep() {}

    public static boolean enabled(String titleId) {
        return BuildConfig.NX_RDR_DESKTOP_PREP && TITLE.equalsIgnoreCase(titleId);
    }

    public static boolean ownsEnv(String line) {
        return line.startsWith("DM_PROFILE_PATH=") || line.startsWith("DM_PROFILE_PAIRS=")
                || line.startsWith("DM_PROFILE_SEED=") || line.startsWith("DM_PROFILE_PROGRAMS=")
                || line.startsWith("DM_VK_SHLIB=");
    }

    private static IOException incompatible(String reason) {
        return new IOException(reason + REPREPARE);
    }

    private static Path file(File root, String relative) throws IOException {
        Path base = root.getCanonicalFile().toPath();
        Path path = base.resolve(relative);
        if (!Files.isRegularFile(path, LinkOption.NOFOLLOW_LINKS)
                || !path.toRealPath().equals(path)) {
            throw incompatible("Missing or unsafe pack file " + relative + ".");
        }
        return path;
    }

    private static byte[] small(Path path, int limit) throws IOException {
        try (InputStream in = Files.newInputStream(path, LinkOption.NOFOLLOW_LINKS)) {
            byte[] bytes = new byte[limit + 1];
            int used = 0;
            int n;
            while (used < bytes.length && (n = in.read(bytes, used, bytes.length - used)) > 0) used += n;
            if (used == 0 || used > limit) throw incompatible("Invalid pack metadata size.");
            return Arrays.copyOf(bytes, used);
        }
    }

    private static String sha256(byte[] bytes) {
        try {
            byte[] hash = MessageDigest.getInstance("SHA-256").digest(bytes);
            StringBuilder hex = new StringBuilder(64);
            for (byte b : hash) {
                hex.append(Character.forDigit((b >>> 4) & 15, 16));
                hex.append(Character.forDigit(b & 15, 16));
            }
            return hex.toString();
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }

    public static final class Metadata {
        public final File library;
        public final byte[] profile;
        public final byte[] pairs;

        private Metadata(File library, byte[] profile, byte[] pairs) {
            this.library = library;
            this.profile = profile;
            this.pairs = pairs;
        }
    }

    public static Metadata validate(File root) throws IOException {
        if (root == null) throw incompatible("No desktop pack was selected.");
        String libDir = "shaders/v-" + BuildConfig.NX_DMSH_VK_CHAIN + "/";
        Path lib = file(root, libDir + "dmsh_vk.lib");
        byte[] header = new byte[128];
        try (FileChannel channel = FileChannel.open(lib, StandardOpenOption.READ, LinkOption.NOFOLLOW_LINKS)) {
            ByteBuffer words = ByteBuffer.wrap(header).order(ByteOrder.LITTLE_ENDIAN);
            while (words.hasRemaining()) {
                if (channel.read(words) <= 0) throw incompatible("The shader library header is incomplete.");
            }
            if (!field(header, 0, 4).equals("MSVK")
                    || header[4] != 1 || header[5] != 0 || header[6] != 0 || header[7] != 0
                    || !field(header, 24, 16).equals(BuildConfig.NX_DMSH_VK_CHAIN)
                    || !field(header, 40, 16).equals(TITLE)
                    || !field(header, 56, 16).equals(BuildConfig.NX_RDR_DESKTOP_INPUTS)
                    || !field(header, 116, 12).equals(BuildConfig.NX_DMSH_VK_ABI)) {
                throw incompatible("The shader library header does not match this game and app build.");
            }
            if (BuildConfig.NX_RDR_ON_DEVICE_PREP)
                checkLibraryIndex(channel, words, NATIVE_KEY_COUNT, NATIVE_KEYSET);
        }
        List<String> stamp = Arrays.asList(new String(small(file(root, libDir + "inputs.tsv"), 4096),
                StandardCharsets.US_ASCII).split("\\R"));
        checkStamp(stamp, "game", TITLE);
        checkStamp(stamp, "inputs", BuildConfig.NX_RDR_DESKTOP_INPUTS);
        byte[] pairs = small(file(root, "shader.pairs"), 65536);
        byte[] profile = small(file(root, "profile.bin"), 65536);
        if (pairs.length % 16 != 0 || !sha256(pairs).equals(BuildConfig.NX_RDR_DESKTOP_PAIRS)) {
            throw incompatible("The shader pairs do not match this app build.");
        }
        if (!sha256(profile).equals(BuildConfig.NX_RDR_DESKTOP_PROFILE)) {
            throw incompatible("The runtime profile does not match this app build.");
        }
        return new Metadata(lib.toFile(), profile, pairs);
    }

    // Match the sorted, lowercase, newline-terminated key digest checked by the packer.
    static void checkLibraryIndex(FileChannel channel, ByteBuffer header, int expectedCount,
                                  String expectedDigest) throws IOException {
        final int entrySize = 64;
        int count = header.getInt(72);
        int offset = header.getInt(76);
        if (count != expectedCount || offset < 128 || (long) offset + (long) count * entrySize > channel.size()) {
            throw incompatible("Invalid native shader library index.");
        }
        ByteBuffer entries = ByteBuffer.allocate(count * entrySize).order(ByteOrder.LITTLE_ENDIAN);
        channel.position(offset);
        while (entries.hasRemaining()) {
            if (channel.read(entries) <= 0) throw incompatible("The native shader library index is incomplete.");
        }
        long[] sorted = new long[count];
        for (int i = 0; i < count; i++) sorted[i] = entries.getLong(i * entrySize) ^ Long.MIN_VALUE;
        Arrays.sort(sorted);
        byte[] text = new byte[count * 17];
        byte[] hex = "0123456789abcdef".getBytes(StandardCharsets.US_ASCII);
        for (int i = 0; i < count; i++) {
            if (i > 0 && sorted[i] == sorted[i - 1]) throw incompatible("Duplicate native shader key.");
            long raw = sorted[i] ^ Long.MIN_VALUE;
            for (int digit = 15; digit >= 0; digit--) {
                text[i * 17 + digit] = hex[(int)(raw & 15)];
                raw >>>= 4;
            }
            text[i * 17 + 16] = '\n';
        }
        if (!sha256(text).equals(expectedDigest)) throw incompatible("The native shader keyset does not match this app build.");
    }

    private static String field(byte[] bytes, int offset, int length) {
        int end = offset + length;
        while (end > offset && bytes[end - 1] == 0) end--;
        return new String(bytes, offset, end - offset, StandardCharsets.US_ASCII);
    }

    private static void checkStamp(List<String> lines, String key, String expected) throws IOException {
        List<String> matches = new java.util.ArrayList<>();
        for (String line : lines) if (line.startsWith(key + "\t")) matches.add(line);
        if (matches.size() != 1 || !matches.get(0).equals(key + "\t" + expected)) {
            throw incompatible("The shader library stamp does not match this app build.");
        }
    }

    public static String problem(File root) {
        try {
            validate(root);
            return null;
        } catch (IOException e) {
            String message = e.getMessage();
            return message != null && message.endsWith(REPREPARE)
                    ? message : "The desktop pack could not be read." + REPREPARE;
        }
    }
}
