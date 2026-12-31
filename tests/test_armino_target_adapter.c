/* SPDX-License-Identifier: Apache-2.0 */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1
#endif
#define _POSIX_C_SOURCE 200809L

#include "bk_audio_session.h"
#include "bk_board.h"
#include "bk_core_event.h"
#include "bk_ota.h"
#include "bk_plugin_agora.h"
#include "bk_port_cache.h"
#include "bk_port_mem.h"
#include "bk_port_os.h"
#include "bk_protocol_xiaozhi.h"
#include "bk_robot_product.h"
#include "bk_ws_transport.h"
#include "esp_timer.h"
#include "nvs_flash.h"

#include <components/system.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <modules/opus.h>
#include <os/mem.h>
#include <os/os.h>

#include <arpa/inet.h>
#include <errno.h>
#include "host_check.h"
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* --- Armino SDK stub implementations for target adapter verification --- */

static uint32_t g_mock_verify_result = 0U;
static char g_last_sni_hostname[128] = {0};
static int g_last_authmode = 0;
static int g_opus_encode_calls = 0;
static int g_opus_decode_calls = 0;
static int g_sram_malloc_calls = 0;
static int g_psram_cache_malloc_calls = 0;
static int g_dcache_clean_calls = 0;
static int g_dcache_invd_calls = 0;
static volatile uint32_t g_sim_time_override_active = 0U;
static volatile uint32_t g_sim_time_ms = 0U;

void *os_malloc(size_t size)       { return malloc(size); }
void *os_zalloc(size_t size)       { return calloc(1, size); }
void *os_sram_malloc(size_t size)  { g_sram_malloc_calls++; return malloc(size); }
void *psram_malloc(size_t size)    { return malloc(size); }
void *psram_cache_malloc(size_t s) { g_psram_cache_malloc_calls++; return malloc(s); }
void os_free(void *ptr)            { free(ptr); }

bool bk_dcache_addr_is_cacheable(const void *addr, size_t len) { return addr != NULL && len > 0U; }
void bk_dcache_clean_for_producer(void *addr, size_t size)
{
    (void)addr;
    (void)size;
    g_dcache_clean_calls++;
}
void bk_dcache_invalidate_for_consumer(void *addr, size_t size)
{
    (void)addr;
    (void)size;
    g_dcache_invd_calls++;
}

int bk_rand(void)
{
    static uint32_t s = 0xA5A55A5AU;
    s = s * 1664525U + 1013904223U;
    return (int)s;
}

int bk_fill_rand(void *buf, size_t len)
{
    if (buf == NULL || len == 0U) {
        return -1;
    }
    uint8_t *out = (uint8_t *)buf;
    for (size_t i = 0U; i < len; ++i) {
        out[i] = (uint8_t)bk_rand();
    }
    return 0;
}

bk_err_t rtos_init_mutex(beken_mutex_t *mutex)
{
    pthread_mutex_t *m = (pthread_mutex_t *)calloc(1, sizeof(*m));
    pthread_mutex_init(m, NULL);
    *mutex = m;
    return BK_OK;
}

bk_err_t rtos_init_recursive_mutex(beken_mutex_t *mutex)
{
    pthread_mutex_t *m = (pthread_mutex_t *)calloc(1, sizeof(*m));
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(m, &attr);
    pthread_mutexattr_destroy(&attr);
    *mutex = m;
    return BK_OK;
}

bk_err_t rtos_lock_mutex_timeout(beken_mutex_t *mutex, uint32_t timeout_ms)
{
    /* Match the SDK contract: this primitive times out. rtos_lock_recursive_mutex does not. */
    if (timeout_ms == BEKEN_NEVER_TIMEOUT) {
        return pthread_mutex_lock((pthread_mutex_t *)*mutex) == 0 ? BK_OK : BK_ERR_TIMEOUT;
    }
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        return BK_ERR_TIMEOUT;
    }
    uint64_t deadline_ms = (uint64_t)now.tv_sec * 1000U +
                           (uint64_t)(now.tv_nsec / 1000000L) +
                           (uint64_t)timeout_ms;
    for (;;) {
        int rc = pthread_mutex_trylock((pthread_mutex_t *)*mutex);
        if (rc == 0) {
            return BK_OK;
        }
        if (rc != EBUSY) {
            return BK_ERR_TIMEOUT;
        }
        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
            return BK_ERR_TIMEOUT;
        }
        uint64_t cur_ms = (uint64_t)now.tv_sec * 1000U + (uint64_t)(now.tv_nsec / 1000000L);
        if (cur_ms >= deadline_ms) {
            return BK_ERR_TIMEOUT;
        }
        struct timespec step = { .tv_sec = 0, .tv_nsec = 1000000L };
        nanosleep(&step, NULL);
    }
}

bk_err_t rtos_lock_recursive_mutex(beken_mutex_t *mutex)
{
    return pthread_mutex_lock((pthread_mutex_t *)*mutex) == 0 ? BK_OK : BK_ERR_TIMEOUT;
}

bk_err_t rtos_unlock_mutex(beken_mutex_t *mutex)
{
    return pthread_mutex_unlock((pthread_mutex_t *)*mutex) == 0 ? BK_OK : BK_ERR_INVALID_STATE;
}

