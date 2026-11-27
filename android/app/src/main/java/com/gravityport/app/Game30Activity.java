package com.gravityport.app;

/** Stock 30 fps build of the game (libgravityport.so). */
public class Game30Activity extends MainActivity {
    static {
        System.loadLibrary("gravityport");
    }
}
