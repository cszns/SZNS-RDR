package dev.peanuts.ui;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;

final class ScopedCopy {
    private static final long RESERVE = 256L << 20;
    private ScopedCopy() {}

    static long budget(long available, long declared, boolean replacing) throws IOException {
        long budget = Math.max(0, available - RESERVE);
        if (budget == 0 || declared == 0 || declared > budget) {
            throw new IOException("Not enough free space for the private copy"
                    + (replacing ? " and the existing copy" : "") + ". Free space and try again.");
        }
        return budget;
    }

    interface Validator { void verify(File copy) throws IOException; }

    static void copy(InputStream in, File target, File staging, long declared, long budget, Validator validator) throws IOException {
        if (in == null) throw new IOException("The picker could not open this file.");
        File tmp = Files.createTempFile(staging.toPath(), ".stage-", ".part" + (target.getName().endsWith(".nsp") ? ".nsp" : "")).toFile();
        try {
            long total = 0;
            try (FileOutputStream out = new FileOutputStream(tmp)) {
                byte[] buffer = new byte[1 << 20];
                for (int count; (count = in.read(buffer)) != -1;) {
                    if (Thread.currentThread().isInterrupted()) throw new IOException("Copy cancelled.");
                    if (count > budget - total || (declared >= 0 && count > declared - total))
                        throw new IOException("File exceeds the available space or the picker size changed.");
                    out.write(buffer, 0, count);
                    total += count;
                }
                if (total == 0 || (declared >= 0 && total != declared))
                    throw new IOException("The picker returned an incomplete file.");
                out.getFD().sync();
            }
            if (Thread.currentThread().isInterrupted()) throw new IOException("Copy cancelled.");
            validator.verify(tmp);
            if (Thread.currentThread().isInterrupted()) throw new IOException("Copy cancelled.");
            Files.move(tmp.toPath(), target.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        } finally {
            Files.deleteIfExists(tmp.toPath());
        }
    }
}
