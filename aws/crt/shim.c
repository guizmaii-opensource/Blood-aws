/*
 * shim.c: a small facade over the AWS Common Runtime (CRT) for the Blood package `aws.crt`.
 *
 * The CRT is asynchronous and callback driven: aws-c-http runs requests on event-loop threads,
 * aws-c-auth resolves credentials and signs on them too. Blood's FFI is at its best with plain
 * calls that take slices and return integers or opaque handles, so no CRT type, callback or
 * pointer arithmetic crosses into Blood, and every result is one the caller copies out.
 *
 * Signing and resolving credentials are blocking calls: each starts the CRT operation and waits
 * for its callback on a condition variable, with a deadline. A request is not. It is started
 * (blood_aws_http_start), and its caller waits for the end where it likes: on a descriptor that
 * becomes readable then, or in blood_aws_http_wait. Blood waits on the descriptor, because that
 * is a wait its scheduler knows about: a C call holds the worker it runs on for as long as it
 * lasts, and a wait on a descriptor does not.
 *
 * Conventions:
 *   - (ptr, len) pairs are byte slices; they are never NUL-terminated and may be (NULL, 0).
 *   - Header lists cross as one blob of "name\nvalue\n" pairs.
 *   - A failing call returns NULL (or a negative code), writes a BA_* code where there is an
 *     out_code, and writes a message of at most err_cap bytes into err_buf / *err_len.
 *   - A context shared with a CRT callback is reference counted, so a caller that gives up at
 *     its deadline never frees memory a late callback still writes to.
 *   - A runtime is named by a number, never by its address: a call that comes after
 *     blood_aws_runtime_free is refused with BA_ERR_CLOSED and touches nothing.
 */

/* eventfd, write and ssize_t: glibc hides them under -std=c11 unless it is asked. Before the
 * first header, or it comes too late. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include <aws/auth/auth.h>
#include <aws/auth/credentials.h>
#include <aws/auth/signable.h>
#include <aws/auth/signing.h>
#include <aws/auth/signing_config.h>
#include <aws/auth/signing_result.h>
#include <aws/common/atomics.h>
#include <aws/common/byte_buf.h>
#include <aws/common/clock.h>
#include <aws/common/condition_variable.h>
#include <aws/common/date_time.h>
#include <aws/common/device_random.h>
#include <aws/common/environment.h>
#include <aws/common/error.h>
#include <aws/common/mutex.h>
#include <aws/common/shutdown_types.h>
#include <aws/common/string.h>
#include <aws/common/thread.h>
#include <aws/common/uri.h>
#include <aws/http/connection.h>
#include <aws/http/connection_manager.h>
#include <aws/http/http.h>
#include <aws/http/proxy.h>
#include <aws/http/request_response.h>
#include <aws/io/channel.h>
#include <aws/io/channel_bootstrap.h>
#include <aws/io/event_loop.h>
#include <aws/io/host_resolver.h>
#include <aws/io/socket.h>
#include <aws/io/stream.h>
#include <aws/io/tls_channel_handler.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#endif
#if defined(__linux__)
#include <sys/eventfd.h>
#endif

#define BA_OK 0
#define BA_ERR_INVALID_ARG (-1)
#define BA_ERR_TIMEOUT (-2)
#define BA_ERR_IO (-3)
#define BA_ERR_CREDENTIALS (-4)
#define BA_ERR_SIGNING (-5)
#define BA_ERR_INTERNAL (-6)
#define BA_ERR_TOO_LARGE (-7)
#define BA_ERR_CANCELLED (-8)
#define BA_ERR_CLOSED (-9)

/*
 * Four limits. scripts/check-shim.sh builds the shim and its check program with smaller ones, so
 * that going past them takes kilobytes, a handful of servers and a fraction of a second.
 */

/* A response larger than this is refused instead of buffered: this client holds bodies in memory. */
#ifndef BA_MAX_BODY
#define BA_MAX_BODY ((size_t)1 << 30)
#endif

/* The headers of one response, all together: the CRT's HTTP/1 decoder sets no limit of its own. */
#ifndef BA_MAX_HEADERS
#define BA_MAX_HEADERS ((size_t)1 << 20)
#endif

/* Connection pools a runtime keeps, one for each scheme, host and port: past that, the one that
 * was asked for longest ago is given up. */
#ifndef BA_MAX_POOLS
#define BA_MAX_POOLS ((size_t)256)
#endif

/* How long a pool lets a call wait for a connection before it ends that wait itself. A caller
 * that is still there asks again, at the back of the queue; the wait of one that has left is
 * over, and what it kept is freed. The CRT cannot be told that a caller has left, so without
 * this the waits of callers that timed out would pile up for as long as an endpoint takes no
 * connection. */
#ifndef BA_ACQUIRE_WAIT_MS
#define BA_ACQUIRE_WAIT_MS ((uint64_t)60 * 1000)
#endif

/* How long a stopping runtime waits for its threads before it leaves them to finish alone. */
#define BA_STOP_WAIT_NS ((uint64_t)10 * 1000 * 1000 * 1000)

/* No call waits longer than a day, whatever timeout it is given. */
#define BA_MAX_TIMEOUT_MS ((uint64_t)24 * 60 * 60 * 1000)

/* ------------------------------------------------------------------------------------------ */
/* Errors                                                                                       */
/* ------------------------------------------------------------------------------------------ */

/* The longest message there is, with its NUL. */
#define BA_MESSAGE_CAP 512

static void s_set_errv(uint8_t *err_buf, size_t err_cap, size_t *err_len, const char *fmt, va_list args) {
    if (err_len != NULL) {
        *err_len = 0;
    }
    if (err_buf == NULL || err_cap == 0 || err_len == NULL) {
        return;
    }
    char tmp[BA_MESSAGE_CAP];
    int n = vsnprintf(tmp, sizeof(tmp), fmt, args);
    if (n < 0) {
        return;
    }
    size_t len = (size_t)n < sizeof(tmp) ? (size_t)n : sizeof(tmp) - 1;
    if (len > err_cap) {
        len = err_cap;
    }
    memcpy(err_buf, tmp, len);
    *err_len = len;
}

static void s_set_err(uint8_t *err_buf, size_t err_cap, size_t *err_len, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    s_set_errv(err_buf, err_cap, err_len, fmt, args);
    va_end(args);
}

/* "what: AWS_ERROR_NAME: description" for the CRT error `code`. */
static void s_set_crt_err(uint8_t *err_buf, size_t err_cap, size_t *err_len, const char *what, int code) {
    s_set_err(err_buf, err_cap, err_len, "%s: %s: %s", what, aws_error_name(code), aws_error_str(code));
}

static struct aws_byte_cursor s_cur(const uint8_t *ptr, size_t len) {
    struct aws_byte_cursor c;
    c.ptr = len == 0 ? NULL : (uint8_t *)ptr;
    c.len = ptr == NULL ? 0 : len;
    return c;
}

static bool s_has_line_break(struct aws_byte_cursor c) {
    for (size_t i = 0; i < c.len; ++i) {
        if (c.ptr[i] == '\n' || c.ptr[i] == '\r' || c.ptr[i] == '\0') {
            return true;
        }
    }
    return false;
}

static uint64_t s_now_ns(void) {
    uint64_t now = 0;
    aws_high_res_clock_get_ticks(&now);
    return now;
}

/* A timeout in nanoseconds: `fallback_ms` when none is given, capped so the sum with a clock cannot wrap. */
static uint64_t s_timeout_ns(uint64_t timeout_ms, uint64_t fallback_ms) {
    if (timeout_ms == 0) {
        timeout_ms = fallback_ms;
    }
    if (timeout_ms > BA_MAX_TIMEOUT_MS) {
        timeout_ms = BA_MAX_TIMEOUT_MS;
    }
    return timeout_ms * 1000000ull;
}

/* Nanoseconds left until `deadline`, a reading of s_now_ns, or -1 when it has passed. */
static int64_t s_left_ns(uint64_t deadline) {
    uint64_t now = s_now_ns();
    return now >= deadline ? -1 : (int64_t)(deadline - now);
}

/*
 * Waits until `pred` holds or `deadline` has passed, and says whether `pred` holds. The lock is
 * held on entry and on return.
 *
 * The CRT's own timed wait measures on the wall clock and starts over after every wake. A clock
 * that is set forward would end it early, and a wake without news would lengthen it. This one
 * looks at the deadline again each time, on the clock the deadline was taken from. A clock that is
 * set back while a wait is on still lengthens that wait, by as much as it was set back.
 */
static bool s_wait_until(
    struct aws_condition_variable *cv,
    struct aws_mutex *lock,
    uint64_t deadline,
    aws_condition_predicate_fn *pred,
    void *ctx) {

    while (!pred(ctx)) {
        int64_t left = s_left_ns(deadline);
        if (left <= 0) {
            return false;
        }
        if (aws_condition_variable_wait_for(cv, lock, left) != AWS_OP_SUCCESS &&
            aws_last_error() != AWS_ERROR_COND_VARIABLE_TIMED_OUT) {
            return pred(ctx); /* a wait that cannot wait must not turn this loop into a spin */
        }
    }
    return true;
}

/* ------------------------------------------------------------------------------------------ */
/* Results: what a call hands back for the caller to copy out                                   */
/* ------------------------------------------------------------------------------------------ */

struct ba_result {
    struct aws_allocator *alloc;
    uint32_t status;
    struct aws_byte_buf headers; /* "name\nvalue\n" pairs */
    struct aws_byte_buf body;
};

static struct ba_result *s_result_new(struct aws_allocator *alloc) {
    struct ba_result *r = aws_mem_calloc(alloc, 1, sizeof(struct ba_result));
    if (r == NULL) {
        return NULL;
    }
    r->alloc = alloc;
    if (aws_byte_buf_init(&r->headers, alloc, 512) || aws_byte_buf_init(&r->body, alloc, 1024)) {
        aws_byte_buf_clean_up(&r->headers);
        aws_byte_buf_clean_up(&r->body);
        aws_mem_release(alloc, r);
        return NULL;
    }
    return r;
}

/*
 * A result can hold a secret: the session token among the headers of a signed request, the keys
 * in the body of an answer of STS or Secrets Manager. So both buffers are wiped when they are
 * released, and each time they move to grow.
 */
static void s_result_destroy(struct ba_result *r) {
    if (r == NULL) {
        return;
    }
    aws_byte_buf_clean_up_secure(&r->headers);
    aws_byte_buf_clean_up_secure(&r->body);
    aws_mem_release(r->alloc, r);
}

/* Appends one "name\nvalue\n" pair; a line break inside either part becomes a space. */
static int s_result_add_header(struct ba_result *r, struct aws_byte_cursor name, struct aws_byte_cursor value) {
    size_t start = r->headers.len;
    struct aws_byte_cursor nl = aws_byte_cursor_from_c_str("\n");
    if (aws_byte_buf_append_dynamic_secure(&r->headers, &name) || aws_byte_buf_append_dynamic_secure(&r->headers, &nl)) {
        return AWS_OP_ERR;
    }
    size_t name_end = r->headers.len - 1;
    if (aws_byte_buf_append_dynamic_secure(&r->headers, &value) ||
        aws_byte_buf_append_dynamic_secure(&r->headers, &nl)) {
        return AWS_OP_ERR;
    }
    size_t value_end = r->headers.len - 1;
    for (size_t i = start; i < value_end; ++i) {
        if (i == name_end) {
            continue;
        }
        uint8_t c = r->headers.buffer[i];
        if (c == '\n' || c == '\r' || c == '\0') {
            r->headers.buffer[i] = ' ';
        }
    }
    return AWS_OP_SUCCESS;
}

uint32_t blood_aws_result_status(const void *result) {
    return result == NULL ? 0 : ((const struct ba_result *)result)->status;
}

size_t blood_aws_result_headers_len(const void *result) {
    return result == NULL ? 0 : ((const struct ba_result *)result)->headers.len;
}

size_t blood_aws_result_body_len(const void *result) {
    return result == NULL ? 0 : ((const struct ba_result *)result)->body.len;
}

static size_t s_copy_out(const struct aws_byte_buf *src, uint8_t *out, size_t out_cap) {
    size_t n = src->len < out_cap ? src->len : out_cap;
    if (n > 0 && out != NULL) {
        memcpy(out, src->buffer, n);
    }
    return n;
}

size_t blood_aws_result_copy_headers(const void *result, uint8_t *out, size_t out_cap) {
    return result == NULL ? 0 : s_copy_out(&((const struct ba_result *)result)->headers, out, out_cap);
}

size_t blood_aws_result_copy_body(const void *result, uint8_t *out, size_t out_cap) {
    return result == NULL ? 0 : s_copy_out(&((const struct ba_result *)result)->body, out, out_cap);
}

void blood_aws_result_free(void *result) {
    s_result_destroy((struct ba_result *)result);
}

/* ------------------------------------------------------------------------------------------ */
/* Runtime: event loops, DNS, TLS context, connection pools, credential chain                   */
/* ------------------------------------------------------------------------------------------ */

struct ba_pool {
    struct aws_string *key; /* "https://host:443" */
    struct aws_http_connection_manager *manager;
    uint64_t used; /* when a call last asked for it: a reading of ba_runtime.pool_uses */
    struct ba_pool *next;
};

/*
 * The CRT stops its threads in the background once the last reference to them is gone. A runtime
 * that is being freed waits for that (blood_aws_runtime_free), so none of its threads is left
 * when the caller moves on, or when the process exits and the CRT's own exit-time cleanup runs.
 */
struct ba_stop {
    struct aws_allocator *alloc;
    struct aws_atomic_var refs; /* the runtime, and the event loop group's shutdown callback */
    struct aws_mutex lock;
    struct aws_condition_variable cv;
    bool loops_stopped;
};

