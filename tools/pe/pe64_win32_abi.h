#ifndef PE64_WIN32_ABI_H
#define PE64_WIN32_ABI_H

#include "pe64_arena.h"

/* قياسات MS x64 ABI لـ TEB / PEB المصغرة */
typedef struct {
    uint64_t self_linear_addr;   /* GS:[0x30] -> مؤشر TEB نفسه */
    uint64_t peb_linear_addr;    /* GS:[0x60] -> مؤشر PEB */
    uint32_t last_error;         /* GS:[0x68] -> GetLastError */
} pe64_runtime_env_t;

/* بناء بيئة التنفيذ (TEB/PEB) وربط دوال kernel32 النصية تلقائياً */
pe64_status_t pe64_prepare_console_runtime(
    pe64_image_t *img,
    pe64_arena_t *arena,
    pe64_runtime_env_t *out_env
);

/* تفعيل صلاحيات التنفيذ وتشغيل نقطة الدخول مع تمرير TEB عبر سجل GS */
int pe64_execute_entrypoint(const pe64_image_t *img, const pe64_runtime_env_t *env);

#endif /* PE64_WIN32_ABI_H */