bk_err_t rtos_unlock_recursive_mutex(beken_mutex_t *mutex)
{
    return pthread_mutex_unlock((pthread_mutex_t *)*mutex) == 0 ? BK_OK : BK_ERR_INVALID_STATE;
}

bk_err_t rtos_deinit_mutex(beken_mutex_t *mutex)
{
    pthread_mutex_destroy((pthread_mutex_t *)*mutex);
    free(*mutex);
    return BK_OK;
}

bk_err_t rtos_deinit_recursive_mutex(beken_mutex_t *mutex)
{
    return rtos_deinit_mutex(mutex);
}

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    int count;
    int max_count;
} stub_sem_t;

bk_err_t rtos_init_semaphore(beken_semaphore_t *semaphore, int max_count)
{
    if (semaphore == NULL || max_count <= 0) {
        return BK_ERR_INVALID_ARG;
    }
    stub_sem_t *s = (stub_sem_t *)calloc(1, sizeof(*s));
    if (s == NULL) {
        return BK_ERR_NO_MEM;
    }
    pthread_mutex_init(&s->lock, NULL);
    pthread_condattr_t cattr;
    pthread_condattr_init(&cattr);
#if !defined(__APPLE__) && defined(CLOCK_MONOTONIC)
    (void)pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
#endif
    pthread_cond_init(&s->cond, &cattr);
    pthread_condattr_destroy(&cattr);
    s->count = 0;
    s->max_count = max_count;
    *semaphore = s;
    return BK_OK;
}