static void s_stop_release(struct ba_stop *stop) {
    if (aws_atomic_fetch_sub(&stop->refs, 1) == 1) {
        aws_mutex_clean_up(&stop->lock);
        aws_condition_variable_clean_up(&stop->cv);
        aws_mem_release(stop->alloc, stop);
    }
}

/* Runs on the CRT's cleanup thread, after every event loop thread of the group has been joined. */
static void s_on_loops_stopped(void *user_data) {
    struct ba_stop *stop = user_data;
    aws_mutex_lock(&stop->lock);
    stop->loops_stopped = true;
    aws_condition_variable_notify_all(&stop->cv);
    aws_mutex_unlock(&stop->lock);
    s_stop_release(stop);
}

static bool s_loops_stopped(void *user_data) {
    return ((struct ba_stop *)user_data)->loops_stopped;
}

struct ba_runtime {
    struct aws_allocator *alloc;
    struct aws_event_loop_group *elg;
    struct aws_host_resolver *resolver;
    struct aws_client_bootstrap *bootstrap;
    struct aws_tls_ctx *tls_ctx;
    struct ba_stop *stop;
    struct aws_mutex lock; /* guards the pools and the provider */
    struct ba_pool *pools;
    size_t pool_count;
    uint64_t pool_uses;
    struct aws_credentials_provider *provider; /* the default chain, created on first use */
    uint32_t connect_timeout_ms;
    uint32_t max_connections;
    uint32_t proxy_from_env;
};

/* Guards the three variables below, and keeps a starting runtime apart from the final join. */
static struct aws_mutex s_init_lock = AWS_MUTEX_INIT;
static bool s_initialized = false;
static bool s_random_open = false;
static size_t s_live_runtimes = 0;

/* The CRT libraries are initialized once and stay up for the life of the process. */
static void s_init_locked(struct aws_allocator *alloc) {
    if (!s_initialized) {
        aws_http_library_init(alloc);
        aws_auth_library_init(alloc);
        aws_thread_set_managed_join_timeout_ns(BA_STOP_WAIT_NS);
        s_initialized = true;
    }
}

/*
 * The CRT opens its source of random numbers the first time it needs one, keeps it for the life
 * of the process, and calls abort() when it cannot open it. Its first need here is a pool: the
 * first request of the process. A program that had run out of descriptors at that moment would
 * be killed for it.
 *
 * So the source is opened while the first runtime starts, where a failure is an error like any
 * other, after a look at whether the system gives a descriptor at all. Between that look and the
 * CRT's own open another thread can still take the last one. False with errno set when the look
 * fails. s_init_lock is held.
 */
static bool s_open_random_locked(void) {
    if (s_random_open) {
        return true;
    }
#if !defined(_WIN32)
    int probe = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (probe < 0) {
        return false;
    }
    close(probe);
#endif
    uint64_t unused = 0;
    aws_device_random_u64(&unused);
    s_random_open = true;
    return true;
}

/*
 * A caller names a runtime by a number, and each number is given out once in the life of the
 * process. Every function that takes one finds its runtime here and holds it while it runs
 * (s_enter, s_leave), and blood_aws_runtime_free waits for those before it frees anything.
 *
 * What that is for: the operations of a layer in Blood can be called by a task that is still
 * running when the block of that layer has ended and its runtime is freed. Such a call is told
 * BA_ERR_CLOSED. An address could promise nothing of the kind: by then it is freed memory, or
 * another runtime, with another trust store and other proxy settings.
 */
struct ba_open {
    uint64_t id;
    struct ba_runtime *rt;
    size_t users; /* calls inside a function of this file that hold `rt` */
    bool closing; /* blood_aws_runtime_free has it: nobody else gets in */
    struct ba_open *next;
};

static struct aws_mutex s_open_lock = AWS_MUTEX_INIT;
static struct aws_condition_variable s_open_cv = AWS_CONDITION_VARIABLE_INIT;
static struct ba_open *s_open = NULL;
static uint64_t s_last_id = 0;

#define BA_CLOSED_TEXT "this runtime is closed: a call came after the end of the layer, or of the Runtime, it belongs to"

/* The number under which `rt` is open from now on, or 0 when memory ran out. */
static uint64_t s_open_add(struct ba_runtime *rt) {
    struct ba_open *entry = aws_mem_calloc(rt->alloc, 1, sizeof(struct ba_open));
    if (entry == NULL) {
        return 0;
    }
    entry->rt = rt;
    aws_mutex_lock(&s_open_lock);
    entry->id = ++s_last_id;
    entry->next = s_open;
    s_open = entry;
    aws_mutex_unlock(&s_open_lock);
    return entry->id;
}

/* The open runtime `id` names, held until s_leave: NULL when it is closed, or never was one. */
static struct ba_open *s_enter(uint64_t id) {
    struct ba_open *found = NULL;
    aws_mutex_lock(&s_open_lock);
    for (struct ba_open *entry = s_open; entry != NULL; entry = entry->next) {
        if (entry->id == id) {
            if (!entry->closing) {
                ++entry->users;
                found = entry;
            }
            break;
        }
    }
    aws_mutex_unlock(&s_open_lock);
    return found;
}

static void s_leave(struct ba_open *entry) {
    aws_mutex_lock(&s_open_lock);
    --entry->users;
    if (entry->users == 0 && entry->closing) {
        aws_condition_variable_notify_all(&s_open_cv);
    }
    aws_mutex_unlock(&s_open_lock);
}

/* Frees a runtime nobody can name any more, or one that never got a number. */
static void s_runtime_destroy(struct ba_runtime *rt) {
    struct ba_pool *pool = rt->pools;
    while (pool != NULL) {
        struct ba_pool *next = pool->next;
        aws_http_connection_manager_release(pool->manager);
        aws_string_destroy(pool->key);
        aws_mem_release(rt->alloc, pool);
        pool = next;
    }
    if (rt->provider != NULL) {
        aws_credentials_provider_release(rt->provider);
    }
    if (rt->tls_ctx != NULL) {
        aws_tls_ctx_release(rt->tls_ctx);
    }
    if (rt->bootstrap != NULL) {
        aws_client_bootstrap_release(rt->bootstrap);
    }
    if (rt->resolver != NULL) {
        aws_host_resolver_release(rt->resolver);
    }
    bool had_loops = rt->elg != NULL;
    if (had_loops) {
        aws_event_loop_group_release(rt->elg);
    }
    struct ba_stop *stop = rt->stop;
    aws_mutex_clean_up(&rt->lock);
    aws_mem_release(rt->alloc, rt);

    /*
     * Everything above only dropped references. Wait until the event loop threads are gone; work
     * still in flight (a call abandoned at its deadline, a TLS handshake that failed and that s2n
     * holds for 10 to 30 seconds more) keeps them alive, and the wait is bounded.
     */
    bool stopped = true;
    if (stop != NULL) {
        if (had_loops) {
            aws_mutex_lock(&stop->lock);
            stopped = s_wait_until(&stop->cv, &stop->lock, s_now_ns() + BA_STOP_WAIT_NS, s_loops_stopped, stop);
            aws_mutex_unlock(&stop->lock);
        }
        s_stop_release(stop);
    }

    aws_mutex_lock(&s_init_lock);
    --s_live_runtimes;
    if (s_live_runtimes == 0 && stopped) {
        /*
         * No runtime is left, and this one's loops are gone: join the threads the CRT joins lazily
         * (resolver, loop cleanup), and with them what an earlier runtime left running when it ran
         * out of time, if that has ended since. The CRT bounds this wait too (s_init_locked), so
         * with threads of an earlier runtime still running it lasts BA_STOP_WAIT_NS more. A
         * runtime that ran out of time itself does not wait a second time.
         */
        aws_thread_join_all_managed();
    }
    aws_mutex_unlock(&s_init_lock);
}

/*
 * Closes a runtime: every pooled connection goes, and the CRT's threads are waited for
 * (BA_STOP_WAIT_NS). A number that names no open runtime, one that was closed before included,
 * does nothing.
 *
 * A call that holds the runtime at this moment (one that is signing, resolving credentials or
 * starting a request on another thread) is waited for first, for as long as its own deadline
 * lets it run. An exchange that was started and is not over needs the runtime no more: it goes
 * on to its own end.
 */
void blood_aws_runtime_free(uint64_t runtime) {
    aws_mutex_lock(&s_open_lock);
    struct ba_open *entry = s_open;
    while (entry != NULL && entry->id != runtime) {
        entry = entry->next;
    }
    if (entry == NULL || entry->closing) {
        aws_mutex_unlock(&s_open_lock);
        return;
    }
    entry->closing = true;
    while (entry->users > 0) {
        aws_condition_variable_wait(&s_open_cv, &s_open_lock);
    }
    struct ba_open **link = &s_open;
    while (*link != entry) {
        link = &(*link)->next;
    }
    *link = entry->next;
    aws_mutex_unlock(&s_open_lock);

    struct ba_runtime *rt = entry->rt;
    aws_mem_release(rt->alloc, entry);
    s_runtime_destroy(rt);
}

/*
 * ca_file: a PEM bundle that replaces the system trust store; empty keeps the system store.
 * proxy_from_env: non-zero honours HTTPS_PROXY / HTTP_PROXY / NO_PROXY (and their lowercase
 *   names, which win), for requests and for what the credential chain fetches.
 * connect_timeout_ms: bounds the TCP connect, and then the TLS handshake; 0 means 10 seconds.
 * max_connections: connections kept for one scheme, host and port; 0 means 16.
 *
 * Returns the number that names the runtime, or 0 with a message.
 */
uint64_t blood_aws_runtime_new(
    const uint8_t *ca_file,
    size_t ca_file_len,
    uint32_t proxy_from_env,
    uint32_t connect_timeout_ms,
    uint32_t max_connections,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    struct aws_allocator *alloc = aws_default_allocator();
    s_set_err(err_buf, err_cap, err_len, "%s", "");

    /*
     * The CRT reads this variable each time it connects to an https:// proxy that the environment
     * names, and with it set (to anything: "0", "false" and the empty string count) it does not
     * verify that proxy's certificate. So that nothing here talks to a peer it has not verified,
     * the runtime does not start, and says why. That holds for a variable that is set when the
     * runtime starts: one that the program sets later, in its own process, the CRT still reads.
     */
    if (proxy_from_env != 0) {
        struct aws_string *no_verify = aws_get_env(alloc, "AWS_PROXY_NO_VERIFY_PEER");
        if (no_verify != NULL) {
            aws_string_destroy(no_verify);
            s_set_err(
                err_buf,
                err_cap,
                err_len,
                "%s",
                "AWS_PROXY_NO_VERIFY_PEER is set, which turns off the verification of an https proxy's "
                "certificate: unset it, or start the runtime with proxy_from_env off");
            return 0;
        }
    }

    /* Counted before any thread starts: blood_aws_runtime_free joins only when no runtime is left. */
    aws_mutex_lock(&s_init_lock);
    s_init_locked(alloc);
    if (!s_open_random_locked()) {
#if !defined(_WIN32)
        s_set_err(err_buf, err_cap, err_len, "the system's random numbers (/dev/urandom): %s", strerror(errno));
#endif
        aws_mutex_unlock(&s_init_lock);
        return 0;
    }
    ++s_live_runtimes;
    aws_mutex_unlock(&s_init_lock);

    struct ba_runtime *rt = aws_mem_calloc(alloc, 1, sizeof(struct ba_runtime));
    struct ba_stop *stop = aws_mem_calloc(alloc, 1, sizeof(struct ba_stop));
    if (rt == NULL || stop == NULL) {
        if (rt != NULL) {
            aws_mem_release(alloc, rt);
        }
        if (stop != NULL) {
            aws_mem_release(alloc, stop);
        }
        aws_mutex_lock(&s_init_lock);
        --s_live_runtimes;
        aws_mutex_unlock(&s_init_lock);
        s_set_err(err_buf, err_cap, err_len, "out of memory");
        return 0;
    }
    rt->alloc = alloc;
    aws_mutex_init(&rt->lock);
    rt->connect_timeout_ms = connect_timeout_ms == 0 ? 10000 : connect_timeout_ms;
    rt->max_connections = max_connections == 0 ? 16 : max_connections;
    rt->proxy_from_env = proxy_from_env;

    stop->alloc = alloc;
    aws_mutex_init(&stop->lock);
    aws_condition_variable_init(&stop->cv);
    aws_atomic_init_int(&stop->refs, 2);
    rt->stop = stop;

    struct aws_shutdown_callback_options on_stopped;
    AWS_ZERO_STRUCT(on_stopped);
    on_stopped.shutdown_callback_fn = s_on_loops_stopped;
    on_stopped.shutdown_callback_user_data = stop;

    struct aws_event_loop_group_options elg_options;
    AWS_ZERO_STRUCT(elg_options);
    elg_options.loop_count = 2;
    elg_options.shutdown_options = &on_stopped;
    rt->elg = aws_event_loop_group_new(alloc, &elg_options);
    if (rt->elg == NULL) {
        s_set_crt_err(err_buf, err_cap, err_len, "event loop group", aws_last_error());
        s_stop_release(stop); /* the callback's reference: a group that failed to start never calls it */
        goto fail;
    }

    struct aws_host_resolver_default_options resolver_options;
    AWS_ZERO_STRUCT(resolver_options);
    resolver_options.el_group = rt->elg;
    resolver_options.max_entries = 64;
    rt->resolver = aws_host_resolver_new_default(alloc, &resolver_options);
    if (rt->resolver == NULL) {
        s_set_crt_err(err_buf, err_cap, err_len, "host resolver", aws_last_error());
        goto fail;
    }

    struct aws_client_bootstrap_options bootstrap_options;
    AWS_ZERO_STRUCT(bootstrap_options);
    bootstrap_options.event_loop_group = rt->elg;
    bootstrap_options.host_resolver = rt->resolver;
    rt->bootstrap = aws_client_bootstrap_new(alloc, &bootstrap_options);
    if (rt->bootstrap == NULL) {
        s_set_crt_err(err_buf, err_cap, err_len, "client bootstrap", aws_last_error());
        goto fail;
    }

    struct aws_tls_ctx_options tls_options;
    aws_tls_ctx_options_init_default_client(&tls_options, alloc);
    /* The CRT's default still accepts TLS 1.0 and 1.1; no AWS endpoint needs them. */
    aws_tls_ctx_options_set_minimum_tls_version(&tls_options, AWS_IO_TLSv1_2);
    if (ca_file != NULL && ca_file_len > 0) {
        struct aws_string *path = aws_string_new_from_array(alloc, ca_file, ca_file_len);
        int rc = path == NULL
                     ? AWS_OP_ERR
                     : aws_tls_ctx_options_override_default_trust_store_from_path(
                           &tls_options, NULL, aws_string_c_str(path));
        aws_string_destroy(path);
        if (rc != AWS_OP_SUCCESS) {
            s_set_crt_err(err_buf, err_cap, err_len, "CA bundle", aws_last_error());
            aws_tls_ctx_options_clean_up(&tls_options);
            goto fail;
        }
    }
    rt->tls_ctx = aws_tls_client_ctx_new(alloc, &tls_options);
    aws_tls_ctx_options_clean_up(&tls_options);
    if (rt->tls_ctx == NULL) {
        int tls_error = aws_last_error();
        if (tls_error == AWS_IO_TLS_ERROR_DEFAULT_TRUST_STORE_NOT_FOUND) {
            s_set_err(
                err_buf,
                err_cap,
                err_len,
                "%s",
                "TLS context: AWS_IO_TLS_ERROR_DEFAULT_TRUST_STORE_NOT_FOUND: this machine has no CA "
                "certificates where the CRT looks for them: install them, or name a PEM bundle (ca_file)");
        } else {
            s_set_crt_err(err_buf, err_cap, err_len, "TLS context", tls_error);
        }
        goto fail;
    }
    uint64_t id = s_open_add(rt);
    if (id == 0) {
        s_set_err(err_buf, err_cap, err_len, "out of memory");
        goto fail;
    }
    return id;

fail:
    s_runtime_destroy(rt);
    return 0;
}

