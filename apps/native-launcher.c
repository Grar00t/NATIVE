#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

typedef struct {
    const char *name;
    const char *bins[4];
    const char *pre[3];
    const char *env_key;
    const char *env_rel;
    int libreoffice_profile;
} App;

/* Browser: epiphany deb only. Snap firefox/chromium stubs are not runnable
   targets and are deliberately excluded. */
static const App APPS[] = {
    {"writer",  {"soffice", "libreoffice", NULL, NULL},
     {"--writer", NULL, NULL}, NULL, NULL, 1},
    {"calc",    {"soffice", "libreoffice", NULL, NULL},
     {"--calc", NULL, NULL}, NULL, NULL, 1},
    {"blend",   {"blender", NULL, NULL, NULL},
     {NULL, NULL, NULL}, "BLENDER_USER_CONFIG", ".native/blender", 0},
    {"office",  {"onlyoffice-desktopeditors", "desktopeditors", NULL, NULL},
     {NULL, NULL, NULL}, NULL, NULL, 0},
    {"browser", {"epiphany-browser", "epiphany", NULL, NULL},
     {NULL, NULL, NULL}, NULL, NULL, 0},
};

static const size_t APP_COUNT = sizeof(APPS) / sizeof(APPS[0]);

static const char *home_dir(void)
{
    const char *home = getenv("HOME");
    if (home && home[0] != '\0') return home;
    struct passwd *pw = getpwuid(getuid());
    return pw ? pw->pw_dir : NULL;
}

static int join_path(char *out, size_t out_size, const char *a, const char *b)
{
    int written = snprintf(out, out_size, "%s/%s", a, b);
    return (written >= 0 && (size_t)written < out_size) ? 0 : -1;
}

static int home_rel(char *out, size_t out_size, const char *rel)
{
    const char *home = home_dir();
    if (!home) return -1;
    return join_path(out, out_size, home, rel);
}

static int find_bin(const App *app, char *out, size_t out_size)
{
    static const char *fallback_dirs[] = {
        "/usr/bin", "/snap/bin", "/usr/local/bin", NULL
    };

    for (size_t i = 0; app->bins[i]; i++) {
        const char *bin = app->bins[i];

        if (strchr(bin, '/')) {
            if (access(bin, X_OK) == 0 &&
                snprintf(out, out_size, "%s", bin) >= 0 &&
                strlen(bin) < out_size)
                return 0;
            continue;
        }

        const char *path = getenv("PATH");
        if (path) {
            const char *p = path;
            for (;;) {
                const char *colon = strchr(p, ':');
                size_t len = colon ? (size_t)(colon - p) : strlen(p);
                if (len > 0 && len < PATH_MAX) {
                    char dir[PATH_MAX];
                    memcpy(dir, p, len);
                    dir[len] = '\0';
                    if (join_path(out, out_size, dir, bin) == 0 &&
                        access(out, X_OK) == 0)
                        return 0;
                }
                if (!colon) break;
                p = colon + 1;
            }
        }

        for (size_t d = 0; fallback_dirs[d]; d++) {
            if (join_path(out, out_size, fallback_dirs[d], bin) == 0 &&
                access(out, X_OK) == 0)
                return 0;
        }
    }
    return -1;
}

static int ensure_dir(const char *path)
{
    char tmp[PATH_MAX];
    if (strlen(path) >= sizeof(tmp)) return -1;
    strcpy(tmp, path);

    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0700) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0700) != 0 && errno != EEXIST) return -1;

    struct stat st;
    return (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) ? 0 : -1;
}

static int check_all(void)
{
    for (size_t i = 0; i < APP_COUNT; i++) {
        char exe[PATH_MAX];
        if (find_bin(&APPS[i], exe, sizeof(exe)) == 0)
            printf("%-8s %s\n", APPS[i].name, exe);
        else
            printf("%-8s MISSING\n", APPS[i].name);
    }
    return 0;
}

int main(int argc, char **args)
{
    if (argc == 1 || (argc == 2 && strcmp(args[1], "--check") == 0))
        return check_all();

    const App *app = NULL;
    for (size_t i = 0; i < APP_COUNT; i++) {
        if (strcmp(args[1], APPS[i].name) == 0) {
            app = &APPS[i];
            break;
        }
    }
    if (!app) {
        fprintf(stderr, "unknown app: %s\n", args[1]);
        return 2;
    }

    char exe[PATH_MAX];
    if (find_bin(app, exe, sizeof(exe)) != 0) {
        fprintf(stderr, "%s: MISSING\n", app->name);
        return 1;
    }

    char profile_arg[PATH_MAX + 64];
    profile_arg[0] = '\0';
    if (app->libreoffice_profile) {
        char native_dir[PATH_MAX];
        char profile[PATH_MAX];
        if (home_rel(native_dir, sizeof(native_dir), ".native") != 0 ||
            ensure_dir(native_dir) != 0 ||
            home_rel(profile, sizeof(profile),
                     ".native/libreoffice-profile") != 0) {
            fprintf(stderr, "%s: cannot prepare profile dir\n", app->name);
            return 1;
        }
        int written = snprintf(profile_arg, sizeof(profile_arg),
                               "-env:UserInstallation=file://%s", profile);
        if (written < 0 || (size_t)written >= sizeof(profile_arg))
            return 1;
    }

    char env_val[PATH_MAX];
    env_val[0] = '\0';
    if (app->env_key) {
        if (home_rel(env_val, sizeof(env_val), app->env_rel) != 0 ||
            ensure_dir(env_val) != 0) {
            fprintf(stderr, "%s: cannot prepare %s\n",
                    app->name, app->env_key);
            return 1;
        }
    }

    char **argv = calloc((size_t)argc + 8, sizeof(*argv));
    if (!argv) return 1;

    int ai = 0;
    argv[ai++] = exe;
    for (size_t i = 0; app->pre[i]; i++)
        argv[ai++] = (char *)app->pre[i];
    if (profile_arg[0] != '\0')
        argv[ai++] = profile_arg;
    for (int i = 2; i < argc; i++)
        argv[ai++] = args[i];
    argv[ai] = NULL;

    printf("NATIVE ->");
    for (int i = 0; i < ai; i++)
        printf(" %s", argv[i]);
    printf("\n");
    fflush(stdout);

    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        free(argv);
        return 1;
    }
    if (pid == 0) {
        if (app->env_key && setenv(app->env_key, env_val, 1) != 0)
            _exit(127);
        execv(exe, argv);
        fprintf(stderr, "exec %s: %s\n", exe, strerror(errno));
        _exit(127);
    }

    free(argv);

    int status = 0;
    pid_t waited;
    do {
        waited = waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);

    if (waited < 0) {
        perror("waitpid");
        return 1;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}
