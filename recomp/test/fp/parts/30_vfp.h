/* ---------------- VFP glue ---------------- */
#define FPZ(c) (((c)->fpscr >> 24) & 1u)     /* FPSCR.FZ */
#define FPD(c) (((c)->fpscr >> 25) & 1u)     /* FPSCR.DN */
G_INLINE void fp_set_flags(GuestCtx *c, uint32_t nzcv) { c->fpscr = (c->fpscr & 0x0fffffffu) | (nzcv << 28); }