/* Takes the pool that was asked for longest ago out of the list. The runtime's lock is held. */
static struct ba_pool *s_take_oldest_pool(struct ba_runtime *rt) {
    struct ba_pool **oldest = NULL;
    for (struct ba_pool **p = &rt->pools; *p != NULL; p = &(*p)->next) {
        if (oldest == NULL || (*p)->used < (*oldest)->used) {
            oldest = p;
        }
    }
    if (oldest == NULL) {
        return NULL;
    }
    struct ba_pool *pool = *oldest;
    *oldest = pool->next;
    pool->next = NULL;
    --rt->pool_count;
    return pool;
}

/*
 * The pool for one scheme://host:port, created on first use. Returns NULL with a CRT error raised.
 *
 * The caller gets a reference of its own and gives it back (aws_http_connection_manager_release)
 * once it has returned its connection: a runtime keeps at most BA_MAX_POOLS pools, and gives up
 * the one that was asked for longest ago to make room. That pool's idle connections close; a call
 * that still uses it keeps it alive through its reference.
 */
static struct aws_http_connection_manager *s_pool_for(struct ba_runtime *rt, const struct aws_uri *uri, bool tls, uint32_t port) {
    char key_buf[320];
    int key_len = snprintf(
        key_buf,
        sizeof(key_buf),
        "%s://%.*s:%u",
        tls ? "https" : "http",
        (int)uri->host_name.len,
        (const char *)uri->host_name.ptr,
        port);
    if (key_len <= 0 || (size_t)key_len >= sizeof(key_buf)) {
        aws_raise_error(AWS_ERROR_INVALID_ARGUMENT);
        return NULL;
    }
    struct aws_byte_cursor key = aws_byte_cursor_from_array(key_buf, (size_t)key_len);
    struct ba_pool *given_up = NULL;

    aws_mutex_lock(&rt->lock);
    struct aws_http_connection_manager *manager = NULL;
    for (struct ba_pool *p = rt->pools; p != NULL; p = p->next) {
        if (aws_string_eq_byte_cursor(p->key, &key)) {
            p->used = ++rt->pool_uses;
            manager = p->manager;
            break;
        }
    }
    if (manager == NULL) {
        struct aws_socket_options socket_options;
        AWS_ZERO_STRUCT(socket_options);
        socket_options.type = AWS_SOCKET_STREAM;
        socket_options.domain = AWS_SOCKET_IPV4;
        socket_options.connect_timeout_ms = rt->connect_timeout_ms;

        struct aws_tls_connection_options tls_connection;
        AWS_ZERO_STRUCT(tls_connection);
        bool tls_ready = false;
        if (tls) {
            aws_tls_connection_options_init_from_ctx(&tls_connection, rt->tls_ctx);
            tls_ready = true;
            /* Left alone, the handshake has ten seconds whatever the connect timeout says. */
            tls_connection.timeout_ms = rt->connect_timeout_ms;
            if (aws_tls_connection_options_set_server_name(&tls_connection, rt->alloc, &uri->host_name)) {
                goto unlock;
            }
        }

        /*
         * With the variables honoured, the CRT looks them up each time it opens a connection:
         * https_proxy or HTTPS_PROXY for an https endpoint, http_proxy or HTTP_PROXY for an http
         * one, the lowercase name first, and no_proxy or NO_PROXY for the hosts that go direct.
         * An https:// proxy is verified against the system's trust store, not the runtime's.
         */
        struct proxy_env_var_settings proxy_env;
        AWS_ZERO_STRUCT(proxy_env);
        proxy_env.env_var_type = rt->proxy_from_env ? AWS_HPEV_ENABLE : AWS_HPEV_DISABLE;

        struct aws_http_connection_manager_options options;
        AWS_ZERO_STRUCT(options);
        options.bootstrap = rt->bootstrap;
        options.initial_window_size = SIZE_MAX;
        options.socket_options = &socket_options;
        options.tls_connection_options = tls ? &tls_connection : NULL;
        options.host = uri->host_name;
        options.port = port;
        options.max_connections = rt->max_connections;
        options.proxy_ev_settings = &proxy_env;
        options.max_connection_idle_in_milliseconds = 60000;
        options.connection_acquisition_timeout_ms = BA_ACQUIRE_WAIT_MS;

        struct aws_http_connection_manager *created = aws_http_connection_manager_new(rt->alloc, &options);
        if (created != NULL) {
            struct ba_pool *pool = aws_mem_calloc(rt->alloc, 1, sizeof(struct ba_pool));
            struct aws_string *owned_key = aws_string_new_from_cursor(rt->alloc, &key);
            if (pool == NULL || owned_key == NULL) {
                aws_http_connection_manager_release(created);
                aws_string_destroy(owned_key);
                if (pool != NULL) {
                    aws_mem_release(rt->alloc, pool);
                }
                aws_raise_error(AWS_ERROR_OOM);
            } else {
                if (rt->pool_count >= BA_MAX_POOLS) {
                    given_up = s_take_oldest_pool(rt);
                }
                pool->key = owned_key;
                pool->manager = created;
                pool->used = ++rt->pool_uses;
                pool->next = rt->pools;
                rt->pools = pool;
                ++rt->pool_count;
                manager = created;
            }
        }
    unlock:
        if (tls_ready) {
            aws_tls_connection_options_clean_up(&tls_connection);
        }
    }
    if (manager != NULL) {
        aws_http_connection_manager_acquire(manager); /* the caller's reference */
    }
    aws_mutex_unlock(&rt->lock);

    if (given_up != NULL) {
        /* Outside the lock, as every call into a manager is. The manager itself lives on until
         * the calls that still hold it have let go. */
        aws_http_connection_manager_release(given_up->manager);
        aws_string_destroy(given_up->key);
        aws_mem_release(rt->alloc, given_up);
    }
    return manager;
}

/* How many pools a runtime holds right now: for the check program, not bound in Blood. */
size_t blood_aws_runtime_pool_count(uint64_t runtime) {
    struct ba_open *open = s_enter(runtime);
    if (open == NULL) {
        return 0;
    }
    struct ba_runtime *rt = open->rt;
    aws_mutex_lock(&rt->lock);
    size_t count = rt->pool_count;
    aws_mutex_unlock(&rt->lock);
    s_leave(open);
    return count;
}

/* ------------------------------------------------------------------------------------------ */
/* Requests                                                                                     */
/* ------------------------------------------------------------------------------------------ */

/* How many copies of a request are held right now, in every runtime together. */
static struct aws_atomic_var s_requests_held = AWS_ATOMIC_INIT_INT(0);

struct ba_request {
    struct aws_allocator *alloc;
    bool held; /* counted in s_requests_held */
    struct aws_uri uri;
    bool uri_ready;
    struct aws_byte_buf body; /* owned copy: the CRT reads it after the caller's slice is gone */
    struct aws_byte_cursor body_cursor;
    struct aws_input_stream *body_stream;
    struct aws_http_message *message;
};

static void s_request_clean_up(struct ba_request *req) {
    if (req->held) {
        aws_atomic_fetch_sub(&s_requests_held, 1);
    }
    if (req->message != NULL) {
        aws_http_message_release(req->message);
    }
    if (req->body_stream != NULL) {
        aws_input_stream_release(req->body_stream);
    }
    aws_byte_buf_clean_up_secure(&req->body); /* a body can be a secret: a password, PutSecretValue */
    if (req->uri_ready) {
        aws_uri_clean_up(&req->uri);
    }
    AWS_ZERO_STRUCT(*req);
}

static bool s_header_named(const struct aws_http_message *message, const char *name) {
    struct aws_byte_cursor wanted = aws_byte_cursor_from_c_str(name);
    size_t count = aws_http_message_get_header_count(message);
    for (size_t i = 0; i < count; ++i) {
        struct aws_http_header header;
        if (aws_http_message_get_header(message, &header, i) == AWS_OP_SUCCESS &&
            aws_byte_cursor_eq_ignore_case(&header.name, &wanted)) {
            return true;
        }
    }
    return false;
}

/* Whether every content-length header of `message` says `body_len`, in decimal digits. */
static bool s_lengths_agree(const struct aws_http_message *message, size_t body_len) {
    size_t count = aws_http_message_get_header_count(message);
    for (size_t i = 0; i < count; ++i) {
        struct aws_http_header header;
        if (aws_http_message_get_header(message, &header, i) != AWS_OP_SUCCESS ||
            !aws_byte_cursor_eq_c_str_ignore_case(&header.name, "content-length")) {
            continue;
        }
        uint64_t said = 0;
        if (aws_byte_cursor_utf8_parse_u64(header.value, &said) != AWS_OP_SUCCESS || said != (uint64_t)body_len) {
            return false;
        }
    }
    return true;
}

/* Returns 1 for https, 0 for http, -1 for anything else. */
static int s_scheme_is_tls(const struct aws_uri *uri) {
    if (aws_byte_cursor_eq_c_str_ignore_case(&uri->scheme, "https")) {
        return 1;
    }
    if (aws_byte_cursor_eq_c_str_ignore_case(&uri->scheme, "http")) {
        return 0;
    }
    return -1;
}

/* Splits the next line off `rest`; false when nothing is left. The last line needs no '\n'. */
static bool s_next_line(struct aws_byte_cursor *rest, struct aws_byte_cursor *line) {
    if (rest->len == 0) {
        line->ptr = NULL;
        line->len = 0;
        return false;
    }
    const uint8_t *end = memchr(rest->ptr, '\n', rest->len);
    size_t len = end == NULL ? rest->len : (size_t)(end - rest->ptr);
    line->ptr = rest->ptr;
    line->len = len;
    aws_byte_cursor_advance(rest, end == NULL ? len : len + 1);
    return true;
}

/*
 * The headers a signature writes; one already on a request to sign is what an earlier signature
 * left, and the CRT refuses a request that still carries it. Mirrors aws.sigv4.written_by_signing.
 * (The CRT also refuses X-Amz-Region-Set, which only Signature Version 4A writes: that one is left
 * for it to refuse.)
 */
static bool s_signer_owns(struct aws_byte_cursor name) {
    return aws_byte_cursor_eq_c_str_ignore_case(&name, "authorization") ||
           aws_byte_cursor_eq_c_str_ignore_case(&name, "x-amz-date") ||
           aws_byte_cursor_eq_c_str_ignore_case(&name, "x-amz-security-token") ||
           aws_byte_cursor_eq_c_str_ignore_case(&name, "x-amz-content-sha256");
}

/* The length of "http://" or "https://" at the start of `url`, in any letter case; 0 for neither. */
static size_t s_scheme_prefix_len(struct aws_byte_cursor url) {
    static const char *const prefixes[] = {"https://", "http://"};
    for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); ++i) {
        size_t len = strlen(prefixes[i]);
        if (url.len >= len) {
            struct aws_byte_cursor head = aws_byte_cursor_from_array(url.ptr, len);
            if (aws_byte_cursor_eq_c_str_ignore_case(&head, prefixes[i])) {
                return len;
            }
        }
    }
    return 0;
}

/*
 * Parses an absolute http or https URL into req->uri, and refuses the shapes that would be sent
 * somewhere else, or in another form, than they read.
 *
 * The CRT's parser is lenient: "not a url" parses as a host. It also ends the host at the first
 * "/" and only then at a "?", so "https://host?x=1" would be asked for without a path and
 * "https://a.example?to=@b.example/" would go to b.example. RFC 3986 ends the host at the first
 * of the two, so where a "?" comes first the parser is handed the "/" that the URL leaves out.
 */
