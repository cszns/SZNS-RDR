package dev.peanuts.ui;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.provider.OpenableColumns;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.util.Locale;

public final class ScopedRdrImport {
    static final int BASE = 7331, UPDATE = 7332;
    private static Thread worker;
    private ScopedRdrImport() {}

    public static File root(android.content.Context context) {
        File external = context.getExternalFilesDir(null);
        return new File(external != null ? external : context.getFilesDir(), "rdr-import");
    }

    private static File slot(Activity activity, int request) {
        return new File(root(activity), request == BASE ? "rdr-base.nsp" : "rdr-update.nsp");
    }

    static String status(Activity activity, int request) {
        File file = slot(activity, request);
        return file.isFile() ? "Copied into this app (" + (file.length() >> 20) + " MiB)" : "Choose your own NSP";
    }

    public static void choose(Activity activity) {
        new AlertDialog.Builder(activity).setTitle("Add Red Dead Redemption")
                .setItems(new String[]{"Choose base NSP", "Choose update NSP (1.0.4)"},
                        (dialog, choice) -> pick(activity, choice == 0 ? BASE : UPDATE))
                .setNegativeButton("Cancel", null).show();
    }

    static void pick(Activity activity, int request) {
        if (!dev.peanuts.PeanutsPrefs.hasKeys(activity)) {
            Toast.makeText(activity, "Choose your prod.keys before importing NSPs.", Toast.LENGTH_LONG).show();
            LibrarySettings.pickKeys(activity);
            return;
        }
        if (worker != null || dev.peanuts.build.BuildPipeline.queueing()) {
            Toast.makeText(activity, "Finish or stop the current import or build first.", Toast.LENGTH_LONG).show();
            return;
        }
        if (request == UPDATE && !slot(activity, BASE).isFile()) {
            Toast.makeText(activity, "Choose the base NSP first.", Toast.LENGTH_LONG).show();
            return;
        }
        activity.startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*")
                .addCategory(Intent.CATEGORY_OPENABLE).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION), request);
    }

    static boolean result(Activity activity, int request, int result, Intent data) {
        if (request != BASE && request != UPDATE) return false;
        if (result != Activity.RESULT_OK || data == null || data.getData() == null) return true;
        if (worker != null || dev.peanuts.build.BuildPipeline.queueing()) {
            Toast.makeText(activity, "Finish or stop the current import or build first.", Toast.LENGTH_LONG).show();
            return true;
        }
        Uri uri = data.getData();
        if (!"content".equals(uri.getScheme())) return true;
        AlertDialog progress = new AlertDialog.Builder(activity).setTitle("Copying NSP")
                .setMessage("Keep the launcher open while the NSP is copied into app storage.")
                .setNegativeButton("Cancel copy", (d, w) -> { if (worker != null) worker.interrupt(); })
                .setCancelable(false).show();
        worker = new Thread(() -> {
            String error = null;
            File target = slot(activity, request);
            File dir = target.getParentFile();
            try {
                if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("Cannot create experimental import storage.");
                File staging = new File(dir.getParentFile(), "rdr-import-staging");
                if (!staging.isDirectory() && !staging.mkdirs()) throw new IOException("Cannot create private staging storage.");
                File[] stale = staging.listFiles((d, n) -> n.startsWith(".stage-") && n.endsWith(".part.nsp"));
                if (stale != null) for (File file : stale) Files.deleteIfExists(file.toPath());
                long size = packageSize(activity, uri);
                long budget = ScopedCopy.budget(dir.getUsableSpace(), size, target.exists());
                try (InputStream input = activity.getContentResolver().openInputStream(uri)) {
                    ScopedCopy.copy(input, target, staging, size, budget, copy -> verifyNsp(activity, request, copy));
                }
            } catch (IOException | RuntimeException ex) {
                error = ex instanceof IOException ? ex.getMessage() : "The picker no longer grants read access. Choose the file again.";
            }
            String resultText = error;
            activity.runOnUiThread(() -> {
                worker = null;
                if (activity.isFinishing() || activity.isDestroyed()) return;
                progress.dismiss();
                if (resultText != null)
                    new AlertDialog.Builder(activity).setTitle("NSP copy stopped").setMessage(resultText)
                            .setPositiveButton("Close", null).show();
                else {
                    Toast.makeText(activity, "NSP copied. Leave free space for the prepared game and shader pack.", Toast.LENGTH_LONG).show();
                    Library.changed(activity);
                    Library.rescan(activity);
                }
            });
        }, "rdr-scoped-copy");
        worker.start();
        return true;
    }

    private static void verifyNsp(Activity activity, int request, File file) throws IOException {
        if (!ImporterPort.ensureKeys(activity)) throw new IOException("The native importer could not load prod.keys.");
        String result = ImporterPort.get().probe(file.getPath());
        if (result != null) {
            try {
                org.json.JSONArray components = new org.json.JSONArray(result);
                int kind = request == BASE ? 0 : 1;
                String expected = request == BASE ? "01007820196A6000" : "01007820196A6800";
                for (int i = 0; i < components.length(); i++) {
                    org.json.JSONObject item = components.optJSONObject(i);
                    if (item != null && expected.equalsIgnoreCase(item.optString("title_id"))
                            && item.optInt("kind", -1) == kind
                            && item.optLong("version", -1) == (request == BASE ? 0 : 262144)) return;
                }
            } catch (org.json.JSONException e) {
                throw new IOException("The native importer returned an invalid NSP description.", e);
            }
        }
        throw new IOException(request == BASE ? "Choose the supported Red Dead Redemption base NSP."
                : "Choose the matching Red Dead Redemption 1.0.4 update NSP.");
    }

    private static long packageSize(Activity activity, Uri uri) throws IOException {
        try (Cursor cursor = activity.getContentResolver().query(uri,
                new String[]{OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE}, null, null, null)) {
            if (cursor == null || !cursor.moveToFirst() || cursor.isNull(0)
                    || !cursor.getString(0).toLowerCase(Locale.ROOT).endsWith(".nsp"))
                throw new IOException("Choose a base or update file ending in .nsp.");
            return cursor.isNull(1) ? -1 : cursor.getLong(1);
        }
    }

    static boolean ownsBuild(Activity activity, GameSheet.State request) {
        try {
            if (request.home == null || request.nup == null || request.base == null || request.update == null)
                return false;
            java.nio.file.Path root = root(activity).getCanonicalFile().toPath();
            return slot(activity, BASE).getCanonicalFile().equals(request.base.getCanonicalFile())
                    && slot(activity, UPDATE).getCanonicalFile().equals(request.update.getCanonicalFile())
                    && request.nup.getCanonicalFile().toPath().startsWith(root)
                    && request.home.getCanonicalFile().toPath().startsWith(root);
        } catch (IOException failure) {
            return false;
        }
    }

    static boolean copying() { return worker != null; }
}
