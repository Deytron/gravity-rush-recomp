/* media_all.c — runtime/media: audio out, audio/video decoders, MP4 demux, JPEG, fonts, screenshot.
 * Unity build of the *.inc.c files; exports rt_exports_media[] (merged by the core dispatcher). */
#include "media_common.h"
#include "vfs.inc.c"
#include "audio_out.inc.c"
#include "audiodec.inc.c"
#include "mp4.inc.c"
#include "videodec.inc.c"
#include "misc.inc.c"
#include "pvf.inc.c"

const RtExport rt_exports_media[] = {
    AUDIO_OUT_EXPORTS
    AUDIODEC_EXPORTS
    MP4_EXPORTS
    VIDEODEC_EXPORTS
    MISC_EXPORTS
    PVF_EXPORTS
    { 0, 0, 0 }
};