static int s_parse_url(
    struct ba_request *req,
    struct aws_allocator *alloc,
    struct aws_byte_cursor url,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    size_t scheme_len = s_scheme_prefix_len(url);
    if (scheme_len == 0) {
        s_set_err(err_buf, err_cap, err_len, "the URL must start with http:// or https://");
        return BA_ERR_INVALID_ARG;
    }
    if (memchr(url.ptr, '#', url.len) != NULL) {
        s_set_err(err_buf, err_cap, err_len, "the URL holds a fragment (#...), which is never sent: leave it out");
        return BA_ERR_INVALID_ARG;
    }
    size_t host_end = scheme_len;
    while (host_end < url.len && url.ptr[host_end] != '/' && url.ptr[host_end] != '?') {
        ++host_end;
    }

    int parsed;
    if (host_end < url.len && url.ptr[host_end] == '?') {
        struct aws_byte_cursor head = aws_byte_cursor_from_array(url.ptr, host_end);
        struct aws_byte_cursor slash = aws_byte_cursor_from_c_str("/");
        struct aws_byte_cursor tail = aws_byte_cursor_from_array(url.ptr + host_end, url.len - host_end);
        struct aws_byte_buf with_path;
        if (aws_byte_buf_init(&with_path, alloc, url.len + 1)) {
            s_set_crt_err(err_buf, err_cap, err_len, "URL", aws_last_error());
            return BA_ERR_INTERNAL;
        }
        aws_byte_buf_append(&with_path, &head);
        aws_byte_buf_append(&with_path, &slash);
        aws_byte_buf_append(&with_path, &tail);
        struct aws_byte_cursor whole = aws_byte_cursor_from_buf(&with_path);
        parsed = aws_uri_init_parse(&req->uri, alloc, &whole);
        int parse_error = parsed ? aws_last_error() : 0;
        aws_byte_buf_clean_up_secure(&with_path); /* a query can hold a signature */
        if (parsed) {
            aws_raise_error(parse_error);
        }
    } else {
        parsed = aws_uri_init_parse(&req->uri, alloc, &url);
    }
    if (parsed) {
        s_set_crt_err(err_buf, err_cap, err_len, "URL", aws_last_error());
        return BA_ERR_INVALID_ARG;
    }
    req->uri_ready = true;

    struct aws_byte_cursor authority = req->uri.authority;
    struct aws_byte_cursor host = req->uri.host_name;
    if (s_scheme_is_tls(&req->uri) < 0) {
        s_set_err(err_buf, err_cap, err_len, "the URL must start with http:// or https://");
        return BA_ERR_INVALID_ARG;
    }
    if (authority.len > 0 && memchr(authority.ptr, '@', authority.len) != NULL) {
        /* The text before the "@" may be a password: it is not repeated here. */
        s_set_err(
            err_buf,
            err_cap,
            err_len,
            "the URL holds user information (user@host): a name or a password does not go into the URL of a request");
        return BA_ERR_INVALID_ARG;
    }
    if (authority.len == 0 || host.len == 0) {
        s_set_err(err_buf, err_cap, err_len, "the URL has no host");
        return BA_ERR_INVALID_ARG;
    }
    if (host.len > 255) {
        s_set_err(err_buf, err_cap, err_len, "the host of the URL is longer than 255 bytes");
        return BA_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < host.len; ++i) {
        uint8_t c = host.ptr[i];
        if (c <= 0x20 || c == 0x7f || c == '[' || c == ']') {
            s_set_err(
                err_buf, err_cap, err_len, "the host of the URL holds a space, a control character or a stray bracket");
            return BA_ERR_INVALID_ARG;
        }
    }
    /* What follows the host inside the authority is ":" and a port: 0 stands for "none written". */
    bool bracketed = authority.ptr[0] == '[';
    if (authority.len > host.len + (bracketed ? 2u : 0u) && (req->uri.port == 0 || req->uri.port > 65535)) {
        s_set_err(err_buf, err_cap, err_len, "the port of the URL must be a number from 1 to 65535");
        return BA_ERR_INVALID_ARG;
    }
    if (req->uri.path_and_query.len > 0 && req->uri.path_and_query.ptr[0] != '/') {
        s_set_err(err_buf, err_cap, err_len, "the path of the URL does not start with /");
        return BA_ERR_INVALID_ARG;
    }
    return BA_OK;
}

/* The longest text s_host_text writes, with its NUL: a host, two brackets, a colon and a port. */
#define BA_HOST_TEXT 272

/* The server a URL names, as a Host header writes it: "host", "host:8080", "[::1]" or "[::1]:8080". */
static void s_host_text(const struct aws_uri *uri, char *out, size_t cap) {
    bool bracketed = uri->authority.len > 0 && uri->authority.ptr[0] == '[';
    int host_len = (int)(uri->host_name.len > 255 ? 255 : uri->host_name.len);
    const char *open = bracketed ? "[" : "";
    const char *close = bracketed ? "]" : "";
    if (uri->port != 0) {
        snprintf(out, cap, "%s%.*s%s:%u", open, host_len, (const char *)uri->host_name.ptr, close, uri->port);
    } else {
        snprintf(out, cap, "%s%.*s%s", open, host_len, (const char *)uri->host_name.ptr, close);
    }
}

/*
 * Builds the CRT request for method + absolute URL + "name\nvalue\n" headers + body.
 * `for_signing` leaves out the headers a signature adds.
 */
static int s_request_init(
    struct ba_request *req,
    struct aws_allocator *alloc,
    struct aws_byte_cursor method,
    struct aws_byte_cursor url,
    struct aws_byte_cursor headers,
    struct aws_byte_cursor body,
    bool for_signing,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    AWS_ZERO_STRUCT(*req);
    req->alloc = alloc;
    req->held = true;
    aws_atomic_fetch_add(&s_requests_held, 1);

    if (method.len == 0 || s_has_line_break(method) || s_has_line_break(url)) {
        s_set_err(err_buf, err_cap, err_len, "the method is empty, or the method or the URL holds a line break");
        return BA_ERR_INVALID_ARG;
    }
    int url_code = s_parse_url(req, alloc, url, err_buf, err_cap, err_len);
    if (url_code != BA_OK) {
        return url_code;
    }

    req->message = aws_http_message_new_request(alloc);
    if (req->message == NULL) {
        s_set_crt_err(err_buf, err_cap, err_len, "request", aws_last_error());
        return BA_ERR_INTERNAL;
    }
    struct aws_byte_cursor path = req->uri.path_and_query;
    if (path.len == 0) {
        path = aws_byte_cursor_from_c_str("/");
    }
    if (aws_http_message_set_request_method(req->message, method) ||
        aws_http_message_set_request_path(req->message, path)) {
        s_set_crt_err(err_buf, err_cap, err_len, "request line", aws_last_error());
        return BA_ERR_INTERNAL;
    }

    struct aws_byte_cursor rest = headers;
    while (rest.len > 0) {
        struct aws_byte_cursor name;
        struct aws_byte_cursor value;
        s_next_line(&rest, &name);
        if (!s_next_line(&rest, &value)) {
            s_set_err(err_buf, err_cap, err_len, "the header list ends inside a header");
            return BA_ERR_INVALID_ARG;
        }
        if (name.len == 0 || s_has_line_break(name) || s_has_line_break(value)) {
            s_set_err(err_buf, err_cap, err_len, "a header has an empty name or holds a line break");
            return BA_ERR_INVALID_ARG;
        }
        if (for_signing && s_signer_owns(name)) {
            continue; /* signing again replaces the previous signature */
        }
        struct aws_http_header header;
        AWS_ZERO_STRUCT(header);
        header.name = name;
        header.value = value;
        if (aws_http_message_add_header(req->message, header)) {
            s_set_crt_err(err_buf, err_cap, err_len, "header", aws_last_error());
            return BA_ERR_INVALID_ARG;
        }
    }

    if (aws_byte_buf_init_copy_from_cursor(&req->body, alloc, body)) {
        s_set_crt_err(err_buf, err_cap, err_len, "body", aws_last_error());
        return BA_ERR_INTERNAL;
    }
    req->body_cursor = aws_byte_cursor_from_buf(&req->body);
    req->body_stream = aws_input_stream_new_from_cursor(alloc, &req->body_cursor);
    if (req->body_stream == NULL) {
        s_set_crt_err(err_buf, err_cap, err_len, "body stream", aws_last_error());
        return BA_ERR_INTERNAL;
    }
    aws_http_message_set_body_stream(req->message, req->body_stream);
    return BA_OK;
}

/*
 * For the shim's own checks, like blood_aws_runtime_pool_count: the copies of a request (its
 * headers and its body) that calls hold at this moment. A call that has returned holds none,
 * however it ended, and whatever the CRT still owes it: at once where it never had a connection,
 * and otherwise when the callback that ended its exchange has returned, which is a moment later.
 */
size_t blood_aws_requests_held(void) {
    return aws_atomic_load_int(&s_requests_held);
}

static uint32_t s_port_of(const struct aws_uri *uri, bool tls) {
    return uri->port != 0 ? uri->port : (tls ? 443u : 80u);
}

/* ------------------------------------------------------------------------------------------ */
/* Waking a caller that waits on a descriptor                                                   */
/* ------------------------------------------------------------------------------------------ */

/*
 * A descriptor that becomes readable, and stays so, once s_wake_signal was called: what a caller
 * hands to epoll or kqueue instead of waiting inside a C call. On Linux it is an eventfd. On
 * macOS it is a pipe, and `write_fd` is the end that is written to.
 */
struct ba_wake {
    int read_fd;  /* -1 when there is none */
    int write_fd; /* on Linux the same descriptor */
};

static void s_wake_none(struct ba_wake *wake) {
    wake->read_fd = -1;
    wake->write_fd = -1;
}

#if defined(_WIN32)

/* Nothing here is a descriptor Blood's poller reads on Windows, where it is WSAPoll and takes
 * sockets only: a caller waits in blood_aws_http_wait. */
static bool s_wake_open(struct ba_wake *wake) {
    s_wake_none(wake);
    return false;
}

static void s_wake_signal(const struct ba_wake *wake) {
    (void)wake;
}

static void s_wake_close(struct ba_wake *wake) {
    s_wake_none(wake);
}

#else

/* False when the process has no descriptor left to give. */
static bool s_wake_open(struct ba_wake *wake) {
    s_wake_none(wake);
#if defined(__linux__)
    int fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (fd < 0) {
        return false;
    }
    wake->read_fd = fd;
    wake->write_fd = fd;
    return true;
#else
    int ends[2];
    if (pipe(ends) != 0) {
        return false;
    }
    for (int i = 0; i < 2; ++i) {
        int flags = fcntl(ends[i], F_GETFL, 0);
        if (flags < 0 || fcntl(ends[i], F_SETFL, flags | O_NONBLOCK) != 0 || fcntl(ends[i], F_SETFD, FD_CLOEXEC) != 0) {
            close(ends[0]);
            close(ends[1]);
            return false;
        }
    }
    wake->read_fd = ends[0];
    wake->write_fd = ends[1];
    return true;
#endif
}

/* A call signals once at most, so the write finds room and cannot block. */
static void s_wake_signal(const struct ba_wake *wake) {
    if (wake->write_fd < 0) {
        return;
    }
#if defined(__linux__)
    uint64_t one = 1;
    const void *data = &one;
    size_t len = sizeof(one);
#else
    const void *data = "x";
    size_t len = 1;
#endif
    ssize_t n;
    do {
        n = write(wake->write_fd, data, len);
    } while (n < 0 && errno == EINTR);
}

static void s_wake_close(struct ba_wake *wake) {
    if (wake->read_fd >= 0) {
        close(wake->read_fd);
    }
    if (wake->write_fd >= 0 && wake->write_fd != wake->read_fd) {
        close(wake->write_fd);
    }
    s_wake_none(wake);
}

#endif

/* ------------------------------------------------------------------------------------------ */
/* HTTP                                                                                         */
/* ------------------------------------------------------------------------------------------ */

/*
 * One exchange. Nothing waits inside the CRT's callbacks, and nothing here waits for them
 * either: the callbacks carry the exchange forward themselves, from the connection to the last
 * byte of the response, and whoever started it waits where it likes. Blood waits on a descriptor
 * (`wake`), which costs it no worker and ends when its task is cancelled; the check program, and
 * Blood where there is no descriptor, wait in blood_aws_http_wait.
 *
 * References: the caller's, from blood_aws_http_start to blood_aws_http_drop; the acquisition
 * callback's, until it has run; the completion callback's, from the moment a request is made
 * until that callback has run, or until it is known that it never will.
 */
struct ba_http_call {
    struct aws_allocator *alloc;
    struct aws_atomic_var refs;
    struct aws_http_connection_manager *manager; /* a reference of this call's own (s_pool_for) */
    /* What the CRT sends: it reads it until the stream completes. A caller that leaves before
     * there is a connection frees it then (s_call_give_up_locked). */
    struct ba_request req;
    char host_text[BA_HOST_TEXT];
    bool proxy_from_env;
    uint64_t deadline; /* a reading of s_now_ns */

    /* Written by the response callbacks only, which all run on one event loop thread. */
    int too_large;      /* BA_TOO_LARGE_*: the limit the response went past, if any */
    bool chunked;       /* the response says its body comes in chunks, which may end in trailers */
    bool head_done;     /* the headers of the response are all here */
    int head_status;    /* the status they came with */
    bool length_known;  /* they gave the length of the body */
    uint64_t length;    /* that length */
    uint64_t body_seen; /* what came of the body so far */
    bool trailers;      /* the chunks are over: a trailer came */
    bool second;        /* and then another response began (s_second_response) */
    bool early;         /* the response was whole before the request was noted as written (s_on_stream_metrics) */