bk_err_t rtos_set_semaphore(beken_semaphore_t *semaphore)
{
    if (semaphore == NULL || *semaphore == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    stub_sem_t *s = (stub_sem_t *)(*semaphore);
    pthread_mutex_lock(&s->lock);
    if (s->count < s->max_count) {
        s->count++;
        pthread_cond_signal(&s->cond);
    }
    pthread_mutex_unlock(&s->lock);
    return BK_OK;
}

bk_err_t rtos_get_semaphore(beken_semaphore_t *semaphore, uint32_t timeout_ms)
{
    if (semaphore == NULL || *semaphore == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    stub_sem_t *s = (stub_sem_t *)(*semaphore);
    pthread_mutex_lock(&s->lock);
    if (s->count > 0) {
        s->count--;
        pthread_mutex_unlock(&s->lock);
        return BK_OK;
    }
    if (timeout_ms == 0U) {
        pthread_mutex_unlock(&s->lock);
        return BK_ERR_TIMEOUT;
    }
    if (timeout_ms == BEKEN_NEVER_TIMEOUT) {
        while (s->count == 0) {
            pthread_cond_wait(&s->cond, &s->lock);
        }
        s->count--;
        pthread_mutex_unlock(&s->lock);
        return BK_OK;
    }

    struct timespec ts;
#if !defined(__APPLE__) && defined(CLOCK_MONOTONIC)
    clock_gettime(CLOCK_MONOTONIC, &ts);
#else
    clock_gettime(CLOCK_REALTIME, &ts);
#endif
    uint64_t add_sec = (uint64_t)(timeout_ms / 1000U);
    uint64_t add_nsec = (uint64_t)(timeout_ms % 1000U) * 1000000ULL;
    uint64_t total_nsec = (uint64_t)ts.tv_nsec + add_nsec;
    ts.tv_sec += (time_t)(add_sec + (total_nsec / 1000000000ULL));
    ts.tv_nsec = (long)(total_nsec % 1000000000ULL);
    while (s->count == 0) {
        int rc = pthread_cond_timedwait(&s->cond, &s->lock, &ts);
        if (rc == ETIMEDOUT) {
            break;
        }
    }
    if (s->count > 0) {
        s->count--;
        pthread_mutex_unlock(&s->lock);
        return BK_OK;
    }
    pthread_mutex_unlock(&s->lock);
    return BK_ERR_TIMEOUT;
}

bk_err_t rtos_deinit_semaphore(beken_semaphore_t *semaphore)
{
    if (semaphore == NULL || *semaphore == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    stub_sem_t *s = (stub_sem_t *)(*semaphore);
    pthread_cond_destroy(&s->cond);
    pthread_mutex_destroy(&s->lock);
    free(s);
    *semaphore = NULL;
    return BK_OK;
}

typedef struct {
    beken_thread_function_t fn;
    beken_thread_arg_t arg;
} stub_thread_start_t;

static void *stub_thread_trampoline(void *ctx)
{
    stub_thread_start_t *st = (stub_thread_start_t *)ctx;
    beken_thread_function_t fn = st->fn;
    beken_thread_arg_t arg = st->arg;
    free(st);
    fn(arg);
    return NULL;
}

bk_err_t rtos_create_thread(beken_thread_t *thread,
                            uint8_t priority,
                            const char *name,
                            beken_thread_function_t function,
                            uint32_t stack_size,
                            beken_thread_arg_t arg)
{
    (void)priority;
    (void)name;
    (void)stack_size;
    if (function == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    stub_thread_start_t *st = (stub_thread_start_t *)calloc(1, sizeof(*st));
    if (st == NULL) {
        return BK_ERR_NO_MEM;
    }
    st->fn = function;
    st->arg = arg;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t tid;
    int rc = pthread_create(&tid, &attr, stub_thread_trampoline, st);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        free(st);
        return BK_ERR_NO_MEM;
    }
    if (thread != NULL) {
        *thread = (beken_thread_t)(uintptr_t)tid;
    }
    return BK_OK;
}

bk_err_t rtos_delete_thread(beken_thread_t *thread)
{
    (void)thread;
    return BK_OK;
}

uint32_t rtos_get_time(void)
{
    if (__atomic_load_n(&g_sim_time_override_active, __ATOMIC_ACQUIRE) != 0U) {
        return __atomic_load_n(&g_sim_time_ms, __ATOMIC_ACQUIRE);
    }
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000U + ts.tv_nsec / 1000000U);
}

bk_err_t rtos_delay_milliseconds(uint32_t num_ms)
{
    struct timespec ts;
    ts.tv_sec = (time_t)(num_ms / 1000U);
    ts.tv_nsec = (long)((num_ms % 1000U) * 1000000L);
    nanosleep(&ts, NULL);
    return BK_OK;
}

/* --- mbedTLS stub implementations --- */

int mbedtls_net_send(void *ctx, const unsigned char *buf, size_t len)
{
    mbedtls_net_context *net = (mbedtls_net_context *)ctx;
    return (int)send(net->fd, buf, len, 0);
}

int mbedtls_net_recv(void *ctx, unsigned char *buf, size_t len)
{
    mbedtls_net_context *net = (mbedtls_net_context *)ctx;
    return (int)recv(net->fd, buf, len, 0);
}

void mbedtls_x509_crt_init(mbedtls_x509_crt *crt) { memset(crt, 0, sizeof(*crt)); }
void mbedtls_x509_crt_free(mbedtls_x509_crt *crt) { memset(crt, 0, sizeof(*crt)); }

int mbedtls_x509_crt_parse(mbedtls_x509_crt *chain, const unsigned char *buf, size_t buflen)
{
    if (chain == NULL || buf == NULL || buflen < 16U ||
        strstr((const char *)buf, "BEGIN CERTIFICATE") == NULL) {
        return -1;
    }
    chain->parsed_ok = 1;
    return 0;
}

void mbedtls_entropy_init(mbedtls_entropy_context *ctx) { memset(ctx, 0, sizeof(*ctx)); }
void mbedtls_entropy_free(mbedtls_entropy_context *ctx) { memset(ctx, 0, sizeof(*ctx)); }

int mbedtls_entropy_add_source(mbedtls_entropy_context *ctx,
                               mbedtls_entropy_f_source_ptr f_source,
                               void *p_source,
                               size_t threshold,
                               int strong)
{
    (void)threshold;
    (void)strong;
    ctx->source_fn = f_source;
    ctx->source_data = p_source;
    return 0;
}

int mbedtls_entropy_func(void *data, unsigned char *output, size_t len)
{
    mbedtls_entropy_context *ctx = (mbedtls_entropy_context *)data;
    size_t olen = 0U;
    return ctx->source_fn ? ctx->source_fn(ctx->source_data, output, len, &olen) : -1;
}

void mbedtls_ctr_drbg_init(mbedtls_ctr_drbg_context *ctx) { memset(ctx, 0, sizeof(*ctx)); }
void mbedtls_ctr_drbg_free(mbedtls_ctr_drbg_context *ctx) { memset(ctx, 0, sizeof(*ctx)); }

int mbedtls_ctr_drbg_seed(mbedtls_ctr_drbg_context *ctx,
                          int (*f_entropy)(void *, unsigned char *, size_t),
                          void *p_entropy,
                          const unsigned char *custom,
                          size_t len)
{
    (void)custom;
    (void)len;
    unsigned char seed[16];
    if (f_entropy(p_entropy, seed, sizeof(seed)) != 0) {
        return -1;
    }
    ctx->seeded = 1;
    return 0;
}

int mbedtls_ctr_drbg_random(void *p_rng, unsigned char *output, size_t output_len)
{
    (void)p_rng;
    return bk_port_get_random(output, output_len) == BK_OK ? 0 : -1;
}

void mbedtls_ssl_init(mbedtls_ssl_context *ssl) { memset(ssl, 0, sizeof(*ssl)); }
void mbedtls_ssl_free(mbedtls_ssl_context *ssl) { memset(ssl, 0, sizeof(*ssl)); }
void mbedtls_ssl_config_init(mbedtls_ssl_config *conf) { memset(conf, 0, sizeof(*conf)); }
void mbedtls_ssl_config_free(mbedtls_ssl_config *conf) { memset(conf, 0, sizeof(*conf)); }

int mbedtls_ssl_config_defaults(mbedtls_ssl_config *conf,
                                int endpoint,
                                int transport,
                                int preset)
{
    (void)conf;
    (void)endpoint;
    (void)transport;
    (void)preset;
    return 0;
}

void mbedtls_ssl_conf_authmode(mbedtls_ssl_config *conf, int authmode)
{
    conf->authmode = authmode;
    g_last_authmode = authmode;
}

void mbedtls_ssl_conf_ca_chain(mbedtls_ssl_config *conf,
                               mbedtls_x509_crt *ca_chain,
                               void *ca_crl)
{
    (void)ca_crl;
    conf->ca_chain = ca_chain;
}

void mbedtls_ssl_conf_rng(mbedtls_ssl_config *conf,
                          int (*f_rng)(void *, unsigned char *, size_t),
                          void *p_rng)
{
    (void)conf;
    (void)f_rng;
    (void)p_rng;
}

int mbedtls_ssl_setup(mbedtls_ssl_context *ssl, const mbedtls_ssl_config *conf)
{
    ssl->conf = conf;
    return 0;
}

int mbedtls_ssl_set_hostname(mbedtls_ssl_context *ssl, const char *hostname)
{
    if (hostname == NULL || hostname[0] == '\0') {
        return -1;
    }
    snprintf(ssl->hostname, sizeof(ssl->hostname), "%s", hostname);
    snprintf(g_last_sni_hostname, sizeof(g_last_sni_hostname), "%s", hostname);
    return 0;
}

void mbedtls_ssl_set_bio(mbedtls_ssl_context *ssl,
                         void *p_bio,
                         mbedtls_ssl_send_t *f_send,
                         mbedtls_ssl_recv_t *f_recv,
                         mbedtls_ssl_recv_timeout_t *f_recv_timeout)
{
    (void)f_recv_timeout;
    ssl->p_bio = p_bio;
    ssl->f_send = f_send;
    ssl->f_recv = f_recv;
}

int mbedtls_ssl_handshake(mbedtls_ssl_context *ssl)
{
    if (ssl->conf == NULL || ssl->conf->ca_chain == NULL || !ssl->conf->ca_chain->parsed_ok) {
        return -1;
    }
    ssl->handshake_done = 1;
    return 0;
}

uint32_t mbedtls_ssl_get_verify_result(const mbedtls_ssl_context *ssl)
{
    (void)ssl;
    return g_mock_verify_result;
}

size_t mbedtls_ssl_get_bytes_avail(const mbedtls_ssl_context *ssl)
{
    (void)ssl;
    return 0U;
}

static int g_want_read_remaining = 0;

int mbedtls_ssl_read(mbedtls_ssl_context *ssl, unsigned char *buf, size_t len)
{
    if (g_want_read_remaining > 0) {
        g_want_read_remaining -= 1;
        return MBEDTLS_ERR_SSL_WANT_READ;
    }
    return ssl->f_recv(ssl->p_bio, buf, len);
}

int mbedtls_ssl_write(mbedtls_ssl_context *ssl, const unsigned char *buf, size_t len)
{
    return ssl->f_send(ssl->p_bio, buf, len);
}

int mbedtls_ssl_close_notify(mbedtls_ssl_context *ssl)
{
    (void)ssl;
    return 0;
}

/* --- Armino <modules/opus.h> stub implementations --- */

struct OpusEncoder {
    int32_t fs;
    int channels;
};

struct OpusDecoder {
    int32_t fs;
    int channels;
};

OpusEncoder *opus_encoder_create(int32_t Fs, int channels, int application, int *error)
{
    (void)application;
    if (Fs != 16000 || channels != 1) {
        if (error) *error = -1;
        return NULL;
    }
    OpusEncoder *e = (OpusEncoder *)calloc(1, sizeof(*e));
    e->fs = Fs;
    e->channels = channels;
    if (error) *error = OPUS_OK;
    return e;
}

int32_t opus_encode(OpusEncoder *st,
                    const int16_t *pcm,
                    int frame_size,
                    unsigned char *data,
                    int32_t max_data_bytes)
{
    if (st == NULL || pcm == NULL || frame_size != 960 || max_data_bytes < 32) {
        return -1;
    }
    g_opus_encode_calls += 1;
    /* Emit RFC 6716 TOC byte (config 19: SILK WB 60ms mono = 0x98) + 24-byte compressed frame */
    data[0] = 0x98U;
    for (int i = 1; i < 24; ++i) {
        data[i] = (unsigned char)((pcm[i * 10] >> 8) & 0xFF);
    }
    return 24;
}

void opus_encoder_destroy(OpusEncoder *st) { free(st); }

int opus_encoder_ctl(OpusEncoder *st, int request, ...)
{
    (void)request;
    return (st != NULL) ? OPUS_OK : -1;
}

OpusDecoder *opus_decoder_create(int32_t Fs, int channels, int *error)
{
    if (Fs != 16000 || channels != 1) {
        if (error) *error = -1;
        return NULL;
    }
    OpusDecoder *d = (OpusDecoder *)calloc(1, sizeof(*d));
    d->fs = Fs;
    d->channels = channels;
    if (error) *error = OPUS_OK;
    return d;
}

int32_t opus_decode(OpusDecoder *st,
                    const unsigned char *data,
                    int32_t len,
                    int16_t *pcm,
                    int frame_size,
                    int decode_fec)
{
    (void)decode_fec;
    if (st == NULL || data == NULL || len < 2 || frame_size != 960) {
        return -1;
    }
    g_opus_decode_calls += 1;
    for (int i = 0; i < 960; ++i) {
        pcm[i] = (int16_t)((int16_t)data[1 + (i % (len - 1))] << 8);
    }
    return 960;
}

void opus_decoder_destroy(OpusDecoder *st) { free(st); }

/* --- Loopback server for BK7259 mbedTLS wss:// verification --- */

static void *bk7259_wss_server_thread(void *arg)
{
    int listen_fd = *(int *)arg;
    int cfd = accept(listen_fd, NULL, NULL);
    if (cfd < 0) {
        return NULL;
    }
    char req[1024];
    size_t rlen = 0U;
    while (rlen + 1U < sizeof(req)) {
        char c = 0;
        if (recv(cfd, &c, 1, 0) <= 0) {
            close(cfd);
            return NULL;
        }
        req[rlen++] = c;
        req[rlen] = '\0';
        if (rlen >= 4U && memcmp(&req[rlen - 4U], "\r\n\r\n", 4U) == 0) {
            break;
        }
    }
    const char *k = strstr(req, "Sec-WebSocket-Key: ");
    CHECK(k != NULL);
    k += strlen("Sec-WebSocket-Key: ");
    const char *ke = strstr(k, "\r\n");
    CHECK(ke != NULL);
    char sec_key[64] = {0};
    memcpy(sec_key, k, (size_t)(ke - k));
    char accept_key[64] = {0};
    CHECK(bk_ws_compute_accept_key(sec_key, accept_key, sizeof(accept_key)) == BK_OK);

    char resp[512];
    int n = snprintf(resp,
                     sizeof(resp),
                     "HTTP/1.1 101 Switching Protocols\r\n"
                     "Upgrade: websocket\r\n"
                     "Connection: Upgrade\r\n"
                     "Sec-WebSocket-Accept: %s\r\n\r\n",
                     accept_key);
    (void)send(cfd, resp, (size_t)n, 0);
    close(cfd);
    return NULL;
}

static bk_port_mutex_t g_held_mu;
static volatile int g_mu_held;
static volatile int g_mu_release;

static void *hold_port_mutex(void *arg)
{
    (void)arg;
    CHECK(bk_port_mutex_lock(g_held_mu, 1000U) == BK_OK);
    g_mu_held = 1;
    while (!g_mu_release) {
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 1000000L };
        nanosleep(&ts, NULL);
    }
    CHECK(bk_port_mutex_unlock(g_held_mu) == BK_OK);
    return NULL;
}

/* Non-recursive bk_port_mutex_lock must return BK_ERR_TIMEOUT. The BK7259
 * recursive path ignores timeout_ms; usbmux must not use that path. */
static void test_nonrecursive_mutex_times_out(void)
{
    g_mu_held = 0;
    g_mu_release = 0;
    CHECK(bk_port_mutex_create(false, &g_held_mu) == BK_OK);
    pthread_t th;
    CHECK(pthread_create(&th, NULL, hold_port_mutex, NULL) == 0);
    while (!g_mu_held) {
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 1000000L };
        nanosleep(&ts, NULL);
    }
    uint64_t t0 = bk_port_get_time_ms();
    bk_err_t rc = bk_port_mutex_lock(g_held_mu, 40U);
    uint64_t dt = bk_port_get_time_ms() - t0;
    g_mu_release = 1;
    CHECK(pthread_join(th, NULL) == 0);
    bk_port_mutex_destroy(g_held_mu);
    g_held_mu = NULL;
    CHECK(rc == BK_ERR_TIMEOUT);
    CHECK(dt < 500U);
}

