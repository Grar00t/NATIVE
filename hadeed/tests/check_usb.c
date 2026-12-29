/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * check-usb IMAGE SLAVE: boots the desktop with PS/2 disabled and a USB
 * keyboard and mouse on an xHCI controller, types "a" and moves the mouse
 * through QMP, and requires the kernel to log both HID devices and a report
 * from each. Then it unplugs the mouse and plugs in another, which has to be
 * attached. QMP runs over the emulator's stdin and stdout (-qmp stdio), as in
 * desktop/check.cpp. The emulator is started without a network card. */
#define _POSIX_C_SOURCE 200809L
#include "yyjson.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define READY_MS 20000      /* boot to HADEED_DESKTOP_READY under TCG */
#define GREETING_MS 3000
#define COMMAND_MS 5000
#define REPORT_MS 5000      /* each HID report after the input is sent */
#define KEY_GAP_MS 200      /* between key down, key up and the motion */
#define PLUG_MS 1500        /* attach after a plug is seen */
#define POLL_STEP_MS 50
#define REAP_MS 5000
#define QMP_BUFFER (1U << 20)
#define LOG_LIMIT (1U << 20)

static pid_t child = -1;
static int qmp_in = -1, qmp_out = -1;
static char buffer[QMP_BUFFER + 1];
static size_t buffered;
static int next_id;
static char dir[] = "/tmp/hadeed-usb-XXXXXX";
static char debug_path[sizeof dir + 16], stderr_path[sizeof dir + 16];
static char log_text[LOG_LIMIT + 1];

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void sleep_ms(long ms)
{
    struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};
    while (nanosleep(&t, &t) != 0 && errno == EINTR) {}
}

static int fail(const char *format, ...)
{
    va_list args;
    fputs("check-usb: ", stderr);
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    fputc('\n', stderr);
    return 0;
}

/* The emulator has exited; reaps it. */
static int exited(void)
{
    int status;
    if (child <= 0) return 1;
    pid_t got = waitpid(child, &status, WNOHANG);
    if (got == child || (got < 0 && errno == ECHILD)) { child = -1; return 1; }
    return 0;
}

/* Waits for the emulator to exit, then kills it; it is always reaped. */
static void reap(void)
{
    const long long end = now_ms() + REAP_MS;
    while (child > 0 && !exited() && now_ms() < end) sleep_ms(POLL_STEP_MS);
    if (child > 0) {
        int status;
        kill(child, SIGKILL);
        while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
        child = -1;
    }
}

static const char *read_log(void)
{
    size_t n = 0;
    FILE *f = fopen(debug_path, "rb");
    if (f) { n = fread(log_text, 1, LOG_LIMIT, f); fclose(f); }
    log_text[n] = '\0';
    return log_text;
}

/* Polls the debug log for needle until the deadline; an emulator that exits
 * first fails the wait. */
static int wait_log(const char *needle, long ms)
{
    const long long end = now_ms() + ms;
    for (;;) {
        if (strstr(read_log(), needle)) return 1;
        if (exited()) return fail("emulator exited before %s", needle);
        if (now_ms() >= end) return fail("timed out waiting for %s", needle);
        sleep_ms(POLL_STEP_MS);
    }
}

static int ready(int fd, short event, long long end)
{
    for (;;) {
        const long long ms = end - now_ms();
        if (ms <= 0) return fail("QMP timeout");
        struct pollfd p = {fd, event, 0};
        const int n = poll(&p, 1, (int)ms);
        if (n < 0 && errno == EINTR) continue;
        if (n > 0 && (p.revents & event)) return 1;
        if (n > 0) return fail("QMP closed (emulator exited)");
        return fail("QMP timeout");
    }
}

