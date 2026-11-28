/* Positive control for tests/check-dalw-offline.sh.
 * The parent tries TCP port 80 on 192.0.2.1 and a forked child tries
 * 2001:db8::1, both documentation-only addresses (RFC 5737, RFC 3849).
 * Each socket is non-blocking, so a routed network reports EINPROGRESS
 * at once instead of waiting for a timeout. */
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static const char *name(int error)
{
    switch (error) {
    case ENETUNREACH: return "ENETUNREACH";
    case EHOSTUNREACH: return "EHOSTUNREACH";
    case EAFNOSUPPORT: return "EAFNOSUPPORT";
    case EADDRNOTAVAIL: return "EADDRNOTAVAIL";
    case EINPROGRESS: return "EINPROGRESS";
    case EACCES: return "EACCES";
    case EPERM: return "EPERM";
    default: return "OTHER";
    }
}

/* Returns 0 when no connection was established or started. */
static int attempt(int family, const char *address)
{
    struct sockaddr_in v4;
    struct sockaddr_in6 v6;
    struct sockaddr *target;
    socklen_t size;
    const char *label = family == AF_INET ? "ipv4" : "ipv6";
    memset(&v4, 0, sizeof v4);
    memset(&v6, 0, sizeof v6);
    if (family == AF_INET) {
        v4.sin_family = AF_INET;
        v4.sin_port = htons(80);
        if (inet_pton(AF_INET, address, &v4.sin_addr) != 1) return 1;
        target = (struct sockaddr *)&v4;
        size = sizeof v4;
    } else {
        v6.sin6_family = AF_INET6;
        v6.sin6_port = htons(80);
        if (inet_pton(AF_INET6, address, &v6.sin6_addr) != 1) return 1;
        target = (struct sockaddr *)&v6;
        size = sizeof v6;
    }
    int fd = socket(family, SOCK_STREAM, 0);
    if (fd < 0) {
        printf("%s %s step=socket errno=%s\n", label, address, name(errno));
        return 0;
    }
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fd);
        return 1;
    }
    int rc = connect(fd, target, size), error = errno;
    close(fd);
    if (rc == 0) {
        printf("%s %s step=connect result=connected\n", label, address);
        return 1;
    }
    printf("%s %s step=connect errno=%s\n", label, address, name(error));
    return error == EINPROGRESS;
}

int main(void)
{
    int failed = attempt(AF_INET, "192.0.2.1");
    if (fflush(stdout) != 0) return 1;
    pid_t child = fork();
    if (child < 0) return 1;
    if (child == 0) {
        int reached = attempt(AF_INET6, "2001:db8::1");
        _exit(fflush(stdout) != 0 || reached);
    }
    int status;
    if (waitpid(child, &status, 0) != child || !WIFEXITED(status)) return 1;
    return failed || WEXITSTATUS(status);
}
