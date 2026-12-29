/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_TLS_H
#define HADEED_KERNEL_TLS_H

/*
 * Freestanding TLS 1.2 client over kernel/tcp.c backed by MIT BearSSL.
 * Provides real HTTPS GET for winhttp.dll (WINHTTP_FLAG_SECURE / port 443)
 * and the desktop terminal without dynamic memory allocation.
 */

#include <stddef.h>
#include <stdint.h>

#include "tcp.h"

/* Performs a real TLS 1.2 handshake (ECDHE-RSA/ECDSA + AES-GCM/ChaCha20-Poly1305)
 * with ip:port (SNI = host), sends an HTTP/1.0 GET for path, and writes the
 * decrypted response body into body[0..body_cap). Returns 0 on success, negative
 * on TCP/TLS/HTTP failure. */
int tls_https_get(tcp_stack_t *tcp,
                  void (*poll_fn)(void),
                  uint32_t (*clock_ms)(void),
                  uint32_t ip,
                  uint16_t port,
                  const char *host,
                  const char *path,
                  uint8_t *body,
                  size_t body_cap,
                  size_t *out_len,
                  uint32_t *out_status);

#endif /* HADEED_KERNEL_TLS_H */