    struct aws_mutex lock; /* guards what follows */
    struct aws_condition_variable cv;
    bool over;     /* the outcome below is final: no callback writes to it again */
    bool given_up; /* the caller left before the end: nobody reads the outcome */
    bool taken;    /* the caller has the response */
    struct aws_http_connection *connection; /* this call's own, from the pool until its stream completes */
    int32_t code;
    char err[BA_MESSAGE_CAP];
    size_t err_len;
    struct ba_result *result;
    struct ba_wake wake;

    /* A connection on which this call sent nothing, on its way back to the pool (s_hand_back). */
    struct aws_channel_task hand_back;
    struct aws_http_connection *unused;

    /* A connection that this call closed at the end of its exchange, and the stream of that
     * exchange, let go of behind the closing (s_let_go). */
    struct aws_channel_task let_go;
    struct aws_http_stream *ended;
    struct aws_http_connection *closed;
};

#define BA_TOO_LARGE_BODY 1
#define BA_TOO_LARGE_HEADERS 2

static void s_http_call_release(struct ba_http_call *call) {
    if (aws_atomic_fetch_sub(&call->refs, 1) == 1) {
        struct aws_http_connection_manager *manager = call->manager;
        s_result_destroy(call->result);
        s_request_clean_up(&call->req);
        s_wake_close(&call->wake);
        aws_mutex_clean_up(&call->lock);
        aws_condition_variable_clean_up(&call->cv);
        aws_mem_release(call->alloc, call);
        /* Last: whoever held a connection of this call has handed it back by now. */
        if (manager != NULL) {
            aws_http_connection_manager_release(manager);
        }
    }
}

/* How the exchange ended, when it did not end with a response. The lock is held. */
static void s_call_fail_locked(struct ba_http_call *call, int32_t code, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    s_set_errv((uint8_t *)call->err, sizeof(call->err), &call->err_len, fmt, args);
    va_end(args);
    call->code = code;
}

/* Whoever waits is told that the outcome is there, on the condition variable and on the
 * descriptor. The lock is held, which is what keeps the descriptor open under this write
 * (blood_aws_http_drop). */
static void s_call_tell_locked(struct ba_http_call *call) {
    aws_condition_variable_notify_all(&call->cv);
    s_wake_signal(&call->wake);
}

/* The outcome is final, and whoever waits is told: the end of a call that has no connection to
 * give back. One that has gives it back between the two (s_on_stream_complete). */
static void s_call_over_locked(struct ba_http_call *call) {
    call->over = true;
    s_call_tell_locked(call);
}

/*
 * Ends an exchange nobody waits for any more. The lock is held, and that matters: a connection
 * is closed only while it is still this call's. Once its stream has completed it goes back to
 * the pool, and from there to another call.
 */
static void s_call_give_up_locked(struct ba_http_call *call) {
    if (call->over || call->given_up) {
        return;
    }
    call->given_up = true;
    if (call->connection != NULL) {
        /* This ends the exchange: the stream completes at once, with an error. */
        aws_http_connection_close(call->connection);
    } else {
        /*
         * Still waiting for a connection, and nothing has read the request yet. Nothing will:
         * the callback of that wait finds that the caller has left. So the copy of the request,
         * its body with it, goes now and not when the pool gets round to this wait.
         */
        s_request_clean_up(&call->req);
    }
}

/*
 * Gives back a connection on which a call sent nothing: its caller had left before the
 * connection came, or the CRT would not write its request. On the connection's event loop
 * thread, or at once and as cancelled where its channel has shut down: the connection goes back
 * either way.
 *
 * Why from a task: the manager hands a returned connection that is still open to the next
 * waiter inside the call that returns it, and that waiter's callback is s_on_connection again.
 * A row of such calls would nest, one in the other, until the stack of the thread ends. From a
 * task of the channel each hand-over starts on a stack of its own.
 */
static void s_hand_back(struct aws_channel_task *task, void *arg, enum aws_task_status status) {
    (void)task;
    (void)status;
    struct ba_http_call *call = arg;
    aws_http_connection_manager_release_connection(call->manager, call->unused);
    /* A caller that is still there is told last, as in s_exchange_let_go: the connection is
     * back by then. Only s_on_connection, for a request that was not made, sets `over` here. */
    aws_mutex_lock(&call->lock);
    if (call->over) {
        s_call_tell_locked(call);
    }
    aws_mutex_unlock(&call->lock);
    s_http_call_release(call);
}

/* Sends `connection` back to the pool from a task of its channel, with one reference of `call`. */
static void s_hand_back_later(struct ba_http_call *call, struct aws_http_connection *connection) {
    call->unused = connection;
    aws_channel_task_init(&call->hand_back, s_hand_back, call, "blood_aws_hand_back");
    aws_channel_schedule_task_now(aws_http_connection_get_channel(connection), &call->hand_back);
}

/*
 * A peer that answers one request with two responses. The CRT reads the second into the same
 * exchange when it is there before the CRT has noted that the request was written: its status
 * replaces the first, and headers and bodies run together. Nothing of that is handed to a
 * caller. The exchange fails, and the CRT closes the connection, whose next bytes belong to
 * nobody.
 *
 * The CRT does not say where a response begins. What shows here is what a second one brings:
 *   - headers after the end of the headers where the body is not chunked (a chunked body may end
 *     in trailers, which arrive the same way);
 *   - a header that says how a body is framed, which no trailer may;
 *   - another status;
 *   - more body than content-length announced, or body after the trailers of a chunked one.
 * Not seen: a second response to a chunked first, with the same status and no such header, that
 * brings a body and no header (it reads as more chunks) or headers and no body (as trailers).
 * And a second response that is a status line and nothing else, with the status of the first,
 * which changes nothing in this exchange.
 *
 * What the CRT read behind a response can stay with the connection: after a status line without
 * headers it waits for a body that ends with the connection, takes the answer to the next request
 * for that body, and, as it is released, reads through a null pointer when such a connection goes
 * down while no request waits on it. So a connection is used again only if the CRT had noted the
 * request as written before the response ended (s_on_stream_metrics): then it read nothing behind
 * the response, and takes bytes that come with no request waiting as the end of the connection.
 * Any other is closed the moment its exchange is over (s_on_stream_complete).
 *
 * That closing does not always come first: a peer can put a status line behind the response
 * while the request is still being written, and end the connection in the very turn of the event
 * loop in which the CRT notes the request as written. Nothing here can get in front of that; it
 * is aws-c-http's to check that a request waits before it ends such a body. scripts/build-crt.sh
 * builds aws-c-http with that check (aws/crt/patches), and crt_check.c is the check of it.
 */
static int s_second_response(struct ba_http_call *call) {
    call->second = true; /* read once the stream completes */
    return aws_raise_error(AWS_ERROR_HTTP_PROTOCOL_ERROR);
}

/*
 * The CRT's own times for the exchange, handed over right before s_on_stream_complete on the
 * same thread. A time that was never taken is -1. Where the response is whole and its request was
 * never noted as written at all, the connection is going down already.
 */
static void s_on_stream_metrics(
    struct aws_http_stream *stream,
    const struct aws_http_stream_metrics *metrics,
    void *user_data) {
    (void)stream;
    struct ba_http_call *call = user_data;
    call->early = metrics->receive_end_timestamp_ns != -1 && metrics->send_end_timestamp_ns != -1 &&
                  metrics->receive_end_timestamp_ns <= metrics->send_end_timestamp_ns;
}

static bool s_frames_a_body(struct aws_byte_cursor name) {
    return aws_byte_cursor_eq_c_str_ignore_case(&name, "content-length") ||
           aws_byte_cursor_eq_c_str_ignore_case(&name, "transfer-encoding");
}

/* Whether the value of a transfer-encoding header names the chunked coding. */
static bool s_names_chunked(struct aws_byte_cursor value) {
    static const char chunked[] = "chunked";
    const size_t len = sizeof(chunked) - 1;
    for (size_t i = 0; i + len <= value.len; ++i) {
        struct aws_byte_cursor part = {.len = len, .ptr = value.ptr + i};
        if (aws_byte_cursor_eq_c_str_ignore_case(&part, chunked)) {
            return true;
        }
    }
    return false;
}

static int s_on_response_headers(
    struct aws_http_stream *stream,
    enum aws_http_header_block block,
    const struct aws_http_header *headers,
    size_t count,
    void *user_data) {

    struct ba_http_call *call = user_data;
    if (block != AWS_HTTP_HEADER_BLOCK_MAIN) {
        return AWS_OP_SUCCESS;
    }
    if (call->head_done) {
        /* Trailers, which the CRT hands over like any header, or a second response. */
        int status = 0;
        aws_http_stream_get_incoming_response_status(stream, &status);
        bool second = !call->chunked || status != call->head_status;
        for (size_t i = 0; i < count && !second; ++i) {
            second = s_frames_a_body(headers[i].name);
        }
        if (second) {
            return s_second_response(call);
        }
        call->trailers = true;
    }
    for (size_t i = 0; i < count; ++i) {
        if (!call->head_done && aws_byte_cursor_eq_c_str_ignore_case(&headers[i].name, "transfer-encoding") &&
            s_names_chunked(headers[i].value)) {
            call->chunked = true;
        }
        if (!call->head_done && aws_byte_cursor_eq_c_str_ignore_case(&headers[i].name, "content-length")) {
            struct aws_byte_cursor digits = aws_byte_cursor_trim_pred(&headers[i].value, aws_isspace);
            call->length_known = aws_byte_cursor_utf8_parse_u64(digits, &call->length) == AWS_OP_SUCCESS;
        }
        size_t pair = headers[i].name.len + headers[i].value.len + 2;
        if (pair > BA_MAX_HEADERS || call->result->headers.len > BA_MAX_HEADERS - pair) {
            call->too_large = BA_TOO_LARGE_HEADERS; /* read once the stream completes */
            return aws_raise_error(AWS_ERROR_INVALID_BUFFER_SIZE);
        }
        if (s_result_add_header(call->result, headers[i].name, headers[i].value)) {
            return AWS_OP_ERR;
        }
    }
    return AWS_OP_SUCCESS;
}

/* The end of the headers of the response: the CRT says it once for an exchange. */
static int s_on_response_head_done(struct aws_http_stream *stream, enum aws_http_header_block block, void *user_data) {
    struct ba_http_call *call = user_data;
    if (block == AWS_HTTP_HEADER_BLOCK_MAIN && !call->head_done) {
        call->head_done = true;
        aws_http_stream_get_incoming_response_status(stream, &call->head_status);
    }
    return AWS_OP_SUCCESS;
}

static int s_on_response_body(struct aws_http_stream *stream, const struct aws_byte_cursor *data, void *user_data) {
    (void)stream;
    struct ba_http_call *call = user_data;
    /* More than the headers announced, or anything after the trailers: that is another response's. */
    if (call->trailers || (call->length_known && !call->chunked && data->len > call->length - call->body_seen)) {
        return s_second_response(call);
    }
    call->body_seen += data->len;
    if (data->len > BA_MAX_BODY || call->result->body.len > BA_MAX_BODY - data->len) {
        call->too_large = BA_TOO_LARGE_BODY; /* read once the stream completes */
        return aws_raise_error(AWS_ERROR_INVALID_BUFFER_SIZE);
    }
    return aws_byte_buf_append_dynamic_secure(&call->result->body, data);
}

/*
 * Lets go of an exchange that is over: the stream, then its connection, as the CRT's own clients
 * do it. The caller is told last. Told before the connection is back, one that asks again at
 * once finds the pool without it, and the pool opens another: a handshake for nothing.
 */
static void s_exchange_let_go(
    struct ba_http_call *call,
    struct aws_http_stream *stream,
    struct aws_http_connection *connection) {

    aws_http_stream_release(stream);
    aws_http_connection_manager_release_connection(call->manager, connection);
    aws_mutex_lock(&call->lock);
    if (!call->given_up) {
        s_call_tell_locked(call);
    }
    aws_mutex_unlock(&call->lock);
    s_http_call_release(call);
}

/* The same, from a task behind the closing of the connection (s_on_stream_complete). */
static void s_let_go(struct aws_channel_task *task, void *arg, enum aws_task_status status) {
    (void)task;
    (void)status;
    struct ba_http_call *call = arg;
    s_exchange_let_go(call, call->ended, call->closed);
}

/* The end of the exchange, on the connection's event loop thread: with a whole response, or
 * with the error that ended it. */
static void s_on_stream_complete(struct aws_http_stream *stream, int error_code, void *user_data) {
    struct ba_http_call *call = user_data;
    int status = 0;
    if (error_code == 0) {
        aws_http_stream_get_incoming_response_status(stream, &status);
    }

    /* A second response that brought no header shows in its status alone. */
    bool second = call->second || (error_code == 0 && call->head_done && status != call->head_status);
    /* A response has a status. One without is what the CRT makes of bytes that it takes for the
     * body of an earlier response: no connection goes back to the pool in that state (below), so
     * nothing in the shim's checks gets here. */
    bool no_status = error_code == 0 && status == 0;

    aws_mutex_lock(&call->lock);
    struct aws_http_connection *connection = call->connection;
    call->connection = NULL; /* about to go back to the pool: no longer this call's to close */
    bool wanted = !call->given_up;
    if (wanted) {
        if (call->too_large == BA_TOO_LARGE_BODY) {
            s_call_fail_locked(call, BA_ERR_TOO_LARGE, "the response body is larger than %zu bytes", BA_MAX_BODY);
        } else if (call->too_large == BA_TOO_LARGE_HEADERS) {
            s_call_fail_locked(
                call, BA_ERR_TOO_LARGE, "the response headers are larger than %zu bytes", BA_MAX_HEADERS);
        } else if (second) {
            s_call_fail_locked(call, BA_ERR_IO, "exchange: the peer answered one request with two responses");
        } else if (no_status) {
            s_call_fail_locked(call, BA_ERR_IO, "exchange: the peer sent a response without a status line");
        } else if (error_code == 0) {
            call->result->status = (uint32_t)status;
            call->code = BA_OK;
        } else {
            s_call_fail_locked(
                call, BA_ERR_IO, "exchange: %s: %s", aws_error_name(error_code), aws_error_str(error_code));
        }
        call->over = true;
    }
    aws_mutex_unlock(&call->lock);

    if (error_code == 0 && (second || call->early || no_status)) {
        /*
         * The CRT saw nothing wrong and would keep the connection. After two responses its next
         * bytes are nobody's; after a response that was whole before its request was noted as
         * written nobody knows what the CRT read behind it; and a response without a status is
         * what it makes of bytes that it takes for an earlier body (s_second_response).
         *
         * The CRT stops reading from a connection when it gets to the closing on this thread,
         * not when the closing is asked for, and a connection that loses its last holder first
         * goes down while it still reads. So the connection is let go of from a task that runs
         * behind the closing, whichever thread asked for it first: a caller that gave up a
         * moment ago has asked from its own (s_call_give_up_locked).
         */
        aws_http_connection_close(connection);
        call->ended = stream;
        call->closed = connection;
        aws_channel_task_init(&call->let_go, s_let_go, call, "blood_aws_let_go");
        aws_channel_schedule_task_now_serialized(aws_http_connection_get_channel(connection), &call->let_go);
        return; /* the task has this callback's reference */
    }
    s_exchange_let_go(call, stream, connection);
}

