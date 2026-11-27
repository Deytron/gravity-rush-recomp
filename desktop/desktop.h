#ifndef DESKTOP_H
#define DESKTOP_H
typedef struct DesktopConfig { const char *app_root, *data_root, *meta_dir; int scale; } DesktopConfig;
int  desktop_init(const DesktopConfig *cfg);
void desktop_shutdown(void);
#endif
