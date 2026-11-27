#ifndef GR_VULKAN_H
#define GR_VULKAN_H

#include <android/native_window.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize VkInstance (Vulkan 1.1+). Returns 0 on success. */
int gr_vulkan_init_instance(void);

/* Bind ANativeWindow (creates surface, device on first bind, and swapchain).
 * Pass NULL to destroy surface & swapchain while keeping device alive (APP_CMD_TERM_WINDOW). */
int gr_vulkan_set_window(ANativeWindow *window);

/* Mark swapchain out-of-date after window resize / config change. */
void gr_vulkan_on_resize(int width, int height);

/* Render one frame (animated clear color + triangle, FIFO present).
 * Returns 0 on success, <0 on fatal error. */
int gr_vulkan_render_frame(float time_sec, uint64_t *out_frame_count);

/* True when surface + swapchain are ready for rendering. */
int gr_vulkan_is_ready(void);

/* Current swapchain dimensions and surface generation counter. */
void gr_vulkan_get_extent(int *out_w, int *out_h);
int gr_vulkan_surface_generation(void);

/* Shutdown all Vulkan resources cleanly. */
void gr_vulkan_shutdown(void);

/* Platform Vulkan hooks exposed via platform.h */
const char *const *gr_vulkan_instance_extensions(uint32_t *count);
int gr_vulkan_create_surface_for_instance(void *instance, uint64_t *out_surface);
void *gr_vulkan_get_instance_proc_addr(void);

#ifdef __cplusplus
}
#endif

#endif /* GR_VULKAN_H */