/* A request the CRT will not write: asking again changes nothing, and the connection is untouched. */
static bool s_is_refused_request(int error_code) {
    return error_code == AWS_ERROR_HTTP_INVALID_HEADER_NAME || error_code == AWS_ERROR_HTTP_INVALID_HEADER_VALUE ||
           error_code == AWS_ERROR_HTTP_INVALID_HEADER_FIELD || error_code == AWS_ERROR_HTTP_INVALID_METHOD ||
           error_code == AWS_ERROR_HTTP_INVALID_PATH ||
           /* the URL the CRT writes for a forwarding proxy, which it reads back and cannot */
           error_code == AWS_ERROR_MALFORMED_INPUT_STRING;
}

/*
 * The CRT's own answer to whether a no_proxy list takes a host out of a proxy's hands. Its header
 * is not among those the CRT installs; the function is in the library.
 */
bool aws_http_host_matches_no_proxy(
    struct aws_allocator *allocator,
    struct aws_byte_cursor host,
    struct aws_string *no_proxy_str);

/* The value of one of two variables: the lowercase name counts first, and an empty value is none. */
static struct aws_string *s_env_either(struct aws_allocator *alloc, const char *lower, const char *upper) {
    struct aws_string *value = aws_get_env_nonempty(alloc, lower);
    return value != NULL ? value : aws_get_env_nonempty(alloc, upper);
}

/*
 * What the environment says about a proxy for a connection to `host`, read the way the CRT reads
 * it where a pool follows the environment: no_proxy or NO_PROXY first, which takes a host out of
 * any proxy's hands, then https_proxy or HTTPS_PROXY for TLS and http_proxy or HTTP_PROXY
 * otherwise. A proxy URL without a port makes the CRT connect to port 0, which no socket takes.
 */
enum ba_env_proxy { BA_ENV_PROXY_NONE, BA_ENV_PROXY_SET, BA_ENV_PROXY_NO_PORT };

static enum ba_env_proxy s_env_proxy(struct aws_allocator *alloc, bool tls, struct aws_byte_cursor host) {
    struct aws_string *direct = s_env_either(alloc, "no_proxy", "NO_PROXY");
    if (direct != NULL) {
        bool listed = aws_http_host_matches_no_proxy(alloc, host, direct);
        aws_string_destroy(direct);
        if (listed) {
            return BA_ENV_PROXY_NONE;
        }
    }
    struct aws_string *value =
        tls ? s_env_either(alloc, "https_proxy", "HTTPS_PROXY") : s_env_either(alloc, "http_proxy", "HTTP_PROXY");
    if (value == NULL) {
        return BA_ENV_PROXY_NONE;
    }
    enum ba_env_proxy found = BA_ENV_PROXY_SET;
    struct aws_uri proxy;
    struct aws_byte_cursor text = aws_byte_cursor_from_string(value);
    if (aws_uri_init_parse(&proxy, alloc, &text) == AWS_OP_SUCCESS) {
        if (proxy.port == 0) {
            found = BA_ENV_PROXY_NO_PORT;
        }
        aws_uri_clean_up(&proxy);
    }
    aws_string_destroy(value);
    return found;
}

/* Whether the first colon of `text` is followed by a slash. */
static bool s_colon_then_slash(struct aws_byte_cursor text) {
    const uint8_t *colon = text.len == 0 ? NULL : memchr(text.ptr, ':', text.len);
    return colon != NULL && (size_t)(colon - text.ptr) + 1 < text.len && colon[1] == '/';
}

/*
 * A connection from the pool, or the reason there is none. With a connection this runs on its
 * event loop thread; without one it can run on the thread that asked, inside
 * aws_http_connection_manager_acquire_connection.
 */
static void s_on_connection(struct aws_http_connection *connection, int error_code, void *user_data) {
    struct ba_http_call *call = user_data;

    aws_mutex_lock(&call->lock);
    if (call->given_up) {
        aws_mutex_unlock(&call->lock);
        if (connection != NULL) {
            /* The caller left while this was waited for: nobody will use the connection. It does
             * not go back from here (s_hand_back). */
            s_hand_back_later(call, connection);
            return; /* the task has this callback's reference */
        }
        s_http_call_release(call);
        return;
    }
    if (connection == NULL && error_code == AWS_ERROR_HTTP_CONNECTION_MANAGER_ACQUISITION_TIMEOUT) {
        /*
         * The pool ended this wait itself (BA_ACQUIRE_WAIT_MS), which is how the waits of callers
         * that left come to an end. This caller is still here, so it asks again. Its own deadline
         * is what bounds it.
         */
        aws_mutex_unlock(&call->lock);
        aws_http_connection_manager_acquire_connection(call->manager, s_on_connection, call);
        return; /* the new wait has this callback's reference */
    }
    if (connection == NULL || error_code != 0) {
        if (error_code == AWS_IO_SOCKET_INVALID_ADDRESS && call->proxy_from_env &&
            s_env_proxy(call->alloc, s_scheme_is_tls(&call->req.uri) == 1, call->req.uri.host_name) ==
                BA_ENV_PROXY_NO_PORT) {
            /*
             * A port that cannot be one: asking again changes nothing. A URL of a request never
             * gets here with a bad port (s_parse_url), a proxy URL can: the CRT takes one without
             * a port to mean port 0. Without such a variable the same CRT error is the system
             * saying that it has no local address or port to give right now, which passes: that
             * one is a connection error like any other.
             */
            s_call_fail_locked(
                call,
                BA_ERR_INVALID_ARG,
                "connect: %s: %s (the proxy URL in the environment names no port: write it as http://host:port)",
                aws_error_name(error_code),
                aws_error_str(error_code));
        } else {
            int shown = error_code != 0 ? error_code : AWS_ERROR_UNKNOWN;
            s_call_fail_locked(call, BA_ERR_IO, "connect: %s: %s", aws_error_name(shown), aws_error_str(shown));
        }
        s_call_over_locked(call);
        aws_mutex_unlock(&call->lock);
        if (connection != NULL) {
            aws_http_connection_manager_release_connection(call->manager, connection);
        }
        s_http_call_release(call);
        return;
    }
    call->connection = connection;
    aws_mutex_unlock(&call->lock);

    /*
     * The exchange. The caller may give up at any moment from here on and close the connection
     * under this: then the request is not made, or its stream completes with an error.
     */
    struct aws_http_make_request_options options;
    AWS_ZERO_STRUCT(options);
    options.self_size = sizeof(options);
    options.request = call->req.message;
    options.user_data = call;
    options.on_response_headers = s_on_response_headers;
    options.on_response_header_block_done = s_on_response_head_done;
    options.on_response_body = s_on_response_body;
    options.on_metrics = s_on_stream_metrics;
    options.on_complete = s_on_stream_complete;

    aws_atomic_fetch_add(&call->refs, 1); /* the completion callback's */
    struct aws_http_stream *stream = aws_http_connection_make_request(connection, &options);
    int request_error = 0;
    if (stream == NULL) {
        request_error = aws_last_error();
    } else if (aws_http_stream_activate(stream) != AWS_OP_SUCCESS) {
        request_error = aws_last_error();
    }
    if (request_error != 0) {
        /*
         * A request the CRT will not write (a header name with a space, a control byte in the
         * path, a URL it cannot put together for a proxy) never reached the connection, which
         * goes back as it is. Anything else is taken to be the connection's doing: it goes back
         * closed. Either way no stream was started, so the completion callback never runs.
         */
        bool refused = s_is_refused_request(request_error);
        if (stream != NULL) {
            aws_http_stream_release(stream);
        }
        aws_mutex_lock(&call->lock);
        call->connection = NULL;
        if (!call->given_up) {
            s_call_fail_locked(
                call,
                refused ? BA_ERR_INVALID_ARG : BA_ERR_IO,
                "request: %s: %s%s",
                aws_error_name(request_error),
                aws_error_str(request_error),
                request_error == AWS_ERROR_MALFORMED_INPUT_STRING
                    ? " (the CRT could not write this URL for a proxy: a host that is an address of IP version 6 is "
                      "one it cannot)"
                    : "");
            call->over = true;
        }
        aws_mutex_unlock(&call->lock);
        if (!refused) {
            aws_http_connection_close(connection);
        }
        /*
         * The connection does not go back from here, and the caller is told once it is back
         * (s_hand_back): a row of waiting calls with requests the CRT will not write would
         * otherwise be answered one inside the other.
         */
        s_http_call_release(call); /* the completion callback's */
        s_hand_back_later(call, connection);
        return; /* the task has this callback's reference */
    }
    s_http_call_release(call); /* this callback's */
}

static bool s_call_is_over(void *user_data) {
    return ((struct ba_http_call *)user_data)->over;
}

/*
 * Starts one exchange and returns at once: a call, or NULL with *out_code set when the request
 * cannot be sent at all. Everything the CRT needs of the request is copied, so the caller's
 * slices are its own again when this returns.
 *
 * `timeout_ms` bounds the exchange from taking a connection to the last byte of the body; 0
 * means 60 seconds. Nothing here enforces it: the caller waits until the exchange is over or
 * that time has passed (blood_aws_http_left_ns), then asks for the outcome (blood_aws_http_take),
 * and that ends an exchange that is still going.
 *
 * With `with_descriptor`, *out_fd is a descriptor that becomes readable when the exchange is
 * over, for a caller that waits with epoll or kqueue, or -1 where there is none to be had. It is
 * the call's: blood_aws_http_drop closes it. A caller without one waits in blood_aws_http_wait.
 */
static void *s_http_start(
    struct ba_runtime *rt,
    const uint8_t *method,
    size_t method_len,
    const uint8_t *url,
    size_t url_len,
    const uint8_t *headers,
    size_t headers_len,
    const uint8_t *body,
    size_t body_len,
    uint64_t timeout_ms,
    uint32_t with_descriptor,
    int32_t *out_fd,
    int32_t *out_code,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    struct ba_http_call *call = aws_mem_calloc(rt->alloc, 1, sizeof(struct ba_http_call));
    if (call == NULL) {
        s_set_err(err_buf, err_cap, err_len, "out of memory");
        *out_code = BA_ERR_INTERNAL;
        return NULL;
    }
    call->alloc = rt->alloc;
    call->proxy_from_env = rt->proxy_from_env != 0;
    call->deadline = s_now_ns() + s_timeout_ns(timeout_ms, 60000);
    s_wake_none(&call->wake);
    aws_mutex_init(&call->lock);
    aws_condition_variable_init(&call->cv);
    aws_atomic_init_int(&call->refs, 1); /* the caller's */

    int32_t code = s_request_init(
        &call->req,
        rt->alloc,
        s_cur(method, method_len),
        s_cur(url, url_len),
        s_cur(headers, headers_len),
        s_cur(body, body_len),
        false,
        err_buf,
        err_cap,
        err_len);
    if (code != BA_OK) {
        goto fail;
    }

    /*
     * A length the caller wrote has to be the body's. The CRT ends an exchange in which the two
     * differ, with part of the request on the wire, and that would read as a connection that
     * broke: one to try again, and to break again.
     */
    if (!s_lengths_agree(call->req.message, body_len)) {
        s_set_err(err_buf, err_cap, err_len, "a content-length header does not say the %zu bytes of the body", body_len);
        code = BA_ERR_INVALID_ARG;
        goto fail;
    }

    int tls = s_scheme_is_tls(&call->req.uri);
    uint32_t port = s_port_of(&call->req.uri, tls == 1);
    s_host_text(&call->req.uri, call->host_text, sizeof(call->host_text));

    /*
     * A request without TLS that goes through a proxy. Such a proxy is asked for a whole URL, and
     * to write it the CRT reads the path and query once more, as if they were one: a first colon
     * with a slash behind it is then the end of a scheme. "/a?next=http://b/c" would go out as a
     * request for "/c" on the same host, and be answered, and "/a:/b" would not go out at all.
     * Neither is sent. (The clients written by the generator never write such a colon: they
     * encode it.)
     */
    if (tls == 0 && call->proxy_from_env && s_colon_then_slash(call->req.uri.path_and_query) &&
        s_env_proxy(rt->alloc, false, call->req.uri.host_name) != BA_ENV_PROXY_NONE) {
        s_set_err(
            err_buf,
            err_cap,
            err_len,
            "through a proxy, the first colon of a path or query cannot be followed by a slash: write that colon as "
            "%%3A");
        code = BA_ERR_INVALID_ARG;
        goto fail;
    }

    /* The transport's own headers: the caller (and the signer) own everything else. */
    if (!s_header_named(call->req.message, "host")) {
        struct aws_http_header host;
        AWS_ZERO_STRUCT(host);
        host.name = aws_byte_cursor_from_c_str("host");
        host.value = aws_byte_cursor_from_c_str(call->host_text);
        aws_http_message_add_header(call->req.message, host);
    }
    char length_text[32];
    if (!s_header_named(call->req.message, "content-length") &&
        !s_header_named(call->req.message, "transfer-encoding")) {
        snprintf(length_text, sizeof(length_text), "%zu", body_len);
        struct aws_http_header length;
        AWS_ZERO_STRUCT(length);
        length.name = aws_byte_cursor_from_c_str("content-length");
        length.value = aws_byte_cursor_from_c_str(length_text);
        aws_http_message_add_header(call->req.message, length);
    }

    call->result = s_result_new(rt->alloc);
    if (call->result == NULL) {
        s_set_err(err_buf, err_cap, err_len, "out of memory");
        code = BA_ERR_INTERNAL;
        goto fail;
    }
    call->manager = s_pool_for(rt, &call->req.uri, tls == 1, port);
    if (call->manager == NULL) {
        s_set_crt_err(err_buf, err_cap, err_len, "connection pool", aws_last_error());
        code = BA_ERR_INTERNAL;
        goto fail;
    }
    if (with_descriptor != 0 && out_fd != NULL && s_wake_open(&call->wake)) {
        *out_fd = (int32_t)call->wake.read_fd;
    }

    aws_atomic_fetch_add(&call->refs, 1); /* the acquisition callback's */
    aws_http_connection_manager_acquire_connection(call->manager, s_on_connection, call);
    *out_code = BA_OK;
    return call;

fail:
    s_http_call_release(call);
    *out_code = code;
    return NULL;
}

