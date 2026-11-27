package com.gravityport.app;

/** 60 fps patched build of the game (libgravityport60.so). */
public class Game60Activity extends MainActivity {
    static {
        System.loadLibrary("gravityport60");
    }
}