static void target_event_rx_cb(const bk_event_msg_t *event, void *user_ctx)
{
    int *got = (int *)user_ctx;
    if (event != NULL && event->payload != NULL && event->payload_len == sizeof(int)) {
        memcpy(got, event->payload, sizeof(int));
    }
}

static void test_target_port_sram_dcache_sem_and_event_loop(void)
{
    /* Verify CONFIG_SOC_BK7259 routes BK_MEM_CAP_SRAM to os_sram_malloc */
    int sram_before = g_sram_malloc_calls;
    void *sram_buf = bk_port_malloc(64U, BK_MEM_CAP_SRAM, "sram_test");
    CHECK(sram_buf != NULL);
    CHECK(((uintptr_t)sram_buf % 8U) == 0U);
    CHECK(g_sram_malloc_calls == sram_before + 1);
    bk_port_free(sram_buf);

    /* Verify DMA 64B alignment + psram_cache_malloc routing + alloc-time dcache invalidate */
    int pcache_before = g_psram_cache_malloc_calls;
    int clean_before = g_dcache_clean_calls;
    int invd_before = g_dcache_invd_calls;
    void *dma_buf = bk_port_malloc(73U, BK_MEM_CAP_PSRAM_CACHEABLE | BK_MEM_CAP_DMA_ALIGN64, "dma_test");
    CHECK(dma_buf != NULL);
    CHECK(((uintptr_t)dma_buf % BK_FRAME_QUEUE_ALIGN_BYTES) == 0U);
    CHECK(g_psram_cache_malloc_calls == pcache_before + 1);
    CHECK(g_dcache_invd_calls == invd_before + 1);
    CHECK(bk_port_addr_is_cacheable(dma_buf));
    CHECK(bk_port_dcache_clean(dma_buf, 73U) == BK_OK);
    CHECK(bk_port_dcache_invalidate(dma_buf, 73U) == BK_OK);
    CHECK(g_dcache_clean_calls == clean_before + 1);
    CHECK(g_dcache_invd_calls == invd_before + 2);
    bk_port_free(dma_buf);

    /* Verify blocking semaphore timeout & async event loop over bk_port_armino.c */
    bk_port_sem_t sem = NULL;
    CHECK(bk_port_sem_create(2U, 0U, &sem) == BK_OK);
    CHECK(bk_port_sem_take(sem, 15U) == BK_ERR_TIMEOUT);
    CHECK(bk_port_sem_give(sem) == BK_OK);
    CHECK(bk_port_sem_take(sem, 15U) == BK_OK);
    bk_port_sem_destroy(sem);

    bk_event_loop_config_t lcfg = {
        .queue_depth = 4U,
        .worker_stack_size = 4096U,
        .worker_name = "t_evt",
    };
    bk_event_loop_handle_t loop = NULL;
    CHECK(bk_event_loop_create(&lcfg, &loop) == BK_OK);
    int rx_val = 0;
    uint32_t sub_id = 0U;
    CHECK(bk_event_subscribe(loop, 7, 1, target_event_rx_cb, &rx_val, &sub_id) == BK_OK);
    int tx_val = 7259;
    CHECK(bk_of_event_post(loop, 7, 1, &tx_val, sizeof(tx_val), 100U) == BK_OK);
    CHECK(bk_event_loop_flush(loop, 500U) == BK_OK);
    CHECK(rx_val == 7259);
    CHECK(bk_event_loop_deinit(loop) == BK_OK);
}