void *blood_aws_http_start(
    uint64_t runtime,
    const uint8_t *method,
    size_t method_len,
    const uint8_t *url,
    size_t url_len,
    const uint8_t *headers,
    size_t headers_len,
    const uint8_t *body,
    size_t body_len,
    uint64_t timeout_ms,
    uint32_t with_descriptor,
    int32_t *out_fd,
    int32_t *out_code,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    s_set_err(err_buf, err_cap, err_len, "%s", "");
    if (out_fd != NULL) {
        *out_fd = -1;
    }
    if (out_code == NULL) {
        return NULL;
    }
    struct ba_open *open = s_enter(runtime);
    if (open == NULL) {
        s_set_err(err_buf, err_cap, err_len, "%s", BA_CLOSED_TEXT);
        *out_code = BA_ERR_CLOSED;
        return NULL;
    }
    /* The call that comes back needs the runtime no more: it holds its pool itself. */
    void *call = s_http_start(
        open->rt,
        method,
        method_len,
        url,
        url_len,
        headers,
        headers_len,
        body,
        body_len,
        timeout_ms,
        with_descriptor,
        out_fd,
        out_code,
        err_buf,
        err_cap,
        err_len);
    s_leave(open);
    return call;
}

/* Nanoseconds until the deadline of a call, on the clock it was taken from; 0 once it has passed. */
uint64_t blood_aws_http_left_ns(const void *handle) {
    const struct ba_http_call *call = handle;
    if (call == NULL) {
        return 0;
    }
    int64_t left = s_left_ns(call->deadline);
    return left <= 0 ? 0 : (uint64_t)left;
}

/*
 * The wait of a caller that has no descriptor to wait on: blocks until the exchange is over or
 * its deadline has passed, and returns 1. With `slice_ms`, it also comes back when that time
 * has gone by, with 0: a caller that can be cancelled looks whether it was, and waits again. A
 * `slice_ms` of 0 waits to the end.
 */
uint32_t blood_aws_http_wait(void *handle, uint64_t slice_ms) {
    struct ba_http_call *call = handle;
    if (call == NULL) {
        return 1;
    }
    uint64_t until = call->deadline;
    if (slice_ms != 0) {
        uint64_t slice_end = s_now_ns() + s_timeout_ns(slice_ms, slice_ms);
        if (slice_end < until) {
            until = slice_end;
        }
    }
    aws_mutex_lock(&call->lock);
    bool over = s_wait_until(&call->cv, &call->lock, until, s_call_is_over, call);
    aws_mutex_unlock(&call->lock);
    return over || s_left_ns(call->deadline) <= 0 ? 1 : 0;
}

/*
 * The outcome of a call: its whole response, for blood_aws_result_free to release, or NULL with
 * *out_code set.
 *
 * An exchange that is not over ends here: the connection is closed, and nothing waits for the
 * CRT to have noticed. When the caller's time is up the code is BA_ERR_TIMEOUT. When it is not,
 * the caller is no longer wanted itself (a task that was cancelled), and the code is
 * BA_ERR_CANCELLED: a timeout is worth another try, and this is not. A response whose last byte
 * came in before this was called is handed over whole, however late it is.
 */
void *blood_aws_http_take(void *handle, int32_t *out_code, uint8_t *err_buf, size_t err_cap, size_t *err_len) {
    struct ba_http_call *call = handle;
    s_set_err(err_buf, err_cap, err_len, "%s", "");
    if (call == NULL || out_code == NULL) {
        if (out_code != NULL) {
            *out_code = BA_ERR_INVALID_ARG;
        }
        return NULL;
    }

    struct ba_result *out = NULL;
    aws_mutex_lock(&call->lock);
    if (!call->over) {
        bool connecting = call->connection == NULL;
        bool late = s_left_ns(call->deadline) <= 0;
        s_call_give_up_locked(call);
        *out_code = BA_ERR_TIMEOUT;
        if (!late) {
            s_set_err(err_buf, err_cap, err_len, "cancelled before the response came");
            *out_code = BA_ERR_CANCELLED;
        } else if (connecting) {
            s_set_err(
                err_buf,
                err_cap,
                err_len,
                "timed out waiting for a connection to %s (connecting, the TLS handshake, or every pooled connection busy)",
                call->host_text);
        } else {
            s_set_err(err_buf, err_cap, err_len, "timed out waiting for the response");
        }
    } else if (call->code != BA_OK) {
        s_set_err(err_buf, err_cap, err_len, "%.*s", (int)call->err_len, call->err);
        *out_code = call->code;
    } else if (call->taken) {
        s_set_err(err_buf, err_cap, err_len, "the response of this call was taken before");
        *out_code = BA_ERR_INVALID_ARG;
    } else {
        out = call->result;
        call->result = NULL;
        call->taken = true;
        *out_code = BA_OK;
    }
    aws_mutex_unlock(&call->lock);
    return out;
}

/*
 * The end of a call, whatever became of it: an exchange that is still going is ended, the
 * descriptor is closed and the caller's reference is gone. The handle is not to be used again.
 */
void blood_aws_http_drop(void *handle) {
    struct ba_http_call *call = handle;
    if (call == NULL) {
        return;
    }
    aws_mutex_lock(&call->lock);
    s_call_give_up_locked(call);
    /* Under the lock: no callback writes to a descriptor that was closed, or to whatever the
     * process opened next under its number. */
    s_wake_close(&call->wake);
    aws_mutex_unlock(&call->lock);
    s_http_call_release(call);
}

/* ------------------------------------------------------------------------------------------ */
/* Credentials                                                                                  */
/* ------------------------------------------------------------------------------------------ */

/*
 * The default chain: environment, profile files, web identity, the container endpoint, IMDS. NULL
 * with an error raised.
 *
 * What the chain fetches itself (from STS, from the container endpoint, from IMDS) follows the
 * proxy variables exactly when the runtime's requests do; left unset, the chain would connect
 * directly whatever the environment says. The CRT copies the setting while it builds each
 * provider, so it can live on this stack.
 */
static struct aws_credentials_provider *s_provider(struct ba_runtime *rt) {
    aws_mutex_lock(&rt->lock);
    if (rt->provider == NULL) {
        struct proxy_env_var_settings proxy_env;
        AWS_ZERO_STRUCT(proxy_env);
        proxy_env.env_var_type = rt->proxy_from_env ? AWS_HPEV_ENABLE : AWS_HPEV_DISABLE;

        struct aws_credentials_provider_chain_default_options options;
        AWS_ZERO_STRUCT(options);
        options.bootstrap = rt->bootstrap;
        options.tls_ctx = rt->tls_ctx;
        options.proxy_ev_settings = &proxy_env;
        rt->provider = aws_credentials_provider_new_chain_default(rt->alloc, &options);
    }
    struct aws_credentials_provider *provider = rt->provider;
    aws_mutex_unlock(&rt->lock);
    return provider;
}

struct ba_creds_call {
    struct aws_allocator *alloc;
    struct aws_atomic_var refs;
    struct aws_mutex lock;
    struct aws_condition_variable cv;
    bool done;
    int error_code;
    struct aws_credentials *credentials;
};

static void s_creds_call_release(struct ba_creds_call *call) {
    if (aws_atomic_fetch_sub(&call->refs, 1) == 1) {
        if (call->credentials != NULL) {
            aws_credentials_release(call->credentials);
        }
        aws_mutex_clean_up(&call->lock);
        aws_condition_variable_clean_up(&call->cv);
        aws_mem_release(call->alloc, call);
    }
}

static void s_on_credentials(struct aws_credentials *credentials, int error_code, void *user_data) {
    struct ba_creds_call *call = user_data;
    aws_mutex_lock(&call->lock);
    if (credentials != NULL) {
        aws_credentials_acquire(credentials);
        call->credentials = credentials;
    }
    call->error_code = error_code;
    call->done = true;
    aws_condition_variable_notify_all(&call->cv);
    aws_mutex_unlock(&call->lock);
    s_creds_call_release(call);
}

static bool s_creds_done(void *user_data) {
    return ((struct ba_creds_call *)user_data)->done;
}

static int32_t s_copy_field(struct aws_byte_cursor value, uint8_t *out, size_t out_cap, size_t *out_len) {
    if (out_len == NULL || value.len > out_cap) {
        return BA_ERR_INTERNAL;
    }
    if (value.len > 0 && out != NULL) {
        memcpy(out, value.ptr, value.len);
    }
    *out_len = value.len;
    return BA_OK;
}

/*
 * The credentials of the default chain, waited for until `deadline`. BA_OK puts a reference in
 * *out, which the caller releases. Anything else comes with its message: BA_ERR_TIMEOUT with
 * `timeout_text`, BA_ERR_CREDENTIALS with the CRT's reason, BA_ERR_INTERNAL when memory ran out.
 *
 * A wait that runs out leaves the small ba_creds_call behind and nothing else: the chain's late
 * answer, if one ever comes, lets it go.
 */
static int32_t s_resolve(
    struct ba_runtime *rt,
    uint64_t deadline,
    const char *timeout_text,
    struct aws_credentials **out,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    *out = NULL;
    struct aws_credentials_provider *provider = s_provider(rt);
    if (provider == NULL) {
        s_set_crt_err(err_buf, err_cap, err_len, "credential chain", aws_last_error());
        return BA_ERR_CREDENTIALS;
    }
    struct ba_creds_call *call = aws_mem_calloc(rt->alloc, 1, sizeof(struct ba_creds_call));
    if (call == NULL) {
        s_set_err(err_buf, err_cap, err_len, "out of memory");
        return BA_ERR_INTERNAL;
    }
    call->alloc = rt->alloc;
    aws_mutex_init(&call->lock);
    aws_condition_variable_init(&call->cv);
    aws_atomic_init_int(&call->refs, 2);

    if (aws_credentials_provider_get_credentials(provider, s_on_credentials, call) != AWS_OP_SUCCESS) {
        s_set_crt_err(err_buf, err_cap, err_len, "credentials", aws_last_error());
        s_creds_call_release(call); /* the callback's reference: it will never run */
        s_creds_call_release(call);
        return BA_ERR_CREDENTIALS;
    }

    int32_t code = BA_OK;
    aws_mutex_lock(&call->lock);
    if (!s_wait_until(&call->cv, &call->lock, deadline, s_creds_done, call)) {
        /* The callback still holds its reference: it finds nobody waiting and lets go. */
        s_set_err(err_buf, err_cap, err_len, "%s", timeout_text);
        code = BA_ERR_TIMEOUT;
    } else if (call->credentials == NULL) {
        s_set_crt_err(
            err_buf, err_cap, err_len, "no credentials", call->error_code != 0 ? call->error_code : AWS_AUTH_CREDENTIALS_PROVIDER_INVALID_ENVIRONMENT);
        code = BA_ERR_CREDENTIALS;
    } else {
        *out = call->credentials;
        aws_credentials_acquire(*out);
    }
    aws_mutex_unlock(&call->lock);
    s_creds_call_release(call);
    return code;
}

/* Resolves credentials through the default chain and copies them out. `timeout_ms`: 0 means 30 seconds. */
int32_t blood_aws_credentials_get(
    uint64_t runtime,
    uint64_t timeout_ms,
    uint8_t *access_key,
    size_t access_key_cap,
    size_t *access_key_len,
    uint8_t *secret_key,
    size_t secret_key_cap,
    size_t *secret_key_len,
    uint8_t *token,
    size_t token_cap,
    size_t *token_len,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    s_set_err(err_buf, err_cap, err_len, "%s", "");
    struct ba_open *open = s_enter(runtime);
    if (open == NULL) {
        s_set_err(err_buf, err_cap, err_len, "%s", BA_CLOSED_TEXT);
        return BA_ERR_CLOSED;
    }
    uint64_t deadline = s_now_ns() + s_timeout_ns(timeout_ms, 30000);
    struct aws_credentials *credentials = NULL;
    int32_t code =
        s_resolve(open->rt, deadline, "timed out resolving credentials", &credentials, err_buf, err_cap, err_len);
    s_leave(open);
    if (code != BA_OK) {
        return code;
    }
    if (s_copy_field(aws_credentials_get_access_key_id(credentials), access_key, access_key_cap, access_key_len) ||
        s_copy_field(aws_credentials_get_secret_access_key(credentials), secret_key, secret_key_cap, secret_key_len) ||
        s_copy_field(aws_credentials_get_session_token(credentials), token, token_cap, token_len)) {
        s_set_err(err_buf, err_cap, err_len, "a credential is longer than its buffer");
        code = BA_ERR_INTERNAL;
    }
    aws_credentials_release(credentials);
    return code;
}

