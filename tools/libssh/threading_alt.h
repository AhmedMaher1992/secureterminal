/* Mutex type for MBEDTLS_THREADING_ALT, used when building libssh against mbedTLS on Windows.
 *
 * libssh's mbedTLS backend refuses to initialize (ssh_init() fails, so ssh.dll cannot even be
 * loaded) unless mbedTLS delegates locking to libssh through mbedtls_threading_set_alt().
 * libssh's callbacks take a `void **` slot and store an opaque handle in it, so the first member
 * of the mutex type must be pointer-sized. Do NOT use mbedTLS's "dummy types" header here: its
 * 4-byte int would be overwritten by libssh. */
#ifndef ST_THREADING_ALT_H
#define ST_THREADING_ALT_H

typedef struct mbedtls_threading_mutex_t {
    void *mutex;
} mbedtls_threading_mutex_t;

#endif
