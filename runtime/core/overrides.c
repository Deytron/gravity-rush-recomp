/* overrides.c — runtime-core workarounds merged AFTER all subsystem tables (they win).
 * Each entry documents a subsystem bug reported in that subsystem's status file; remove once fixed there. */
#include "rt.h"

/* GXM issue #1 (meta/gxm_status.md "Issues from boot"): this game's SDK uses the 2-argument
 * sceGxmGetRenderTargetMemSizes(params, *hostMemSize); r2 is stale (e.g. 1) -> writing a
 * driverMemSize through it crashed. */
static void ov_GetRenderTargetMemSizes(GuestCtx *c) { if (ARG(1)) W32(c, ARG(1), 0x400); RET(0); }

static void ov_chain_framedump(GuestCtx *c);
static void ov_chain_surfinit(GuestCtx *c);
static void ov_chain_begin(GuestCtx *c);
static void ov_chain_draw(GuestCtx *c);
const RtExport rt_exports_core_overrides[] = {
    E(sceGxmGetRenderTargetMemSizes, ov_GetRenderTargetMemSizes),
    E(sceDisplaySetFrameBuf, ov_chain_framedump),   /* framedump.cpp (debug frame dumps / stats) */
    E(sceGxmColorSurfaceInit, ov_chain_surfinit),
    E(sceGxmBeginScene, ov_chain_begin),
    E(sceGxmDraw, ov_chain_draw),
    { 0, 0, 0 }
};

extern const RtExport rt_exports_core_framedump[];
static void ov_chain_framedump(GuestCtx *c) { rt_exports_core_framedump[0].fn(c); }
static void ov_chain_surfinit(GuestCtx *c) { rt_exports_core_framedump[1].fn(c); }
static void ov_chain_begin(GuestCtx *c) { rt_exports_core_framedump[2].fn(c); }
static void ov_chain_draw(GuestCtx *c) { rt_exports_core_framedump[3].fn(c); }
