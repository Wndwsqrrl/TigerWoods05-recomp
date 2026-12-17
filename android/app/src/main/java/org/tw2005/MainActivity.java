package org.tw2005;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.ProgressBar;
import android.widget.TextView;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.util.concurrent.Semaphore;

/* What the launcher opens. With the game's files in place it goes straight on
 * to GameActivity; without them it asks for the player's own disc image and
 * unpacks it into game_data. */
public class MainActivity extends Activity {
    private static final int PICK = 1;
    private static final long NTSC_U = 0xEDECA0B085890309L;   // check_xbe in src/main.cpp
    private static final long SPARE = 64L << 20;              // left free for saves and shaders

    private TextView status;
    private ProgressBar bar;
    private Button button;
    private volatile Thread worker;
    private volatile boolean stop;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (hasGame()) {
            play();
            return;
        }
        setContentView(R.layout.setup);
        status = findViewById(R.id.status);
        bar = findViewById(R.id.bar);
        button = findViewById(R.id.button);
        button.setOnClickListener(v -> {
            if (worker != null) stop = true;
            else pick();
        });
        button.requestFocus();   // a controller's A presses it
        File[] left = gameFolder() != null ? gameFolder().listFiles() : null;
        idle(left != null && left.length > 0 ? getString(R.string.setup_resume) : "");
    }

    @Override
    protected void onResume() {
        super.onResume();
        // Copied over from a PC while this was open.
        if (button != null && worker == null && hasGame()) play();
    }

    @Override
    protected void onDestroy() {
        stop = true;
        super.onDestroy();
    }

    private File gameFolder() {
        File root = getExternalFilesDir(null);
        return root == null ? null : new File(root, "game_data");
    }

    // The folders android_data_root() in src/main.cpp looks in.
    private boolean hasGame() {
        File f = gameFolder();
        return f != null && new File(f, DiscImage.MAIN_FILE).isFile()
                || new File("/sdcard/tw2005/game_data", DiscImage.MAIN_FILE).isFile();
    }

    private void play() {
        startActivity(new Intent(this, GameActivity.class));
        finish();
        overridePendingTransition(0, 0);
    }

    private void pick() {
        // Any type: no app has one for .xiso, and a provider may call an .iso
        // anything.
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*");
        try {
            startActivityForResult(i, PICK);
        } catch (ActivityNotFoundException e) {
            idle(getString(R.string.setup_no_picker));
        }
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request != PICK || result != RESULT_OK || data == null || data.getData() == null || worker != null) return;
        final Uri uri = data.getData();
        stop = false;
        shown = -1;
        button.setText(R.string.setup_cancel);
        bar.setIndeterminate(true);
        bar.setVisibility(View.VISIBLE);
        status.setText(R.string.setup_checking);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        Thread t = new Thread(() -> {
            final String text = unpack(uri);
            runOnUiThread(() -> {
                worker = null;
                if (isFinishing() || isDestroyed()) return;
                if (text == null) play();
                else idle(text);
            });
        }, "unpack");
        worker = t;
        t.start();
    }

    private void idle(String text) {
        getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        status.setText(text);
        bar.setVisibility(View.INVISIBLE);
        button.setText(R.string.setup_choose);
    }

    // On the worker. Null when the game is in place, else what to say.
    private String unpack(Uri uri) {
        final File folder = gameFolder();
        if (folder == null) return getString(R.string.setup_no_storage);
        try (ParcelFileDescriptor fd = getContentResolver().openFileDescriptor(uri, "r")) {
            // A pipe (a cloud drive's file) has no size and cannot be searched.
            if (fd == null || fd.getStatSize() < 0) return getString(R.string.setup_not_local);
            try (FileInputStream in = new FileInputStream(fd.getFileDescriptor())) {
                DiscImage disc = new DiscImage(in.getChannel());
                if (disc.mainFileHash() != NTSC_U && !acceptOtherVersion()) return "";
                if (!folder.isDirectory() && !folder.mkdirs()) return getString(R.string.setup_no_storage);
                long need = disc.missingBytes(folder) + SPARE - folder.getUsableSpace();
                if (need > 0) return getString(R.string.setup_no_space, gigabytes(need));
                if (!disc.unpack(folder, this::progress)) return getString(R.string.setup_stopped);
            }
            return null;
        } catch (DiscImage.DiscException e) {
            switch (e.problem) {
                case PS2: return getString(R.string.setup_ps2);
                case DAMAGED: return getString(R.string.setup_damaged);
                default: return getString(R.string.setup_not_xbox);
            }
        } catch (IOException | RuntimeException e) {   // a provider may throw either
            return getString(R.string.setup_failed, String.valueOf(e.getMessage()));
        }
    }

    private int shown = -1;

    private boolean progress(long done, long total, String file) {
        final int permille = total > 0 ? (int) (done * 1000 / total) : 0;
        if (permille != shown) {
            shown = permille;
            final String text = getString(R.string.setup_unpacking, permille / 10, gigabytes(done), gigabytes(total));
            runOnUiThread(() -> {
                if (worker == null || stop) return;
                bar.setIndeterminate(false);
                bar.setProgress(permille);
                status.setText(text);
            });
        }
        return !stop;
    }

    private boolean acceptOtherVersion() {
        final Semaphore answered = new Semaphore(0);
        final boolean[] yes = {false};
        runOnUiThread(() -> {
            if (isFinishing() || isDestroyed()) {
                answered.release();
                return;
            }
            new AlertDialog.Builder(this)
                    .setMessage(R.string.setup_other_version)
                    .setPositiveButton(R.string.setup_continue, (d, w) -> yes[0] = true)
                    .setNegativeButton(R.string.setup_cancel, null)
                    .setOnDismissListener(d -> answered.release())
                    .show();
        });
        answered.acquireUninterruptibly();
        return yes[0];
    }

    private static String gigabytes(long n) {
        return String.format("%.1f", Math.max(0.1, n / 1e9));
    }
}