/* One QMP message: a JSON object on one line. */
static yyjson_doc *read_message(long long end)
{
    for (;;) {
        char *nl = memchr(buffer, '\n', buffered);
        if (nl) {
            const size_t len = (size_t)(nl - buffer);
            yyjson_doc *doc = yyjson_read(buffer, len, 0);
            buffered -= len + 1;
            memmove(buffer, nl + 1, buffered);
            if (!doc && len == 0) continue;
            if (!doc || !yyjson_is_obj(yyjson_doc_get_root(doc))) {
                yyjson_doc_free(doc);
                fail("invalid QMP JSON");
                return NULL;
            }
            return doc;
        }
        if (buffered == QMP_BUFFER) { fail("QMP message exceeds 1 MiB"); return NULL; }
        if (!ready(qmp_out, POLLIN, end)) return NULL;
        const ssize_t got = read(qmp_out, buffer + buffered, QMP_BUFFER - buffered);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) { fail("QMP end of file (emulator exited)"); return NULL; }
        buffered += (size_t)got;
    }
}

/* Sends one command and waits for the reply with its id; an error reply,
 * end of file or timeout fails. Events in between are skipped. */
static int command(const char *name, const char *arguments)
{
    char request[1024];
    const int id = ++next_id;
    const int len = arguments
        ? snprintf(request, sizeof request, "{\"execute\":\"%s\",\"id\":%d,\"arguments\":%s}\n",
                   name, id, arguments)
        : snprintf(request, sizeof request, "{\"execute\":\"%s\",\"id\":%d}\n", name, id);
    if (len < 0 || (size_t)len >= sizeof request) return fail("QMP request too long: %s", name);
    const long long end = now_ms() + COMMAND_MS;
    for (int sent = 0; sent < len;) {
        if (!ready(qmp_in, POLLOUT, end)) return fail("QMP write: %s", name);
        const ssize_t n = write(qmp_in, request + sent, (size_t)(len - sent));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return fail("QMP write failed: %s", name);
        sent += (int)n;
    }
    for (;;) {
        yyjson_doc *doc = read_message(end);
        if (!doc) return fail("no QMP reply to %s", name);
        yyjson_val *root = yyjson_doc_get_root(doc);
        yyjson_val *field = yyjson_obj_get(root, "id");
        if (!yyjson_is_int(field) || yyjson_get_int(field) != id) { yyjson_doc_free(doc); continue; }
        const int ok = !yyjson_obj_get(root, "error") && yyjson_obj_get(root, "return");
        yyjson_doc_free(doc);
        return ok ? 1 : fail("QMP error reply to %s", name);
    }
}

