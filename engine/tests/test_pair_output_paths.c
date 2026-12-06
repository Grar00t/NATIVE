/* Regression: niyah_pair_check_output_paths() is the gate niyah_pair_save()
 * re-runs before publishing. Any reserved output that already exists (a
 * second writer or a stale sidecar from a killed attempt) must be refused;
 * this refusal surfaces as error_stage=pair_publication when it happens
 * after the CLI preflight. */
#define _POSIX_C_SOURCE 200809L
#include "niyah_pair_internal.h"
#include "niyah_publish_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;

#define EXPECT(cond, what) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s\n", what); ++failures; } \
} while (0)

static void touch(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f || fputs("x", f) == EOF || fclose(f) != 0) {
        fprintf(stderr, "cannot create %s\n", path);
        exit(2);
    }
}

int main(void)
{
    char dir[] = "/tmp/niyah-pair-paths-XXXXXX";
    char ckpt[256], cur[256], sidecar[320];
    static const char *const reserved[] = {"", ".pending", ".complete"};
    size_t i;

    if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
    snprintf(ckpt, sizeof ckpt, "%s/stage.ckpt", dir);
    snprintf(cur, sizeof cur, "%s/stage.cur", dir);

    EXPECT(niyah_pair_check_output_paths(ckpt, cur) == NIYAH_OK, "fresh outputs accepted");
    EXPECT(niyah_pair_check_output_paths(ckpt, ckpt) == NIYAH_ERR_INVALID_ARGUMENT, "checkpoint aliasing cursor refused");
    snprintf(sidecar, sizeof sidecar, "%s.pending", ckpt);
    EXPECT(niyah_pair_check_output_paths(ckpt, sidecar) == NIYAH_ERR_INVALID_ARGUMENT, "cursor aliasing .pending refused");
    EXPECT(niyah_pair_check_output_paths(NULL, cur) == NIYAH_ERR_INVALID_ARGUMENT, "NULL checkpoint refused");
    EXPECT(niyah_pair_check_output_paths(ckpt, NULL) == NIYAH_ERR_INVALID_ARGUMENT, "NULL cursor refused");

    for (i = 0; i < sizeof reserved / sizeof reserved[0]; ++i) {
        snprintf(sidecar, sizeof sidecar, "%s%s", ckpt, reserved[i]);
        touch(sidecar);
        EXPECT(niyah_pair_check_output_paths(ckpt, cur) == NIYAH_ERR_INVALID_ARGUMENT, sidecar);
        unlink(sidecar);
    }
    touch(cur);
    EXPECT(niyah_pair_check_output_paths(ckpt, cur) == NIYAH_ERR_INVALID_ARGUMENT, "existing cursor refused");
    unlink(cur);

    snprintf(sidecar, sizeof sidecar, "%s/missing-dir/stage.ckpt", dir);
    EXPECT(niyah_pair_check_output_paths(sidecar, cur) == NIYAH_ERR_INVALID_ARGUMENT, "missing parent refused");

    EXPECT(niyah_pair_check_output_paths(ckpt, cur) == NIYAH_OK, "clean again after removal");
    rmdir(dir);
    if (failures == 0) puts("NIYAH_PAIR_OUTPUT_PATHS=PASS");
    return failures == 0 ? 0 : 1;
}
