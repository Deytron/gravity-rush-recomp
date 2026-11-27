# Platform needs of runtime/input and runtime/media (all already declared in runtime/platform.h)

- plat_get_input(): called every ctrl/touch/motion read AND by a 250 Hz motion thread after sceMotionStartSampling.
  Must be cheap and thread-safe (return the latest snapshot).
  Contract used by runtime/input (differs from the desktop dummy values):
  * gyro  = rad/s, right-handed screen axes (x right, y up, z towards viewer).
  * accel = specific force in g in the same axes; device flat face-up = (0,0,+1) (Android TYPE_ACCELEROMETER / 9.80665 after
    remap). input.c converts to the Vita convention (negated, flat = z -1). Desktop dummy (0,-1,0) should become (0,0,1)
    (or set env GR_ACCEL_SIGN=-1 ... only needed if a platform supplies the opposite sign).
  * Android: use inp_android_to_screen() from runtime/input/input.h (natural-frame sensors + Surface rotation).
  * Touch: PlatTouch ids must stay stable while a finger is down; taps shorter than a frame must be queued by the platform
    (swipes for dodge are read via sceTouchPeek once per frame).
  * has_motion=0 -> motion reports a device lying flat, no rotation.
- plat_audio_open(48000, 2, cb, user): called once at the first sceAudioOutOpenPort. If it fails a silent real-time drain is used.
- Core services used: rt_log, rt_time_us, io_translate, io_app_root (core/io.c), psarc_* (core/psarc.c).
- Env knobs: GR_REAR_REGIONS="x0,y0,x1,y1;..." (normalised screen rects acting as rear touch), GR_GYRO_SENS, GR_GYRO_INVERT,
  GR_ACCEL_SIGN, GR_GYRO_UNIT, GR_MOTION_QUAT_MODE, GR_VDEC_NV21, GR_PSARC. Setters in runtime/input/input.h for the Android UI.