static int start(const char *qemu, const char *image, const char *slave)
{
    char drive0[4096], drive1[4096], debugcon[sizeof debug_path + 8];
    if (snprintf(drive0, sizeof drive0, "file=%s,format=raw,if=ide,index=0,media=disk", image) >=
            (int)sizeof drive0 ||
        snprintf(drive1, sizeof drive1, "file=%s,format=raw,if=ide,index=1,media=disk", slave) >=
            (int)sizeof drive1)
        return fail("image path too long");
    snprintf(debugcon, sizeof debugcon, "file:%s", debug_path);
    char *const argv[] = {
        (char *)qemu, "-machine", "pc,accel=tcg,i8042=off", "-m", "64M", "-vga", "std",
        "-nic", "none", "-snapshot",
        "-drive", drive0,
        "-drive", drive1,
        "-device", "qemu-xhci,id=xhci",
        "-device", "usb-kbd,id=usbkbd,bus=xhci.0",
        "-device", "usb-mouse,id=usbmouse,bus=xhci.0",
        "-boot", "c", "-display", "none", "-serial", "none", "-monitor", "none",
        "-debugcon", debugcon, "-global", "isa-debugcon.iobase=0xe9", "-no-reboot",
        "-qmp", "stdio", NULL,
    };
    int in[2], out[2];
    if (pipe(in) != 0) return fail("QMP input pipe");
    if (pipe(out) != 0) { close(in[0]); close(in[1]); return fail("QMP output pipe"); }
    const int err = open(stderr_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    const int debug = open(debug_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (err < 0 || debug < 0) {
        int fds[] = {in[0], in[1], out[0], out[1], err, debug};
        for (unsigned i = 0; i < sizeof fds / sizeof fds[0]; ++i) if (fds[i] >= 0) close(fds[i]);
        return fail("cannot create logs in %s", dir);
    }
    close(debug);
    child = fork();
    if (child == 0) {
        if (dup2(in[0], 0) < 0 || dup2(out[1], 1) < 0 || dup2(err, 2) < 0) _exit(126);
        int fds[] = {in[0], in[1], out[0], out[1], err};
        for (unsigned i = 0; i < sizeof fds / sizeof fds[0]; ++i) if (fds[i] > 2) close(fds[i]);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(in[0]); close(out[1]); close(err);
    qmp_in = in[1]; qmp_out = out[0];
    if (child < 0) return fail("fork");
    yyjson_doc *greeting = read_message(now_ms() + GREETING_MS);
    const int ok = greeting && yyjson_obj_get(yyjson_doc_get_root(greeting), "QMP");
    yyjson_doc_free(greeting);
    return ok ? command("qmp_capabilities", NULL) : fail("missing QMP greeting");
}

static const char key_event[] =
    "{\"events\":[{\"type\":\"key\",\"data\":{\"down\":%s,"
    "\"key\":{\"type\":\"qcode\",\"data\":\"a\"}}}]}";
static const char motion_event[] =
    "{\"events\":[{\"type\":\"rel\",\"data\":{\"axis\":\"x\",\"value\":20}},"
    "{\"type\":\"rel\",\"data\":{\"axis\":\"y\",\"value\":5}}]}";

static int run(const char *qemu, const char *image, const char *slave)
{
    char args[256];
    if (!start(qemu, image, slave)) return 0;
    if (!wait_log("HADEED_DESKTOP_READY", READY_MS)) return 0;
    for (int down = 1; down >= 0; --down) {
        snprintf(args, sizeof args, key_event, down ? "true" : "false");
        if (!command("input-send-event", args)) return 0;
        sleep_ms(KEY_GAP_MS);
    }
    if (!command("input-send-event", motion_event)) return 0;
    if (!wait_log("XHCI_KBD_REPORT usage=0x04", REPORT_MS)) return 0;
    if (!wait_log("XHCI_MOUSE_REPORT", REPORT_MS)) return 0;
    const char *log = read_log();
    if (!strstr(log, "XHCI_HID keyboard")) return fail("no XHCI_HID keyboard line");
    if (!strstr(log, "XHCI_HID mouse")) return fail("no XHCI_HID mouse line");
    if (!command("device_del", "{\"id\":\"usbmouse\"}")) return 0;
    if (!wait_log("XHCI_UNPLUG", REPORT_MS)) return 0;
    if (!command("device_add", "{\"driver\":\"usb-mouse\",\"id\":\"second\",\"bus\":\"xhci.0\"}"))
        return 0;
    if (!wait_log("XHCI_PLUG", REPORT_MS)) return 0;
    sleep_ms(PLUG_MS);
    const char *first = strstr(read_log(), "XHCI_HID mouse");
    if (!first || !strstr(first + 1, "XHCI_HID mouse")) return fail("the second mouse was not attached");
    return command("quit", NULL);
}

static void print_xhci_lines(void)
{
    const char *line = read_log();
    while (*line) {
        const char *end = strchr(line, '\n');
        const size_t len = end ? (size_t)(end - line) : strlen(line);
        if (strncmp(line, "XHCI_", 5) == 0) printf("%.*s\n", (int)len, line);
        line += len + (end ? 1 : 0);
    }
}

int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "usage: check-usb IMAGE SLAVE\n"); return 2; }
    signal(SIGPIPE, SIG_IGN);
    if (!mkdtemp(dir)) { perror("check-usb: mkdtemp"); return 1; }
    snprintf(debug_path, sizeof debug_path, "%s/debug.log", dir);
    snprintf(stderr_path, sizeof stderr_path, "%s/qemu.log", dir);
    const char *qemu = getenv("QEMU");
    const int ok = run(qemu && *qemu ? qemu : "qemu-system-x86_64", argv[1], argv[2]);
    if (qmp_in >= 0) close(qmp_in);
    reap();
    if (qmp_out >= 0) close(qmp_out);
    print_xhci_lines();
    if (ok) {
        unlink(debug_path); unlink(stderr_path); rmdir(dir);
        puts("USB_INPUT_CHECK=PASS");
        return 0;
    }
    printf("USB_INPUT_CHECK=FAIL logs: %s (debug.log, qemu.log)\n", dir);
    return 1;
}
