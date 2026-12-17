package org.tw2005;

import android.os.Bundle;
import android.view.WindowManager;

import org.libsdl.app.SDLActivity;

/* The game. SDL3 is linked statically into libmain.so (the repo-root CMake build), so
 * only that one library is loaded. */
public class GameActivity extends SDLActivity {
    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        // The guest boots for a while before SDL's window (which would keep
        // the screen on) exists; a sleeping screen gets the app frozen.
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    }

    @Override
    protected String[] getLibraries() {
        return new String[] { "main" };
    }
}