/* ------------------------------------------------------------------------------------------ */
/* Signing                                                                                      */
/* ------------------------------------------------------------------------------------------ */

struct ba_sign_call {
    struct aws_allocator *alloc;
    struct aws_atomic_var refs;
    struct aws_mutex lock;
    struct aws_condition_variable cv;
    struct ba_request req;
    struct aws_signable *signable;
    bool done;
    bool abandoned;
    int error_code;
};

static void s_sign_call_release(struct ba_sign_call *call) {
    if (aws_atomic_fetch_sub(&call->refs, 1) == 1) {
        if (call->signable != NULL) {
            aws_signable_destroy(call->signable);
        }
        s_request_clean_up(&call->req);
        aws_mutex_clean_up(&call->lock);
        aws_condition_variable_clean_up(&call->cv);
        aws_mem_release(call->alloc, call);
    }
}

static void s_on_signed(struct aws_signing_result *result, int error_code, void *user_data) {
    struct ba_sign_call *call = user_data;
    aws_mutex_lock(&call->lock);
    if (!call->abandoned) {
        if (error_code == 0 && result != NULL) {
            if (aws_apply_signing_result_to_http_request(call->req.message, call->alloc, result)) {
                error_code = aws_last_error();
            }
        } else if (error_code == 0) {
            error_code = AWS_ERROR_UNKNOWN;
        }
        call->error_code = error_code;
        call->done = true;
        aws_condition_variable_notify_all(&call->cv);
    }
    aws_mutex_unlock(&call->lock);
    s_sign_call_release(call);
}

static bool s_sign_done(void *user_data) {
    return ((struct ba_sign_call *)user_data)->done;
}

/* True when a failed signing is a failure to obtain credentials, not a bad request or config. */
static bool s_is_credentials_error(int code) {
    switch (code) {
        case AWS_AUTH_SIGNING_UNSUPPORTED_ALGORITHM:
        case AWS_AUTH_SIGNING_MISMATCHED_CONFIGURATION:
        case AWS_AUTH_SIGNING_ILLEGAL_REQUEST_QUERY_PARAM:
        case AWS_AUTH_SIGNING_ILLEGAL_REQUEST_HEADER:
        case AWS_AUTH_SIGNING_INVALID_CONFIGURATION:
        case AWS_AUTH_SIGNING_UNSUPPORTED_SIGNATURE_TYPE:
        case AWS_AUTH_SIGNING_MISSING_PREVIOUS_SIGNATURE:
        case AWS_AUTH_CANONICAL_REQUEST_MISMATCH:
        case AWS_AUTH_SIGV4A_SIGNATURE_VALIDATION_FAILURE:
            return false;
        default:
            return code >= AWS_AUTH_SIGNING_UNSUPPORTED_ALGORITHM && code <= AWS_AUTH_ERROR_END_RANGE;
    }
}

/* Whether requests under this signing name are signed the way Amazon S3 wants: the path as it
 * is sent, neither encoded again nor normalized, and the hash of the body in a header of its
 * own. Mirrors aws.sigv4.signs_like_s3. */
static bool s_signs_like_s3(const uint8_t *name, size_t len) {
    static const char *const names[] = {"s3", "s3express", "s3-outposts", "s3-object-lambda"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strlen(names[i]) == len && memcmp(names[i], name, len) == 0) {
            return true;
        }
    }
    return false;
}

/*
 * The CRT leaves the headers that a hop may rewrite out of a signature, and means to leave out
 * both Connection and Expect. In aws-c-auth 1.2.1 the two names share one static variable, so the
 * entry made for Connection reads as Expect: Expect is left out, and Connection is signed. A proxy
 * that rewrites Connection then breaks the signature, and aws.sigv4 leaves both out, so this
 * leaves Connection out too.
 */
static bool s_should_sign(const struct aws_byte_cursor *name, void *user_data) {
    (void)user_data;
    return !aws_byte_cursor_eq_c_str_ignore_case(name, "connection");
}

/*
 * Signs a request with Signature Version 4 and returns every header of the signed request
 * (blood_aws_result_copy_headers), or NULL with *out_code set.
 *
 * With an empty access key the runtime's default credential chain supplies the credentials, and
 * the secret key never leaves C. (The access key id and the session token do, as in any signed
 * request: inside Authorization and as X-Amz-Security-Token.) Otherwise the given access key,
 * secret key and optional session token sign. `timeout_ms` bounds the wait for the chain; 0 means
 * 30 seconds.
 *
 * A request to Amazon S3 (s_signs_like_s3) also gets the header x-amz-content-sha256.
 */
static void *s_sign(
    struct ba_runtime *rt,
    const uint8_t *method,
    size_t method_len,
    const uint8_t *url,
    size_t url_len,
    const uint8_t *headers,
    size_t headers_len,
    const uint8_t *body,
    size_t body_len,
    const uint8_t *signing_region,
    size_t signing_region_len,
    const uint8_t *signing_name,
    size_t signing_name_len,
    uint64_t epoch_ms,
    const uint8_t *access_key,
    size_t access_key_len,
    const uint8_t *secret_key,
    size_t secret_key_len,
    const uint8_t *token,
    size_t token_len,
    uint64_t timeout_ms,
    int32_t *out_code,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    if (signing_region_len == 0 || signing_name_len == 0) {
        s_set_err(err_buf, err_cap, err_len, "the signing region and name must not be empty");
        *out_code = BA_ERR_INVALID_ARG;
        return NULL;
    }
    uint64_t deadline = s_now_ns() + s_timeout_ns(timeout_ms, 30000);

    struct ba_sign_call *call = aws_mem_calloc(rt->alloc, 1, sizeof(struct ba_sign_call));
    if (call == NULL) {
        s_set_err(err_buf, err_cap, err_len, "out of memory");
        *out_code = BA_ERR_INTERNAL;
        return NULL;
    }
    call->alloc = rt->alloc;
    aws_mutex_init(&call->lock);
    aws_condition_variable_init(&call->cv);
    aws_atomic_init_int(&call->refs, 1);

    int32_t code = s_request_init(
        &call->req,
        rt->alloc,
        s_cur(method, method_len),
        s_cur(url, url_len),
        s_cur(headers, headers_len),
        s_cur(body, body_len),
        true,
        err_buf,
        err_cap,
        err_len);
    struct ba_result *out = NULL;
    struct aws_credentials *fixed = NULL;
    if (code != BA_OK) {
        goto done;
    }
    if (!s_header_named(call->req.message, "host")) {
        char host_text[BA_HOST_TEXT];
        s_host_text(&call->req.uri, host_text, sizeof(host_text));
        struct aws_http_header host;
        AWS_ZERO_STRUCT(host);
        host.name = aws_byte_cursor_from_c_str("host");
        host.value = aws_byte_cursor_from_c_str(host_text);
        if (aws_http_message_add_header(call->req.message, host)) {
            s_set_crt_err(err_buf, err_cap, err_len, "host header", aws_last_error());
            code = BA_ERR_INVALID_ARG;
            goto done;
        }
    }
    call->signable = aws_signable_new_http_request(rt->alloc, call->req.message);
    if (call->signable == NULL) {
        s_set_crt_err(err_buf, err_cap, err_len, "signable", aws_last_error());
        code = BA_ERR_SIGNING;
        goto done;
    }

    struct aws_signing_config_aws config;
    AWS_ZERO_STRUCT(config);
    config.config_type = AWS_SIGNING_CONFIG_AWS;
    config.algorithm = AWS_SIGNING_ALGORITHM_V4;
    config.signature_type = AWS_ST_HTTP_REQUEST_HEADERS;
    config.region = s_cur(signing_region, signing_region_len);
    config.service = s_cur(signing_name, signing_name_len);
    aws_date_time_init_epoch_millis(&config.date, epoch_ms);
    const bool like_s3 = s_signs_like_s3(signing_name, signing_name_len);
    config.flags.use_double_uri_encode = like_s3 ? 0 : 1;
    config.flags.should_normalize_uri_path = like_s3 ? 0 : 1;
    config.signed_body_header = like_s3 ? AWS_SBHT_X_AMZ_CONTENT_SHA256 : AWS_SBHT_NONE;
    config.should_sign_header = s_should_sign;

    if (access_key_len > 0) {
        fixed = aws_credentials_new(
            rt->alloc,
            s_cur(access_key, access_key_len),
            s_cur(secret_key, secret_key_len),
            s_cur(token, token_len),
            UINT64_MAX);
        if (fixed == NULL) {
            s_set_crt_err(err_buf, err_cap, err_len, "credentials", aws_last_error());
            code = BA_ERR_CREDENTIALS;
            goto done;
        }
        config.credentials = fixed;
    } else {
        /*
         * The chain's credentials first, in a wait that holds nothing of this request: a chain
         * that never answers then keeps a few bytes, and not this call with its copy of the
         * body. The secret key still never leaves C.
         */
        code = s_resolve(rt, deadline, "timed out resolving credentials for signing", &fixed, err_buf, err_cap, err_len);
        if (code != BA_OK) {
            goto done;
        }
        config.credentials = fixed;
    }

    /* With credentials in hand the CRT signs before it returns, on this thread. */
    aws_atomic_fetch_add(&call->refs, 1); /* the completion callback */
    if (aws_sign_request_aws(
            rt->alloc, call->signable, (const struct aws_signing_config_base *)&config, s_on_signed, call) !=
        AWS_OP_SUCCESS) {
        s_set_crt_err(err_buf, err_cap, err_len, "signing", aws_last_error());
        s_sign_call_release(call); /* the callback's reference: it will never run */
        code = BA_ERR_SIGNING;
        goto done;
    }

    /* So this wait is over before it starts. It stays for a CRT that would sign later: the call
     * is counted, and a callback that came after its caller had left would find it. */
    aws_mutex_lock(&call->lock);
    if (!s_wait_until(&call->cv, &call->lock, deadline, s_sign_done, call)) {
        call->abandoned = true;
        aws_mutex_unlock(&call->lock);
        s_set_err(err_buf, err_cap, err_len, "timed out signing");
        code = BA_ERR_TIMEOUT;
        goto done;
    }
    int sign_error = call->error_code;
    aws_mutex_unlock(&call->lock);
    if (sign_error != 0) {
        s_set_crt_err(err_buf, err_cap, err_len, "signing", sign_error);
        code = s_is_credentials_error(sign_error) ? BA_ERR_CREDENTIALS : BA_ERR_SIGNING;
        goto done;
    }

    out = s_result_new(rt->alloc);
    if (out == NULL) {
        s_set_err(err_buf, err_cap, err_len, "out of memory");
        code = BA_ERR_INTERNAL;
        goto done;
    }
    size_t count = aws_http_message_get_header_count(call->req.message);
    for (size_t i = 0; i < count; ++i) {
        struct aws_http_header header;
        if (aws_http_message_get_header(call->req.message, &header, i) != AWS_OP_SUCCESS ||
            s_result_add_header(out, header.name, header.value) != AWS_OP_SUCCESS) {
            s_result_destroy(out);
            out = NULL;
            s_set_err(err_buf, err_cap, err_len, "out of memory");
            code = BA_ERR_INTERNAL;
            goto done;
        }
    }

done:
    if (fixed != NULL) {
        aws_credentials_release(fixed);
    }
    s_sign_call_release(call);
    *out_code = code;
    return out;
}

void *blood_aws_sign(
    uint64_t runtime,
    const uint8_t *method,
    size_t method_len,
    const uint8_t *url,
    size_t url_len,
    const uint8_t *headers,
    size_t headers_len,
    const uint8_t *body,
    size_t body_len,
    const uint8_t *signing_region,
    size_t signing_region_len,
    const uint8_t *signing_name,
    size_t signing_name_len,
    uint64_t epoch_ms,
    const uint8_t *access_key,
    size_t access_key_len,
    const uint8_t *secret_key,
    size_t secret_key_len,
    const uint8_t *token,
    size_t token_len,
    uint64_t timeout_ms,
    int32_t *out_code,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    s_set_err(err_buf, err_cap, err_len, "%s", "");
    if (out_code == NULL) {
        return NULL;
    }
    struct ba_open *open = s_enter(runtime);
    if (open == NULL) {
        s_set_err(err_buf, err_cap, err_len, "%s", BA_CLOSED_TEXT);
        *out_code = BA_ERR_CLOSED;
        return NULL;
    }
    void *result = s_sign(
        open->rt,
        method,
        method_len,
        url,
        url_len,
        headers,
        headers_len,
        body,
        body_len,
        signing_region,
        signing_region_len,
        signing_name,
        signing_name_len,
        epoch_ms,
        access_key,
        access_key_len,
        secret_key,
        secret_key_len,
        token,
        token_len,
        timeout_ms,
        out_code,
        err_buf,
        err_cap,
        err_len);
    s_leave(open);
    return result;
}

/* ------------------------------------------------------------------------------------------ */
/* The text of a CRT error                                                                      */
/* ------------------------------------------------------------------------------------------ */

/* Writes "AWS_ERROR_NAME: description" of a CRT error code; lets a test prove the link. */
size_t blood_aws_error_text(int32_t code, uint8_t *out, size_t out_cap) {
    aws_mutex_lock(&s_init_lock);
    s_init_locked(aws_default_allocator());
    aws_mutex_unlock(&s_init_lock);
    size_t len = 0;
    s_set_err(out, out_cap, &len, "%s: %s", aws_error_name(code), aws_error_str(code));
    return len;
}