int main(void)
{
    test_nonrecursive_mutex_times_out();
    test_target_port_sram_dcache_sem_and_event_loop();

    CHECK(bk_port_get_random(NULL, 0U) == BK_OK);
    CHECK(bk_port_malloc(SIZE_MAX, BK_MEM_CAP_DEFAULT, "overflow") == NULL);
    CHECK(bk_port_calloc(SIZE_MAX, 2U, BK_MEM_CAP_DEFAULT, "overflow") == NULL);
    CHECK(bk_board_init(BK_BOARD_PROFILE_ROBOT) == BK_OK);

    static const uint8_t k_valid_ca_pem[] =
        "-----BEGIN CERTIFICATE-----\n"
        "MIIB...BK7259_ROOT_CA_MOCK...\n"
        "-----END CERTIFICATE-----\n";

    /* 1. Verify wss:// without CA PEM fails closed with BK_ERR_NET_TLS_VERIFY_FAILED */
    int lfd0 = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(lfd0 >= 0);
    struct sockaddr_in addr0;
    memset(&addr0, 0, sizeof(addr0));
    addr0.sin_family = AF_INET;
    CHECK(inet_pton(AF_INET, "127.0.0.1", &addr0.sin_addr) == 1);
    addr0.sin_port = 0;
    CHECK(bind(lfd0, (struct sockaddr *)&addr0, sizeof(addr0)) == 0);
    CHECK(listen(lfd0, 1) == 0);
    socklen_t alen0 = sizeof(addr0);
    CHECK(getsockname(lfd0, (struct sockaddr *)&addr0, &alen0) == 0);

    char uri[128];
    snprintf(uri, sizeof(uri), "wss://127.0.0.1:%u/xiaozhi/v1/", (unsigned int)ntohs(addr0.sin_port));

    bk_ws_transport_config_t no_ca_cfg = {
        .uri = uri,
        .verify_cert_chain = true,
        .verify_sni = true,
        .ca_cert_pem = NULL,
        .ca_cert_len = 0U,
    };
    bk_ws_transport_handle_t ws = NULL;
    CHECK(bk_ws_transport_create(&no_ca_cfg, &ws) == BK_OK);
    CHECK(bk_ws_transport_connect(ws) == BK_ERR_NET_TLS_VERIFY_FAILED);
    bk_ws_transport_destroy(ws);
    close(lfd0);

    /* 2. Verify wss:// with certificate verification failure (expired/untrusted) is rejected */
    int lfd1 = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(lfd1 >= 0);
    memset(&addr0, 0, sizeof(addr0));
    addr0.sin_family = AF_INET;
    CHECK(inet_pton(AF_INET, "127.0.0.1", &addr0.sin_addr) == 1);
    CHECK(bind(lfd1, (struct sockaddr *)&addr0, sizeof(addr0)) == 0);
    CHECK(listen(lfd1, 1) == 0);
    alen0 = sizeof(addr0);
    CHECK(getsockname(lfd1, (struct sockaddr *)&addr0, &alen0) == 0);
    snprintf(uri, sizeof(uri), "wss://127.0.0.1:%u/xiaozhi/v1/", (unsigned int)ntohs(addr0.sin_port));

    g_mock_verify_result = 0x08U; /* MBEDTLS_X509_BADCERT_NOT_TRUSTED */
    bk_ws_transport_config_t bad_cert_cfg = {
        .uri = uri,
        .verify_cert_chain = true,
        .verify_sni = true,
        .ca_cert_pem = k_valid_ca_pem,
        .ca_cert_len = sizeof(k_valid_ca_pem),
        .sni_hostname = "api.tenclass.net",
    };
    CHECK(bk_ws_transport_create(&bad_cert_cfg, &ws) == BK_OK);
    CHECK(bk_ws_transport_connect(ws) == BK_ERR_NET_TLS_VERIFY_FAILED);
    bk_ws_transport_destroy(ws);
    close(lfd1);

    /* 3. Verify wss:// with valid CA PEM + SNI + mbedTLS + <modules/opus.h> succeeds */
    g_mock_verify_result = 0U;
    g_want_read_remaining = 3;
    int lfd2 = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(lfd2 >= 0);
    memset(&addr0, 0, sizeof(addr0));
    addr0.sin_family = AF_INET;
    CHECK(inet_pton(AF_INET, "127.0.0.1", &addr0.sin_addr) == 1);
    CHECK(bind(lfd2, (struct sockaddr *)&addr0, sizeof(addr0)) == 0);
    CHECK(listen(lfd2, 1) == 0);
    alen0 = sizeof(addr0);
    CHECK(getsockname(lfd2, (struct sockaddr *)&addr0, &alen0) == 0);
    snprintf(uri, sizeof(uri), "wss://127.0.0.1:%u/xiaozhi/v1/", (unsigned int)ntohs(addr0.sin_port));

    pthread_t srv_tid;
    CHECK(pthread_create(&srv_tid, NULL, bk7259_wss_server_thread, &lfd2) == 0);

    bk_ws_transport_config_t good_wss_cfg = {
        .uri = uri,
        .verify_cert_chain = true,
        .verify_sni = true,
        .ca_cert_pem = k_valid_ca_pem,
        .ca_cert_len = sizeof(k_valid_ca_pem),
        .sni_hostname = "api.tenclass.net",
        .auth_token = "bk7259-wss-token",
        .protocol_version = 1U,
        .device_id = "c8:47:8c:72:59:99",
        .client_id = "72590000-0000-4000-8000-000000007259",
        .require_xiaozhi_headers = true,
    };
    CHECK(bk_ws_transport_create(&good_wss_cfg, &ws) == BK_OK);
    CHECK(bk_ws_transport_connect(ws) == BK_OK);
    CHECK(bk_ws_transport_is_connected(ws));
    CHECK(g_want_read_remaining == 0);
    CHECK(g_last_authmode == MBEDTLS_SSL_VERIFY_REQUIRED);
    CHECK(strcmp(g_last_sni_hostname, "api.tenclass.net") == 0);

    pthread_join(srv_tid, NULL);
    close(lfd2);

    /* Verify <modules/opus.h> direct target linkage in bk_protocol_xiaozhi.c */
    bk_audio_session_config_t acfg = {.downlink_ring_frames = 6, .enable_aec = true};
    bk_audio_session_handle_t audio = NULL;
    CHECK(bk_audio_session_create(&acfg, &audio) == BK_OK);

    bk_xiaozhi_config_t xcfg = {
        .ws = ws,
        .audio_session = audio,
    };
    bk_xiaozhi_handle_t xz = NULL;
    CHECK(bk_xiaozhi_create(&xcfg, &xz) == BK_OK);
    CHECK(bk_xiaozhi_is_native_libopus_loaded(xz));

    const char *srv_hello = "{\"type\":\"hello\",\"session_id\":\"bk7259-tls\",\"audio_params\":{\"frame_duration\":60}}";
    CHECK(bk_xiaozhi_on_text_frame(xz, srv_hello, strlen(srv_hello)) == BK_OK);

    uint8_t dummy_opus[24] = {0x98U, 1, 2, 3};
    CHECK(bk_xiaozhi_on_binary_opus_60ms(xz, dummy_opus, sizeof(dummy_opus)) == BK_OK);
    CHECK(g_opus_decode_calls == 1);
    CHECK(bk_audio_session_get_queued_frames(audio) == 3U);

    bk_xiaozhi_destroy(xz);
    bk_audio_session_destroy(audio);

    /* Verify bk_robot_product controller & MCP tools under BK7259 target build */
    bk_robot_product_app_t robot_app;
    CHECK(bk_robot_product_init(&robot_app, ws) == BK_OK);
    char mcp_out[256] = {0};
    CHECK(bk_robot_product_mcp_dispatch("tools/list", "{}", mcp_out, sizeof(mcp_out), &robot_app) == BK_OK);
    CHECK(strstr(mcp_out, "\"reset_head\"") != NULL);
    CHECK(strstr(mcp_out, "\"set_emotion\"") != NULL);
    CHECK(bk_robot_product_mcp_dispatch(
               "tools/call", "{\"name\":\"set_emotion\",\"arguments\":{\"emotion\":\"surprised\"}}",
               mcp_out, sizeof(mcp_out), &robot_app) == BK_OK);
    CHECK(strstr(mcp_out, "\"surprised\"") != NULL);
    CHECK(bk_robot_product_mcp_dispatch(
               "tools/call", "{\"name\":\"nod_head\"}", mcp_out, sizeof(mcp_out), &robot_app) == BK_OK);
    CHECK(strstr(mcp_out, "\"status\":\"ok\"") != NULL);
    CHECK(bk_robot_product_tick(&robot_app, 3900U, false, robot_app.preset_start_ms + 180ULL) == BK_OK);
    CHECK(robot_app.motion_allowed);
    CHECK(bk_robot_product_mcp_dispatch(
               "tools/call", "{\"name\":\"reset_head\"}", mcp_out, sizeof(mcp_out), &robot_app) == BK_OK);
    CHECK(bk_robot_product_mcp_dispatch(
               "tools/call", "{\"name\":\"get_battery_status\"}", mcp_out, sizeof(mcp_out), &robot_app) == BK_OK);
    CHECK(strstr(mcp_out, "\"soc_pct\"") != NULL);
    CHECK(bk_robot_product_mcp_dispatch(
               "tools/ping", "{}", mcp_out, sizeof(mcp_out), &robot_app) == BK_OK);
    CHECK(strstr(mcp_out, "\"unsupported_method\"") != NULL);
    CHECK(bk_robot_product_mcp_dispatch(
               "tools/call", "{\"name\":\"nonexistent\"}", mcp_out, sizeof(mcp_out), &robot_app) == BK_OK);
    CHECK(strstr(mcp_out, "\"unknown_tool\"") != NULL);
    CHECK(bk_robot_product_mcp_dispatch(
               "tools/call", "{\"name\":\"set_emotion\"}", mcp_out, sizeof(mcp_out), &robot_app) == BK_ERR_INVALID_ARG);
    for (int i = 0; i < 4; ++i) {
        CHECK(bk_robot_product_tick(&robot_app, 3250U, false, 5000ULL + (uint64_t)i * 100ULL) == BK_OK);
    }
    CHECK(!robot_app.motion_allowed);
    CHECK(bk_robot_product_mcp_dispatch(
               "tools/call", "{\"name\":\"nod_head\"}", mcp_out, sizeof(mcp_out), &robot_app) == BK_OK);
    CHECK(strstr(mcp_out, "\"blocked_low_battery\"") != NULL);
    bk_robot_product_deinit(&robot_app);

    /* Verify plugin_agora, bk_ota, and bk_esp_compat target symbols */
    CHECK(!bk_plugin_agora_is_compiled_in());
    CHECK(!bk_plugin_agora_is_sdk_linked());
    uint8_t dummy_staging[16] = {0};
    bk_ota_config_t bad_ota_cfg = {
        .strategy = BK_OTA_STRATEGY_OVERWRITE,
        .ota_partition_bytes = 264U * 1024U,
        .has_control_partition = false,
        .staging_buf = dummy_staging,
        .staging_buf_cap = sizeof(dummy_staging),
    };
    bk_ota_handle_t ota_handle = NULL;
    CHECK(bk_ota_create(&bad_ota_cfg, &ota_handle) == BK_ERR_NOT_VERIFIED);
    CHECK(nvs_flash_init() == ESP_OK);
    CHECK(esp_timer_get_time() >= 0);

    bk_ws_transport_destroy(ws);

    /* Reject CR/LF injection in WebSocket URI host or path (F3) */
    bk_ws_transport_config_t bad_uri_cfg = {
        .uri = "ws://evil.com\r\nX-Evil/v1",
    };
    bk_ws_transport_handle_t bad_ws = NULL;
    CHECK(bk_ws_transport_create(&bad_uri_cfg, &bad_ws) == BK_ERR_INVALID_ARG);
    bad_uri_cfg.uri = "ws://example.com/a\r\nX-Path: injected";
    CHECK(bk_ws_transport_create(&bad_uri_cfg, &bad_ws) == BK_ERR_INVALID_ARG);

    /* Verify lock-free 64-bit bk_port_get_time_ms() 49.7-day rollover & preempted-read safety */
    uint32_t cur32 = rtos_get_time();
    __atomic_store_n(&g_sim_time_ms, cur32, __ATOMIC_RELEASE);
    __atomic_store_n(&g_sim_time_override_active, 1U, __ATOMIC_RELEASE);
    uint64_t t_prev = bk_port_get_time_ms();
    uint32_t dist_to_edge = 0xFFFFFFF0U - cur32;
    while (dist_to_edge > 0x40000000U) {
        cur32 += 0x40000000U;
        dist_to_edge -= 0x40000000U;
        __atomic_store_n(&g_sim_time_ms, cur32, __ATOMIC_RELEASE);
        uint64_t t_step = bk_port_get_time_ms();
        CHECK(t_step - t_prev == 0x40000000ULL);
        t_prev = t_step;
    }
    cur32 += dist_to_edge;
    CHECK(cur32 == 0xFFFFFFF0U);
    __atomic_store_n(&g_sim_time_ms, cur32, __ATOMIC_RELEASE);
    uint64_t t_edge = bk_port_get_time_ms();
    CHECK(t_edge - t_prev == (uint64_t)dist_to_edge);

    __atomic_store_n(&g_sim_time_ms, 0x00000020U, __ATOMIC_RELEASE);
    uint64_t t_wrapped = bk_port_get_time_ms();
    CHECK(t_wrapped == t_edge + 0x30ULL);

    /* Simulate preempted task returning a tick sampled 8 ms before rollover */
    __atomic_store_n(&g_sim_time_ms, 0xFFFFFFF8U, __ATOMIC_RELEASE);
    uint64_t t_preempt = bk_port_get_time_ms();
    CHECK(t_preempt == t_edge + 8ULL);

    __atomic_store_n(&g_sim_time_ms, 0x00000050U, __ATOMIC_RELEASE);
    uint64_t t_after = bk_port_get_time_ms();
    CHECK(t_after == t_wrapped + 0x30ULL);
    __atomic_store_n(&g_sim_time_override_active, 0U, __ATOMIC_RELEASE);

    printf("PASS: test_armino_target_adapter (Armino mbedTLS CA/SNI verify, lock-free 64b timer rollover, rtos/psram/dcache port, <modules/opus.h>, robot product, ota, esp_compat)\n");
    return 0;
}
