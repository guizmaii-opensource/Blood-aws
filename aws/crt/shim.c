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
 * A response is handed over whole, or, where the request asked for that and the response is a
 * success, as a stream: its head first (blood_aws_http_open), then its body piece by piece as the
 * caller asks for it (blood_aws_stream_read). What the caller has not asked for stays on the
 * wire: no more than BA_STREAM_WINDOW bytes of a streamed body wait in this file.
 *
 * Conventions:
 *   - (ptr, len) pairs are byte slices; they are never NUL-terminated and may be (NULL, 0).
 *   - Header lists cross as one blob of "name\nvalue\n" pairs.
 *   - A failing call returns NULL (or a negative code), writes a BA_* code where there is an
 *     out_code, and writes a message of at most err_cap bytes into err_buf / *err_len.
 *   - A context shared with a CRT callback is reference counted, so a caller that gives up at
 *     its deadline never frees memory a late callback still writes to.
 *   - A runtime is named by a number, never by its address: a call that comes after
 *     blood_aws_runtime_free is refused with BA_ERR_CLOSED and touches nothing. An open stream
 *     is named by a number for the same reason.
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
#include <aws/cal/ecc.h>
#include <aws/cal/hash.h>
#include <aws/common/atomics.h>
#include <aws/common/byte_buf.h>
#include <aws/common/clock.h>
#include <aws/common/condition_variable.h>
#include <aws/common/date_time.h>
#include <aws/common/device_random.h>
#include <aws/common/encoding.h>
#include <aws/common/environment.h>
#include <aws/common/error.h>
#include <aws/common/file.h>
#include <aws/common/json.h>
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
#include <aws/sdkutils/aws_profile.h>

#include <stdarg.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#else
/* For the cache file of an IAM Identity Center session: its time of writing, and a new one put in
 * its place (s_file_stamp, s_write_private_file). */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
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

/* Two answers that are neither a success nor a failure. */
#define BA_NOT_A_STREAM 1 /* blood_aws_http_open: there is no stream to open; blood_aws_http_take says what there is */
#define BA_PENDING 2      /* blood_aws_stream_read: nothing came since the last piece; wait, and ask again */
#define BA_ANSWERED 3     /* blood_aws_exchange_write: the exchange is over before its body; ask for the answer */

/* What `streamed` says of an exchange (blood_aws_http_start, blood_aws_exchange_begin): bits. */
#define BA_HOW_STREAMED 1u /* a response that is a success is wanted as a stream */
#define BA_HOW_HTTP2 2u    /* the exchange is one of HTTP/2, or fails: no other version is settled for */

/*
 * Five limits. scripts/check-shim.sh builds the shim and its check program with smaller ones, so
 * that going past them takes kilobytes, a handful of servers and a fraction of a second.
 */

/* A response that is handed over whole and is larger than this is refused instead of buffered. A
 * streamed one has no such limit: it is never held whole. */
#ifndef BA_MAX_BODY
#define BA_MAX_BODY ((size_t)1 << 30)
#endif

/* How much of a streamed body waits here for its caller. The peer is not read from beyond that
 * (and beyond what the CRT holds for the connection, which is as much again at most), so a caller
 * that reads slowly slows the peer down instead of filling memory.
 *
 * That is the body, and not what frames it. The CRT's decoder gathers a line until it has all
 * of it, with no limit of its own, and hands nothing of it over before: the size of a chunk
 * with an extension that never ends, or a trailer that never ends, grows there and counts
 * against nothing here. For a response that is handed over whole the time of the request ends
 * that. For a stream nothing does but its closing. */
#ifndef BA_STREAM_WINDOW
#define BA_STREAM_WINDOW ((size_t)256 * 1024)
#endif

/* The headers of one response, all together: the CRT's HTTP/1 decoder sets no limit of its own. */
#ifndef BA_MAX_HEADERS
#define BA_MAX_HEADERS ((size_t)1 << 20)
#endif

/* Connection pools a runtime keeps. Each scheme, host and port has up to two, one for the calls
 * that are answered whole and one for those that may be answered as a stream: past that many, the
 * one that was asked for longest ago is given up. */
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

/*
 * For scripts/check-shim.sh alone, and 0 in every other build: how long the end of an exchange
 * keeps its event loop thread before it goes back into the CRT, which then has the rest of what
 * it was doing still ahead of it. The caller is on its way by then, and its next call finds the
 * pool as that moment left it: with this, the checks see what otherwise shows once in many runs,
 * on a machine whose threads are not given their turn at once.
 */
#ifndef BA_CHECK_HOLD_MS
#define BA_CHECK_HOLD_MS 0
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
    struct aws_string *key; /* "https://host:443", or "https://host:443 streamed" */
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
    uint64_t id;    /* the number it is open under: a request the runtime makes itself is started with it */
    int chain_kind; /* BA_CHAIN_*: what `provider` was built as */
    /* The token of an IAM Identity Center session, and its renewal: one at a time for a runtime. */
    struct aws_mutex sso_lock; /* guards every field below */
    struct aws_condition_variable sso_cv;
    bool sso_refreshing;
    uint64_t sso_next_attempt_ns; /* a reading of s_now_ns: no renewal is tried before it */
    char sso_last_failure[160];   /* why the last renewal failed, for whoever is refused meanwhile */
    uint64_t sso_generation;      /* counts the times the token was seen to have changed */
    uint64_t sso_asked_again;     /* counts the times the chain was asked once more (s_resolve) */
    struct ba_sso_state *sso_state; /* the session and its token as last read, made on first use */
    /* blood_aws_sso_look_in: where the session and its token are looked for, NULL for the usual place. */
    struct aws_string *sso_config_file;
    struct aws_string *sso_profile;
    struct aws_string *sso_cache_dir;
    struct aws_string *sso_oidc_url;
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
    rt->id = entry->id;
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

/* What a runtime keeps of an IAM Identity Center session: defined with the rest of it, below. */
struct ba_sso_state;
static void s_sso_state_destroy(struct aws_allocator *alloc, struct ba_sso_state *state);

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
    s_sso_state_destroy(rt->alloc, rt->sso_state);
    aws_string_destroy(rt->sso_config_file);
    aws_string_destroy(rt->sso_profile);
    aws_string_destroy(rt->sso_cache_dir);
    aws_string_destroy(rt->sso_oidc_url);
    aws_mutex_clean_up(&rt->sso_lock);
    aws_condition_variable_clean_up(&rt->sso_cv);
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

/* Ends every stream that is open on a runtime (below, with the streams). */
static void s_streams_end_all(uint64_t runtime);

/*
 * Closes a runtime: every pooled connection goes, and the CRT's threads are waited for
 * (BA_STOP_WAIT_NS). A number that names no open runtime, one that was closed before included,
 * does nothing.
 *
 * A call that holds the runtime at this moment (one that is signing, resolving credentials or
 * starting a request on another thread) is waited for first, for as long as its own deadline
 * lets it run. An exchange that was started and is not over needs the runtime no more: it goes
 * on to its own end. A stream that is still open is ended: nothing bounds how long its reader
 * would hold it, and with it a connection and the threads of this runtime.
 *
 * One exchange does neither: a streamed call whose head has come, that nobody has opened or
 * dropped yet, and whose body is larger than BA_STREAM_WINDOW. It is no open stream, and it
 * cannot go on, because nobody takes its body. Its connection, and with it this function, wait
 * for the caller to open it or drop it, for BA_STOP_WAIT_NS at most. The binding does one of
 * the two as soon as it is told of the head.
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

    /* Nobody can open a stream on this runtime any more (blood_aws_http_open holds it while it
     * does), so these are all there will ever be. */
    s_streams_end_all(runtime);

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
    aws_mutex_init(&rt->sso_lock);
    aws_condition_variable_init(&rt->sso_cv);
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
 *
 * `h2` asks for the pool of the connections that speak HTTP/2, which is another one again. A
 * connection of it carries one exchange at a time, as one of HTTP/1.1 does: what HTTP/2 is
 * wanted for here is an exchange that is read and written at once, not many on one connection.
 *
 * `streamed` asks for the pool of the calls that may take their response as a stream, which is
 * another one for the same endpoint: the CRT decides for a whole connection, when it opens it,
 * whether what it reads waits for its taker. On such a connection it reads a body only as far as
 * the window of the exchange is open: BA_STREAM_WINDOW at first, and then by what was taken
 * (blood_aws_stream_read), or by what came where a response is handed over whole after all
 * (s_on_response_body).
 */
static struct aws_http_connection_manager *s_pool_for(
    struct ba_runtime *rt,
    const struct aws_uri *uri,
    bool tls,
    uint32_t port,
    bool streamed,
    bool h2) {

    char key_buf[336];
    int key_len = snprintf(
        key_buf,
        sizeof(key_buf),
        "%s://%.*s:%u%s%s",
        tls ? "https" : "http",
        (int)uri->host_name.len,
        (const char *)uri->host_name.ptr,
        port,
        streamed ? " streamed" : "",
        h2 ? " h2" : "");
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
        /* A body that is written piece by piece goes out in small writes, the head first: with
         * Nagle's algorithm the second of them waits for the peer to acknowledge the first,
         * which a peer puts off by tens of milliseconds. */
        socket_options.tcp_nodelay = AWS_SOCKET_TCP_NODELAY_ON;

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
            /* HTTP/2 is asked for in the handshake, and nothing else is offered: what the peer
             * agreed to is read off the connection (s_on_connection). */
            if (h2 && aws_tls_connection_options_set_alpn_list(&tls_connection, rt->alloc, "h2")) {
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
        options.initial_window_size = streamed ? BA_STREAM_WINDOW : SIZE_MAX;
        options.enable_read_back_pressure = streamed;
        options.socket_options = &socket_options;
        options.tls_connection_options = tls ? &tls_connection : NULL;
        options.host = uri->host_name;
        options.port = port;
        options.max_connections = rt->max_connections;
        options.proxy_ev_settings = &proxy_env;
        options.max_connection_idle_in_milliseconds = 60000;
        options.connection_acquisition_timeout_ms = BA_ACQUIRE_WAIT_MS;
        /* Without TLS there is no handshake to ask in: the connection starts as HTTP/2. */
        options.http2_prior_knowledge = h2 && !tls;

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
 * X-Amz-Region-Set is written by Signature Version 4A and X-Amz-S3session-Token by the signature
 * of an S3 Express session, and each is dropped as well: a request that was signed one way can be
 * signed again another way.
 */
static bool s_signer_owns(struct aws_byte_cursor name) {
    return aws_byte_cursor_eq_c_str_ignore_case(&name, "authorization") ||
           aws_byte_cursor_eq_c_str_ignore_case(&name, "x-amz-date") ||
           aws_byte_cursor_eq_c_str_ignore_case(&name, "x-amz-security-token") ||
           aws_byte_cursor_eq_c_str_ignore_case(&name, "x-amz-content-sha256") ||
           aws_byte_cursor_eq_c_str_ignore_case(&name, "x-amz-region-set") ||
           aws_byte_cursor_eq_c_str_ignore_case(&name, "x-amz-s3session-token");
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
 * A descriptor that becomes readable once s_wake_signal was called, and stays so until
 * s_wake_drain: what a caller hands to epoll or kqueue instead of waiting inside a C call. On
 * Linux it is an eventfd. On macOS it is a pipe, and `write_fd` is the end that is written to.
 *
 * Whoever owns one calls the three functions under one lock. That lock is what makes "nothing
 * new, and the descriptor is quiet" one step: news that comes after it is signalled again.
 */
struct ba_wake {
    int read_fd;    /* -1 when there is none */
    int write_fd;   /* on Linux the same descriptor */
    bool signalled; /* written to, and not drained since */
};

static void s_wake_none(struct ba_wake *wake) {
    wake->read_fd = -1;
    wake->write_fd = -1;
    wake->signalled = false;
}

#if defined(_WIN32)

/* Nothing here is a descriptor Blood's poller reads on Windows, where it is WSAPoll and takes
 * sockets only: a caller waits in blood_aws_http_wait. */
static bool s_wake_open(struct ba_wake *wake) {
    s_wake_none(wake);
    return false;
}

static void s_wake_signal(struct ba_wake *wake) {
    (void)wake;
}

static void s_wake_drain(struct ba_wake *wake) {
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

/* One signal at most is in the descriptor at any time, so the write finds room and cannot block. */
static void s_wake_signal(struct ba_wake *wake) {
    if (wake->write_fd < 0 || wake->signalled) {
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
    wake->signalled = true;
}

/* Takes the signal out again: the descriptor is quiet until the next one. Both ends were opened
 * so that a read never blocks. */
static void s_wake_drain(struct ba_wake *wake) {
    if (wake->read_fd < 0 || !wake->signalled) {
        return;
    }
    uint64_t taken = 0; /* an eventfd hands over its count, eight bytes; a pipe the one byte it holds */
    ssize_t n;
    do {
        n = read(wake->read_fd, &taken, sizeof(taken));
    } while (n < 0 && errno == EINTR);
    wake->signalled = false;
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
 * A call that was started as `streamed` can become a stream: when the head of its response comes
 * with a status of success (200 to 299), the caller is told then, takes the head
 * (blood_aws_http_open) and from there on asks for the body in pieces, by the number the stream
 * got. Any other response of such a call, and every failure before the head, ends as it does for
 * a call that was not streamed: over, and handed over whole (blood_aws_http_take). The CRT says
 * that a head is whole when it reads the first byte behind it (s_on_response_head_done), so that
 * is the moment a stream begins: with the first byte of its body, or as a response without one
 * ends.
 *
 * References: the caller's, from blood_aws_http_start to blood_aws_http_drop; the acquisition
 * callback's, until it has run; the completion callback's, from the moment a request is made
 * until that callback has run, or until it is known that it never will; for a stream, the one of
 * its number, from blood_aws_http_open until the stream is closed, and one for whoever is reading
 * from it at the moment (blood_aws_stream_enter).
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
    uint64_t runtime;  /* the number of the runtime it was started under */
    bool streamed;     /* a response that is a success is wanted as a stream */
    bool manual;       /* the body of the request is written piece by piece (blood_aws_exchange_write) */
    bool want_h2;      /* the exchange is to be one of HTTP/2 (BA_HOW_HTTP2) */
    bool h2;           /* and its connection speaks it: written once, before the request is made */
    uint64_t idle_ns;  /* of such a call: how long it waits for a piece to be written, and then for the answer */

    /* Written by the response callbacks only, which all run on one event loop thread. */
    bool answered;      /* the response was whole before its request was written, and the connection closed for it */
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
    bool streaming;     /* the response is a stream: the call is `streamed`, and the status is a success */

    struct aws_mutex lock; /* guards what follows */
    struct aws_condition_variable cv;
    bool over;     /* the outcome below is final: no callback writes to it again */
    bool settled;  /* ...and the caller was told so: what the exchange held is given back (s_call_tell_locked) */
    bool given_up; /* the caller left before the end: nobody reads the outcome */
    bool taken;    /* the caller has the response */
    bool head_ready; /* the head of a stream is in `result`, and no callback writes to that again */
    bool opened;     /* the caller has that head, and the stream its number (blood_aws_http_open) */
    bool shut;       /* the stream was closed by its number, or with its runtime (s_stream_end) */
    struct aws_http_connection *connection; /* this call's own, from the pool until its stream completes */
    /* The CRT's side of the exchange, which it calls a stream, from the request to the moment the
     * exchange completes: what the window of a streamed body is opened through. */
    struct aws_http_stream *crt_stream;
    /* The part of a stream's body that came and was not taken yet: a ring of `held_cap` bytes,
     * of which `held_len` are in use, the oldest at `held_at`. */
    uint8_t *held;
    size_t held_cap;
    size_t held_at;
    size_t held_len;
    int32_t code;
    char err[BA_MESSAGE_CAP];
    size_t err_len;
    struct ba_result *result;
    struct ba_wake wake;
    /*
     * Of a call whose body is written piece by piece: the descriptor of whoever writes. An
     * exchange that goes both ways has a reader and a writer at once, each waiting for news of
     * its own, and each quieting the descriptor it waits on when it finds none: on one
     * descriptor, the one would take the other's news away.
     */
    struct ba_wake wake_write;
    /* Of a call whose body is written piece by piece. */
    bool writable;    /* the CRT has the request, and takes pieces of its body */
    bool write_busy;  /* a piece is with the CRT, and not written yet */
    bool end_asked;   /* the end of the body was handed over */
    uint64_t end_asked_ns; /* ...at this time */
    uint64_t end_written_ns; /* when the CRT said that the last piece was written; 0 before, and 0
                              * for a body of no bytes, which has no last piece (s_on_connection) */
    bool end_written; /* ...and written: the request is whole */
    int write_error;  /* what the CRT said of a piece it could not write */
    bool fixed;       /* the request says the length of its body (written once, before the exchange starts) */
    uint64_t fixed_len;
    uint64_t written; /* the bytes of the body handed over so far */

    /* A connection on which this call sent nothing, on its way back to the pool (s_hand_back). */
    struct aws_channel_task hand_back;
    struct aws_http_connection *unused;

    /* The stream of an exchange that is let go of from a task of its channel, and the connection
     * of that exchange: one this call closed, or one the CRT may be closing (s_on_stream_complete). */
    struct aws_channel_task let_go;
    struct aws_http_stream *ended;
    struct aws_http_connection *leaving;
};

#define BA_TOO_LARGE_BODY 1
#define BA_TOO_LARGE_HEADERS 2

static void s_http_call_release(struct ba_http_call *call) {
    if (aws_atomic_fetch_sub(&call->refs, 1) == 1) {
        struct aws_http_connection_manager *manager = call->manager;
        s_result_destroy(call->result);
        s_request_clean_up(&call->req);
        if (call->held != NULL) {
            aws_secure_zero(call->held, call->held_cap); /* a body can be a secret, like any other */
            aws_mem_release(call->alloc, call->held);
        }
        s_wake_close(&call->wake);
        s_wake_close(&call->wake_write);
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

/*
 * Whoever waits is told that there is news, on the condition variable and on the descriptor: the
 * outcome, the head of a stream, or more of its body. The lock is held, which is what keeps the
 * descriptor open under this write (blood_aws_http_drop).
 *
 * The outcome is told when its connection is back in the pool, which is a moment after it is
 * final (s_exchange_let_go). Whoever reads a stream is shown its end from that moment on and not
 * before (blood_aws_stream_read): told earlier, a reader that asks for the next object at once
 * finds the pool without the connection, and the pool opens another.
 */
static void s_call_tell_locked(struct ba_http_call *call) {
    if (call->over) {
        call->settled = true;
    }
    aws_condition_variable_notify_all(&call->cv);
    s_wake_signal(&call->wake);
    s_wake_signal(&call->wake_write); /* the end of an exchange, or its closing, is news to a writer too */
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
    int64_t sent = metrics->send_end_timestamp_ns;
    if (call->manual) {
        /* The CRT notes a request as written when it is told so, which for a body that is
         * written piece by piece can be a moment after the response to it is whole: the last
         * piece is on the wire, the peer answers, and the note comes last. Such a request was
         * over when the CRT said that its last piece was written, and a response after that
         * came after the body, not instead of it. The time the piece was handed over would be
         * too early a mark: under a peer that reads slowly it can lie seconds before the piece
         * leaves, and an answer in between did come instead of the end of the body. A body of
         * no bytes has no such time (end_written_ns is 0): the CRT is not asked to wait for
         * pieces of it, and its own time stands. */
        aws_mutex_lock(&call->lock);
        if (call->end_written && call->end_written_ns != 0 && sent != -1 && (int64_t)call->end_written_ns < sent) {
            sent = (int64_t)call->end_written_ns;
        }
        aws_mutex_unlock(&call->lock);
    }
    call->early = metrics->receive_end_timestamp_ns != -1 && sent != -1 && metrics->receive_end_timestamp_ns <= sent;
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
        if (call->streaming) {
            /* The head is the caller's by now, or about to be: the trailers of a streamed
             * response are read, as the end of its chunks, and not kept. */
            return AWS_OP_SUCCESS;
        }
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

/*
 * A response that is whole while the body of its request is still being written: a service that
 * refuses an upload says so at once and does not read on. The CRT ends an exchange when both
 * halves are over, and keeps the response of one whose request was cut short: an exchange that
 * fails after its response was whole ends as a success. So the connection is closed here, the
 * exchange ends at once with the answer it has, and what is left of the request, which has
 * nowhere to go, is never asked for.
 *
 * Only a response that says its length shows here that it is whole. One in chunks, or one that
 * ends with its connection, is over when the CRT says so: the writer goes on until the peer has
 * taken the body or closed, and gets the same answer then.
 */
static void s_note_early_answer(struct ba_http_call *call) {
    if (!call->manual || call->streaming || call->answered || !call->head_done || call->chunked ||
        !call->length_known || call->body_seen < call->length) {
        return;
    }
    aws_mutex_lock(&call->lock);
    bool cut = !call->end_written && !call->given_up && !call->over && call->connection != NULL;
    struct aws_http_connection *connection = call->connection;
    aws_mutex_unlock(&call->lock);
    if (cut) {
        call->answered = true;
        aws_http_connection_close(connection); /* on its own thread: it is this call's until the exchange ends */
    }
}

/*
 * The end of the headers of the response: the CRT says it once for an exchange. Over HTTP/1.1 it
 * says so as it hands over the first piece of the body, or as a response without a body ends, and
 * not as it reads the empty line behind the headers: a response that stops right there is, to
 * this file, a response that has not come.
 *
 * This is where a streamed call becomes a stream, or does not: a status of success, and the
 * caller is told that the head is there; any other, and the response is gathered whole, as an
 * error document is wanted. A caller that has left is told nothing, and its connection is
 * closing: what still comes of the body is dropped (s_on_response_body).
 */
static int s_on_response_head_done(struct aws_http_stream *stream, enum aws_http_header_block block, void *user_data) {
    struct ba_http_call *call = user_data;
    if (block == AWS_HTTP_HEADER_BLOCK_MAIN && !call->head_done) {
        call->head_done = true;
        aws_http_stream_get_incoming_response_status(stream, &call->head_status);
        if (call->streamed && call->head_status >= 200 && call->head_status <= 299) {
            call->streaming = true;
            aws_mutex_lock(&call->lock);
            if (!call->given_up) {
                call->result->status = (uint32_t)call->head_status;
                call->head_ready = true;
                s_call_tell_locked(call);
            }
            aws_mutex_unlock(&call->lock);
        }
        s_note_early_answer(call);
    }
    return AWS_OP_SUCCESS;
}

/*
 * Keeps a piece of a stream's body until it is taken. The lock is held.
 *
 * The CRT hands over no more than the window of the exchange is open, and that window is opened
 * by what was taken and by nothing else (blood_aws_stream_read): what is held and what the
 * window still lets through add up to BA_STREAM_WINDOW. A piece that does not fit is one the CRT
 * should not have read, and ends the exchange.
 */
static int s_held_add_locked(struct ba_http_call *call, const struct aws_byte_cursor *data) {
    if (data->len == 0) {
        return AWS_OP_SUCCESS;
    }
    if (data->len > BA_STREAM_WINDOW - call->held_len) {
        return aws_raise_error(AWS_ERROR_INVALID_STATE);
    }
    size_t needed = call->held_len + data->len;
    if (needed > call->held_cap) {
        /* A larger ring, twice the size while that is enough: most streams never fill a window. */
        size_t cap = call->held_cap == 0 ? 4096 : call->held_cap * 2;
        if (cap < needed) {
            cap = needed;
        }
        if (cap > BA_STREAM_WINDOW) {
            cap = BA_STREAM_WINDOW;
        }
        uint8_t *ring = aws_mem_acquire(call->alloc, cap);
        if (ring == NULL) {
            return AWS_OP_ERR;
        }
        if (call->held_len > 0) {
            size_t first = call->held_cap - call->held_at;
            if (first > call->held_len) {
                first = call->held_len;
            }
            memcpy(ring, call->held + call->held_at, first);
            if (call->held_len > first) {
                memcpy(ring + first, call->held, call->held_len - first);
            }
        }
        if (call->held != NULL) {
            aws_secure_zero(call->held, call->held_cap);
            aws_mem_release(call->alloc, call->held);
        }
        call->held = ring;
        call->held_cap = cap;
        call->held_at = 0;
    }
    size_t end = (call->held_at + call->held_len) % call->held_cap;
    size_t first = call->held_cap - end;
    if (first > data->len) {
        first = data->len;
    }
    memcpy(call->held + end, data->ptr, first);
    if (data->len > first) {
        memcpy(call->held, data->ptr + first, data->len - first);
    }
    call->held_len += data->len;
    return AWS_OP_SUCCESS;
}

/* Hands over the oldest bytes that are held, at most `out_cap` of them, and says how many. There
 * is at least one, and room for at least one. The lock is held. */
static size_t s_held_take_locked(struct ba_http_call *call, uint8_t *out, size_t out_cap) {
    size_t n = call->held_len < out_cap ? call->held_len : out_cap;
    size_t first = call->held_cap - call->held_at;
    if (first > n) {
        first = n;
    }
    memcpy(out, call->held + call->held_at, first);
    if (n > first) {
        memcpy(out + first, call->held, n - first);
    }
    call->held_len -= n;
    call->held_at = call->held_len == 0 ? 0 : (call->held_at + n) % call->held_cap;
    return n;
}

static int s_on_response_body(struct aws_http_stream *stream, const struct aws_byte_cursor *data, void *user_data) {
    struct ba_http_call *call = user_data;
    /* More than the headers announced, or anything after the trailers: that is another response's. */
    if (call->trailers || (call->length_known && !call->chunked && data->len > call->length - call->body_seen)) {
        return s_second_response(call);
    }
    call->body_seen += data->len;
    if (call->streaming) {
        int kept = AWS_OP_SUCCESS;
        aws_mutex_lock(&call->lock);
        /* Nobody takes anything from a call whose caller has left, or from a stream that was
         * closed: the connection is closing, and what still comes is dropped. */
        if (!call->given_up) {
            kept = s_held_add_locked(call, data);
            if (kept == AWS_OP_SUCCESS) {
                s_call_tell_locked(call);
            }
        }
        aws_mutex_unlock(&call->lock);
        return kept;
    }
    if (data->len > BA_MAX_BODY || call->result->body.len > BA_MAX_BODY - data->len) {
        call->too_large = BA_TOO_LARGE_BODY; /* read once the stream completes */
        return aws_raise_error(AWS_ERROR_INVALID_BUFFER_SIZE);
    }
    if (aws_byte_buf_append_dynamic_secure(&call->result->body, data)) {
        return AWS_OP_ERR;
    }
    if (call->streamed) {
        /* A response that is handed over whole, on a connection that reads no further than its
         * window is open: this piece is taken here and now, and the window opens by as much. */
        aws_http_stream_update_window(stream, data->len);
    }
    s_note_early_answer(call);
    return AWS_OP_SUCCESS;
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
    /* Nothing of this call needs its pool from here on. It is let go of now and not with the
     * call: whoever is reading from a stream holds the call a moment longer, and would hold the
     * pool, and with it the event loops of a runtime that is closing. */
    struct aws_http_connection_manager *manager = call->manager;
    call->manager = NULL;
    aws_mutex_unlock(&call->lock);
    s_http_call_release(call);
    aws_http_connection_manager_release(manager); /* last, as in s_http_call_release */
}

/* The same, from a task of the connection's channel (s_on_stream_complete). Where the channel has
 * shut down the task comes as cancelled, and the exchange is let go of all the same. */
static void s_let_go(struct aws_channel_task *task, void *arg, enum aws_task_status status) {
    (void)task;
    (void)status;
    struct ba_http_call *call = arg;
    s_exchange_let_go(call, call->ended, call->leaving);
}

/* BA_CHECK_HOLD_MS: nothing, in a build that is not a check's. */
static void s_check_hold(void) {
#if BA_CHECK_HOLD_MS > 0
    aws_thread_current_sleep((uint64_t)BA_CHECK_HOLD_MS * 1000 * 1000);
#endif
}

/* The end of the exchange, on the connection's event loop thread: with a whole response, or
 * with the error that ended it. */
static void s_on_stream_complete(struct aws_http_stream *stream, int error_code, void *user_data) {
    struct ba_http_call *call = user_data;
    int status = 0;
    if (error_code != 0 && call->h2 && call->answered) {
        /* The response was whole before the body of the request, and the connection was closed
         * for it (s_note_early_answer). Over HTTP/1.1 the CRT says by itself that such an
         * exchange went well; over HTTP/2 it reports the closing. */
        error_code = 0;
    }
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
    call->crt_stream = NULL; /* about to be released: no window is opened through it again */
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
            if (!call->streaming) {
                call->result->status = (uint32_t)status; /* a stream got its status with its head */
            }
            call->code = BA_OK;
        } else {
            s_call_fail_locked(
                call, BA_ERR_IO, "exchange: %s: %s", aws_error_name(error_code), aws_error_str(error_code));
        }
        call->over = true;
    }
    aws_mutex_unlock(&call->lock);

    /*
     * The CRT saw nothing wrong and would keep the connection. After two responses its next
     * bytes are nobody's; after a response that was whole before its request was noted as
     * written nobody knows what the CRT read behind it; and a response without a status is
     * what it makes of bytes that it takes for an earlier body (s_second_response). Such a
     * connection is closed here.
     */
    bool distrusted = error_code == 0 && (second || (call->early && !call->h2) || no_status);
    /*
     * A response that gave neither a length nor chunks has no body, or a body that ends where
     * its connection does. The CRT ends one of the second kind from inside the closing of the
     * connection, and notes the connection as closed only once this callback has returned: to
     * the pool it is still open here, and a pool that got it back now would keep it and hand it
     * to the next caller as it goes down. Which of the two kinds this was is the CRT's to say.
     */
    bool unframed = error_code == 0 && !call->length_known && !call->chunked && !call->h2;
    /*
     * A connection of a pool for streamed calls reads no faster than its reader takes
     * (BA_STREAM_WINDOW). A peer that closes behind a response whose end still waits to be taken
     * has its closing held back by the CRT until the reader has caught up. The CRT then says
     * that the response is over as it hands over the last of the body, and notes the connection
     * as closed only once this callback has returned, as above: with a length or in chunks, as
     * a stream or whole. So no connection of such a pool goes back from inside this callback.
     */
    bool held_back = call->streamed;
    if (distrusted || unframed || held_back) {
        /*
         * All three are let go of from a task of the channel, which runs when the CRT is
         * through with what it was doing as it called this, and behind a closing whichever
         * thread asked for it first: a caller that gave up a moment ago has asked from its own
         * (s_call_give_up_locked). The CRT stops reading from a connection when it gets to the
         * closing on this thread, not when the closing is asked for, and a connection that loses
         * its last holder first goes down while it still reads. The pool then sees what became
         * of the connection, and keeps the one that is open.
         */
        if (distrusted) {
            aws_http_connection_close(connection);
        }
        call->ended = stream;
        call->leaving = connection;
        aws_channel_task_init(&call->let_go, s_let_go, call, "blood_aws_let_go");
        aws_channel_schedule_task_now_serialized(aws_http_connection_get_channel(connection), &call->let_go);
        s_check_hold();
        return; /* the task has this callback's reference */
    }
    /* Held up here too: the outcome is final and its connection not back yet, and a caller that
     * first asks in this moment is one that has to be kept waiting (s_call_tell_locked). */
    s_check_hold();
    s_exchange_let_go(call, stream, connection);
    s_check_hold();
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
    /*
     * A body of no bytes is whole as the head of its request goes out, so the CRT is not asked
     * to wait for pieces of it. Asked to, it takes the request for unfinished until an end is
     * handed over, and it takes an end only once the request is under way: the head is then on
     * the wire a turn of the event loop before the CRT gets to that end. A peer that answers
     * within that turn (one on the same machine can, on a busy one most of all) has answered
     * "before the end of the body" as far as anyone here can tell, the connection is closed for
     * it (s_note_early_answer), and the next call pays for a new one.
     *
     * The end is noted here instead, before there is a request: no answer comes before that, so
     * none is taken to have come instead of the body (s_note_early_answer). No time is noted
     * for it, as there is no last piece that the CRT says it has written: end_written_ns stays
     * 0, and when the request was written is the CRT's own time for it, as it is for a call that
     * carries its body (s_on_stream_metrics). A time taken here, before the request exists,
     * would lie before every answer, and no response to such a request could then be found to
     * have been whole before the request was written. A peer that answers within the turn in
     * which the head goes out is found to have done so, as it is for any request without a
     * body, and its connection is not used again.
     */
    bool no_body = call->manual && call->fixed && call->fixed_len == 0;
    if (no_body) {
        aws_mutex_lock(&call->lock);
        call->end_asked = true;
        call->end_asked_ns = s_now_ns();
        call->end_written = true;
        aws_mutex_unlock(&call->lock);
    }
    options.use_manual_data_writes = call->manual && !no_body;

    aws_atomic_fetch_add(&call->refs, 1); /* the completion callback's */
    call->h2 = aws_http_connection_get_version(connection) == AWS_HTTP_VERSION_2;
    /* A peer, or a proxy on the way, that did not agree to HTTP/2 is not sent the request. */
    bool not_h2 = call->want_h2 && !call->h2;
    struct aws_http_stream *stream = not_h2 ? NULL : aws_http_connection_make_request(connection, &options);
    int request_error = 0;
    if (not_h2) {
        request_error = AWS_ERROR_HTTP_UNSUPPORTED_PROTOCOL;
    } else if (stream == NULL) {
        request_error = aws_last_error();
    } else {
        /* Before the first callback can run: the completion callback takes it out again. */
        aws_mutex_lock(&call->lock);
        call->crt_stream = stream;
        aws_mutex_unlock(&call->lock);
        if (aws_http_stream_activate(stream) != AWS_OP_SUCCESS) {
            request_error = aws_last_error();
        } else if (call->manual) {
            /* The CRT takes the body from here on. Whoever waits to write is told. */
            aws_mutex_lock(&call->lock);
            if (!call->over && !call->given_up) {
                call->writable = true;
                call->deadline = s_now_ns() + call->idle_ns;
                aws_condition_variable_notify_all(&call->cv);
                s_wake_signal(&call->wake_write);
            }
            aws_mutex_unlock(&call->lock);
        }
    }
    if (request_error != 0) {
        /*
         * A request the CRT will not write (a header name with a space, a control byte in the
         * path, a URL it cannot put together for a proxy) never reached the connection, which
         * goes back as it is. Anything else is taken to be the connection's doing: it goes back
         * closed. Either way no stream was started, so the completion callback never runs.
         */
        bool refused = s_is_refused_request(request_error);
        aws_mutex_lock(&call->lock);
        call->connection = NULL;
        call->crt_stream = NULL;
        if (!call->given_up) {
            s_call_fail_locked(
                call,
                /* Neither is worth another try: the same request meets the same answer. */
                refused || not_h2 ? BA_ERR_INVALID_ARG : BA_ERR_IO,
                "request: %s: %s%s",
                aws_error_name(request_error),
                aws_error_str(request_error),
                request_error == AWS_ERROR_MALFORMED_INPUT_STRING
                    ? " (the CRT could not write this URL for a proxy: a host that is an address of IP version 6 is "
                      "one it cannot)"
                    : not_h2 ? " (the operation needs HTTP/2, and the endpoint, or a proxy on the way, speaks HTTP/1.1 only)"
                             : "");
            call->over = true;
        }
        aws_mutex_unlock(&call->lock);
        if (stream != NULL) {
            aws_http_stream_release(stream);
        }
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

/* What ends the wait of a caller: the exchange is over and its caller told, or the head of a
 * stream is there. Not `over` alone: an outcome is final a moment before its connection is back in
 * the pool, and a caller that came to wait in that moment and was let through would ask for its
 * next connection while the pool is without this one (s_call_tell_locked). */
static bool s_call_has_news(void *user_data) {
    struct ba_http_call *call = user_data;
    return call->settled || call->head_ready;
}

/*
 * Starts one exchange and returns at once: a call, or NULL with *out_code set when the request
 * cannot be sent at all. Everything the CRT needs of the request is copied, so the caller's
 * slices are its own again when this returns.
 *
 * `timeout_ms` bounds the exchange from taking a connection to the last byte of the body, or,
 * for a response that becomes a stream, to the first byte of the body; 0 means 60 seconds.
 * Nothing here enforces it: the caller waits until there is news or that time has passed
 * (blood_aws_http_left_ns), then asks for the outcome (blood_aws_http_open, blood_aws_http_take),
 * and that ends an exchange that is still going.
 *
 * With `with_descriptor`, *out_fd is a descriptor that becomes readable when there is news, for
 * a caller that waits with epoll or kqueue, or -1 where there is none to be had. It is the
 * call's: blood_aws_http_drop closes it, or, for a call that became a stream, the end of that
 * stream does. A caller without one waits in blood_aws_http_wait.
 *
 * With BA_HOW_STREAMED in `streamed`, a response whose status is a success is not gathered: its
 * head is handed over as its body begins, and that body is left on the wire for
 * blood_aws_stream_read. With BA_HOW_HTTP2, the exchange is one of HTTP/2: asked for in the TLS
 * handshake, or spoken from the first byte where there is no TLS. A peer that speaks HTTP/1.1
 * only fails the exchange.
 */
static void *s_http_start(
    struct ba_runtime *rt,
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
    uint32_t streamed,
    bool manual,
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
    call->runtime = runtime;
    call->streamed = (streamed & BA_HOW_STREAMED) != 0;
    call->want_h2 = (streamed & BA_HOW_HTTP2) != 0;
    call->manual = manual;
    call->idle_ns = s_timeout_ns(timeout_ms, 60000);
    s_wake_none(&call->wake);
    s_wake_none(&call->wake_write);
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
    if (!manual && !s_lengths_agree(call->req.message, body_len)) {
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
    if (manual) {
        /* The CRT takes no body with the request when the body is written to it afterwards. With
         * a content-length it counts what is written; without one it sends chunks, and says so in
         * a header of its own. */
        aws_http_message_set_body_stream(call->req.message, NULL);
        size_t count = aws_http_message_get_header_count(call->req.message);
        for (size_t i = 0; i < count; ++i) {
            struct aws_http_header header;
            if (aws_http_message_get_header(call->req.message, &header, i) != AWS_OP_SUCCESS ||
                !aws_byte_cursor_eq_c_str_ignore_case(&header.name, "content-length")) {
                continue;
            }
            uint64_t said = 0;
            if (aws_byte_cursor_utf8_parse_u64(header.value, &said) != AWS_OP_SUCCESS ||
                (call->fixed && said != call->fixed_len)) {
                s_set_err(err_buf, err_cap, err_len, "a content-length header is no number, or two of them differ");
                code = BA_ERR_INVALID_ARG;
                goto fail;
            }
            call->fixed = true;
            call->fixed_len = said;
        }
        if (call->fixed && s_header_named(call->req.message, "transfer-encoding")) {
            s_set_err(err_buf, err_cap, err_len, "a request says the length of its body or sends it in chunks, not both");
            code = BA_ERR_INVALID_ARG;
            goto fail;
        }
    }
    char length_text[32];
    if (!manual && !s_header_named(call->req.message, "content-length") &&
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
    call->manager = s_pool_for(rt, &call->req.uri, tls == 1, port, call->streamed, call->want_h2);
    if (call->manager == NULL) {
        s_set_crt_err(err_buf, err_cap, err_len, "connection pool", aws_last_error());
        code = BA_ERR_INTERNAL;
        goto fail;
    }
    if (with_descriptor != 0 && out_fd != NULL && s_wake_open(&call->wake)) {
        *out_fd = (int32_t)call->wake.read_fd;
        if (manual) {
            (void)s_wake_open(&call->wake_write); /* without one, a writer waits inside the shim */
        }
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
    uint32_t streamed,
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
        runtime,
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
        streamed,
        false,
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
 * The wait of a caller that has no descriptor to wait on: blocks until the exchange is over, the
 * head of a stream is there or the deadline has passed, and returns 1. With `slice_ms`, it also
 * comes back when that time has gone by, with 0: a caller that can be cancelled looks whether it
 * was, and waits again. A `slice_ms` of 0 waits to the end.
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
    bool news = s_wait_until(&call->cv, &call->lock, until, s_call_has_news, call);
    aws_mutex_unlock(&call->lock);
    return news || s_left_ns(call->deadline) <= 0 ? 1 : 0;
}

/*
 * The outcome of a call: its whole response, for blood_aws_result_free to release, or NULL with
 * *out_code set. A response that is a stream is not taken: its head is had from
 * blood_aws_http_open, and asking for it here is refused once the stream is open, and once its
 * body is over. A stream that nobody opened and whose body is still coming is an exchange that
 * is not over, and ends here as any other does: that is how a caller that leaves drops it.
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
    if (call->opened) {
        /* Its exchange is the stream's by now: asking here does not end it. */
        s_set_err(err_buf, err_cap, err_len, "the response of this call is an open stream: it is read, not taken");
        *out_code = BA_ERR_INVALID_ARG;
    } else if (!call->over) {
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
    } else if (call->head_ready) {
        /* Its body is not in the response: it went, or goes, to whoever reads the stream. */
        s_set_err(err_buf, err_cap, err_len, "the response of this call is a stream: it is opened, not taken");
        *out_code = BA_ERR_INVALID_ARG;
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
 *
 * A call that became a stream lives on under its number: its exchange and its descriptor are the
 * stream's from blood_aws_http_open on, and end with it.
 */
void blood_aws_http_drop(void *handle) {
    struct ba_http_call *call = handle;
    if (call == NULL) {
        return;
    }
    aws_mutex_lock(&call->lock);
    if (!call->opened) {
        s_call_give_up_locked(call);
        /* Under the lock: no callback writes to a descriptor that was closed, or to whatever the
         * process opened next under its number. */
        s_wake_close(&call->wake);
        s_wake_close(&call->wake_write);
    }
    aws_mutex_unlock(&call->lock);
    s_http_call_release(call);
}

/* ------------------------------------------------------------------------------------------ */
/* Streams: a response whose body is taken as it arrives                                       */
/* ------------------------------------------------------------------------------------------ */

/*
 * A caller names an open stream by a number, and each number is given out once in the life of
 * the process, for the reasons a runtime has one (struct ba_open): the number travels through
 * Blood code as a plain value, so it can be used after the stream was closed, from another task
 * while the stream is being closed, or on another runtime than its own. Each of those is refused
 * here and touches nothing.
 *
 * An entry holds a reference to its call. Whoever reads takes one more for as long as it reads
 * or waits (blood_aws_stream_enter), so a stream that is closed under a reader stays whole until
 * that reader has looked again, and so does the descriptor the reader waits on: it is closed
 * with the last reference, never under a wait.
 */
struct ba_stream {
    uint64_t id;
    uint64_t runtime; /* the number of the runtime it belongs to */
    struct ba_http_call *call;
    struct ba_stream *next;
};

static struct aws_mutex s_streams_lock = AWS_MUTEX_INIT;
static struct ba_stream *s_streams = NULL;
static uint64_t s_last_stream = 0;

#define BA_STREAM_CLOSED_TEXT                                                                                          \
    "this response is not open: it was closed, its transport was closed, or the number is not one this transport "  \
    "gave out"

/* Ends a stream whose entry was taken out of the list: its exchange, if that is still going, and
 * the wait of whoever reads from it at this moment. */
static void s_stream_end(struct ba_http_call *call) {
    aws_mutex_lock(&call->lock);
    call->shut = true;
    /* Before the end of the body this closes the connection: the rest of the response is on it,
     * and nobody will read it. After the end the connection went back to its pool long ago. */
    s_call_give_up_locked(call);
    s_call_tell_locked(call);
    aws_mutex_unlock(&call->lock);
    s_http_call_release(call); /* the entry's */
}

/* Ends every open stream of a runtime that is being closed: their connections would keep its
 * event loops running for as long as someone held on to a stream. */
static void s_streams_end_all(uint64_t runtime) {
    struct ba_stream *ended = NULL;
    aws_mutex_lock(&s_streams_lock);
    struct ba_stream **link = &s_streams;
    while (*link != NULL) {
        struct ba_stream *entry = *link;
        if (entry->runtime == runtime) {
            *link = entry->next;
            entry->next = ended;
            ended = entry;
        } else {
            link = &entry->next;
        }
    }
    aws_mutex_unlock(&s_streams_lock);
    while (ended != NULL) {
        struct ba_stream *next = ended->next;
        struct ba_http_call *call = ended->call;
        aws_mem_release(call->alloc, ended);
        s_stream_end(call);
        ended = next;
    }
}

/* How many streams are open right now, in every runtime together: for the shim's own checks. */
size_t blood_aws_streams_open(void) {
    size_t count = 0;
    aws_mutex_lock(&s_streams_lock);
    for (struct ba_stream *entry = s_streams; entry != NULL; entry = entry->next) {
        ++count;
    }
    aws_mutex_unlock(&s_streams_lock);
    return count;
}

/*
 * Opens the stream of a call whose response is one: returns its head (a status and headers, for
 * blood_aws_result_free to release) and writes the number of the stream to *out_stream. The
 * body is read with that number from here on, and the stream is closed with it
 * (blood_aws_stream_close); the call itself is dropped as every call is.
 *
 * NULL with *out_code set otherwise. BA_NOT_A_STREAM is no failure: the call was not started as
 * streamed, its response is not a success, nothing has come yet, or the stream was opened
 * before. blood_aws_http_take says which, and hands over what there is. BA_ERR_CLOSED: the head
 * is there, and the runtime of the call was closed meanwhile.
 */
void *blood_aws_http_open(
    void *handle,
    uint64_t *out_stream,
    int32_t *out_code,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    struct ba_http_call *call = handle;
    s_set_err(err_buf, err_cap, err_len, "%s", "");
    if (out_stream != NULL) {
        *out_stream = 0;
    }
    if (call == NULL || out_stream == NULL || out_code == NULL) {
        if (out_code != NULL) {
            *out_code = BA_ERR_INVALID_ARG;
        }
        return NULL;
    }

    aws_mutex_lock(&call->lock);
    bool ready = call->head_ready && !call->opened && !call->given_up;
    aws_mutex_unlock(&call->lock);
    if (!ready) {
        *out_code = BA_NOT_A_STREAM;
        return NULL;
    }

    /*
     * The runtime is held while the stream gets its number. A runtime that is being closed ends
     * the streams it finds once nobody holds it (blood_aws_runtime_free): one that got its number
     * a moment later would be missed, and would keep the event loops of that runtime running.
     */
    struct ba_open *open = s_enter(call->runtime);
    if (open == NULL) {
        s_set_err(err_buf, err_cap, err_len, "%s", BA_CLOSED_TEXT);
        *out_code = BA_ERR_CLOSED;
        return NULL;
    }
    struct ba_stream *entry = aws_mem_calloc(call->alloc, 1, sizeof(struct ba_stream));
    if (entry == NULL) {
        s_leave(open);
        s_set_err(err_buf, err_cap, err_len, "out of memory");
        *out_code = BA_ERR_INTERNAL;
        return NULL;
    }

    struct ba_result *head = NULL;
    aws_mutex_lock(&call->lock);
    if (call->head_ready && !call->opened && !call->given_up) {
        head = call->result;
        call->result = NULL;
        call->opened = true;
        aws_atomic_fetch_add(&call->refs, 1); /* the entry's */
    }
    aws_mutex_unlock(&call->lock);
    if (head == NULL) {
        /* Another thread opened it, or gave the call up, since the look above. */
        aws_mem_release(call->alloc, entry);
        s_leave(open);
        *out_code = BA_NOT_A_STREAM;
        return NULL;
    }

    entry->runtime = call->runtime;
    entry->call = call;
    aws_mutex_lock(&s_streams_lock);
    entry->id = ++s_last_stream;
    entry->next = s_streams;
    s_streams = entry;
    uint64_t id = entry->id;
    aws_mutex_unlock(&s_streams_lock);
    s_leave(open);

    *out_stream = id;
    *out_code = BA_OK;
    return head;
}

/*
 * Begins a read from the stream `stream` of the runtime `runtime`: returns what
 * blood_aws_stream_read, blood_aws_stream_wait and blood_aws_stream_leave take, or NULL when no
 * such stream is open. *out_fd is the descriptor to wait on, which becomes readable when there
 * is something to read, the end of the body included, or -1 where the call was started without
 * one.
 *
 * Everything that is returned here stays valid until blood_aws_stream_leave, whoever closes the
 * stream meanwhile: the descriptor too, so a poller can wait on it without ever finding, under
 * its number, a descriptor the process opened since.
 */
void *blood_aws_stream_enter(uint64_t runtime, uint64_t stream, int32_t *out_fd) {
    if (out_fd != NULL) {
        *out_fd = -1;
    }
    struct ba_http_call *call = NULL;
    aws_mutex_lock(&s_streams_lock);
    for (struct ba_stream *entry = s_streams; entry != NULL; entry = entry->next) {
        if (entry->id == stream) {
            if (entry->runtime == runtime) {
                call = entry->call;
                aws_atomic_fetch_add(&call->refs, 1); /* the reader's */
            }
            break;
        }
    }
    aws_mutex_unlock(&s_streams_lock);
    if (call != NULL && out_fd != NULL) {
        /* Not written to after the call was started, and open for as long as the call lives. */
        *out_fd = (int32_t)call->wake.read_fd;
    }
    return call;
}

/* The end of a read that blood_aws_stream_enter began. */
void blood_aws_stream_leave(void *entered) {
    if (entered != NULL) {
        s_http_call_release(entered);
    }
}

/*
 * Copies the next bytes of the body into `out`, at most `out_cap` of them, which is at least 1.
 *   BA_OK with *out_len > 0: that many bytes. The peer is let send as many more.
 *   BA_OK with *out_len == 0: the body is over. One that had a length or came in chunks is
 *     whole. One with neither ends where its connection does, and the CRT takes any end of the
 *     connection for it, a reset as well as a close: such a body may have been cut off, and
 *     nothing here can tell.
 *   BA_PENDING: nothing came since the last piece. The descriptor is quiet from this moment
 *     until something does: the caller waits on it, or in blood_aws_stream_wait, and asks again.
 *   BA_ERR_CLOSED: the stream was closed while it was being read.
 *   another BA_ERR_*, with a message: the exchange failed before the end of the body. What came
 *     before the failure was handed over first.
 * It never waits. How long a caller waits between two pieces is the caller's to decide.
 */
int32_t blood_aws_stream_read(
    void *entered,
    uint8_t *out,
    size_t out_cap,
    size_t *out_len,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    struct ba_http_call *call = entered;
    s_set_err(err_buf, err_cap, err_len, "%s", "");
    if (out_len != NULL) {
        *out_len = 0;
    }
    if (call == NULL || out == NULL || out_cap == 0 || out_len == NULL) {
        s_set_err(err_buf, err_cap, err_len, "a read needs an open response and room for at least one byte");
        return BA_ERR_INVALID_ARG;
    }

    int32_t code = BA_OK;
    aws_mutex_lock(&call->lock);
    if (call->shut) {
        s_set_err(err_buf, err_cap, err_len, "%s", BA_STREAM_CLOSED_TEXT);
        code = BA_ERR_CLOSED;
    } else if (call->held_len > 0) {
        size_t n = s_held_take_locked(call, out, out_cap);
        if (call->held_len == 0 && !call->settled) {
            s_wake_drain(&call->wake); /* after the end the descriptor stays readable */
        }
        if (call->crt_stream != NULL) {
            /* What was taken makes room for as much: the CRT reads on, from its own thread. */
            aws_http_stream_update_window(call->crt_stream, n);
        }
        *out_len = n;
    } else if (!call->settled) {
        s_wake_drain(&call->wake);
        code = BA_PENDING;
    } else if (call->code != BA_OK) {
        s_set_err(err_buf, err_cap, err_len, "%.*s", (int)call->err_len, call->err);
        code = call->code;
    }
    aws_mutex_unlock(&call->lock);
    return code;
}

static bool s_stream_has_news(void *user_data) {
    struct ba_http_call *call = user_data;
    return call->shut || call->settled || call->held_len > 0;
}

/*
 * The wait of a reader that has no descriptor to wait on: blocks until blood_aws_stream_read has
 * something to say (bytes, the end, a failure, or that the stream was closed) and returns 1, or
 * until `slice_ms` has gone by, and returns 0. A `slice_ms` of 0 is a day.
 */
uint32_t blood_aws_stream_wait(void *entered, uint64_t slice_ms) {
    struct ba_http_call *call = entered;
    if (call == NULL) {
        return 1;
    }
    uint64_t until = s_now_ns() + s_timeout_ns(slice_ms, BA_MAX_TIMEOUT_MS);
    aws_mutex_lock(&call->lock);
    bool news = s_wait_until(&call->cv, &call->lock, until, s_stream_has_news, call);
    aws_mutex_unlock(&call->lock);
    return news ? 1 : 0;
}

/* How many bytes of the body wait to be taken right now: what a reader makes room for before it
 * reads, and what the shim's own checks look at. More may have come by the time it reads. */
size_t blood_aws_stream_held(void *entered) {
    struct ba_http_call *call = entered;
    if (call == NULL) {
        return 0;
    }
    aws_mutex_lock(&call->lock);
    size_t held = call->held_len;
    aws_mutex_unlock(&call->lock);
    return held;
}

/*
 * Closes the stream `stream` of the runtime `runtime`. Before the end of its body that ends the
 * exchange and costs the connection, which is closed; after it, the connection went back to its
 * pool when the last byte came. Whoever reads from the stream at this moment is told that it is
 * closed. A number that names no open stream of that runtime does nothing.
 */
void blood_aws_stream_close(uint64_t runtime, uint64_t stream) {
    struct ba_stream *found = NULL;
    aws_mutex_lock(&s_streams_lock);
    for (struct ba_stream **link = &s_streams; *link != NULL; link = &(*link)->next) {
        if ((*link)->id == stream) {
            if ((*link)->runtime == runtime) {
                found = *link;
                *link = found->next;
            }
            break;
        }
    }
    aws_mutex_unlock(&s_streams_lock);
    if (found == NULL) {
        return;
    }
    struct ba_http_call *call = found->call;
    aws_mem_release(call->alloc, found);
    s_stream_end(call);
}

/* ------------------------------------------------------------------------------------------ */
/* Exchanges whose request body is written piece by piece                                      */
/* ------------------------------------------------------------------------------------------ */

/*
 * Such an exchange has a number from its first moment, out of the same row as the streams and
 * for the same reasons: what the caller holds is a plain value. The number names the exchange
 * until it is closed (blood_aws_stream_close), through the writing of the body, the wait for the
 * answer and, where the answer is a stream, the reading of it.
 *
 * The request goes out with its headers when a connection is there. With a content-length the
 * body is that many bytes, written as they are; without one the CRT sends chunks. Either way a
 * piece is copied here, handed to the CRT, and the next is taken when that one is on the wire:
 * one piece of at most BA_STREAM_WINDOW bytes is held at a time, so a peer that reads slowly
 * slows the writer down instead of filling memory.
 */
struct ba_piece {
    struct ba_http_call *call; /* a reference */
    struct aws_input_stream *stream;
    struct aws_byte_cursor cursor;
    size_t len;
    bool end;
    uint8_t data[];
};

static void s_piece_destroy(struct ba_piece *piece) {
    if (piece == NULL) {
        return;
    }
    if (piece->stream != NULL) {
        aws_input_stream_release(piece->stream);
    }
    aws_secure_zero(piece->data, piece->len); /* a body can be a secret, like any other */
    aws_mem_release(piece->call->alloc, piece);
}

/* The CRT is through with a piece: written, or dropped because the exchange ended. On the event
 * loop thread of the connection. */
static void s_on_piece_written(struct aws_http_stream *stream, int error_code, void *user_data) {
    (void)stream;
    struct ba_piece *piece = user_data;
    struct ba_http_call *call = piece->call;
    aws_mutex_lock(&call->lock);
    call->write_busy = false;
    if (error_code == 0) {
        if (piece->end) {
            call->end_written = true;
            call->end_written_ns = s_now_ns();
        }
        /* Each piece that goes out gives the exchange its time anew: an upload may take as long
         * as it likes, as long as it keeps going. */
        call->deadline = s_now_ns() + call->idle_ns;
    } else if (call->write_error == 0) {
        call->write_error = error_code;
    }
    aws_condition_variable_notify_all(&call->cv);
    s_wake_signal(&call->wake_write);
    aws_mutex_unlock(&call->lock);
    s_piece_destroy(piece);
    s_http_call_release(call);
}

/*
 * Starts an exchange whose body is written afterwards and returns its number, or 0 with
 * *out_code set. The headers say how the body is framed: a content-length, and exactly that many
 * bytes are written; none, and the body goes out in chunks. `timeout_ms` bounds each wait of the
 * exchange: for a connection, for a piece to be written, and for the answer once the body is
 * whole; 0 means 60 seconds. `streamed` is what it is for blood_aws_http_start.
 */
uint64_t blood_aws_exchange_begin(
    uint64_t runtime,
    const uint8_t *method,
    size_t method_len,
    const uint8_t *url,
    size_t url_len,
    const uint8_t *headers,
    size_t headers_len,
    uint64_t timeout_ms,
    uint32_t streamed,
    int32_t *out_code,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    s_set_err(err_buf, err_cap, err_len, "%s", "");
    if (out_code == NULL) {
        return 0;
    }
    /* The runtime is held until the exchange has its number, as in blood_aws_http_open. */
    struct ba_open *open = s_enter(runtime);
    if (open == NULL) {
        s_set_err(err_buf, err_cap, err_len, "%s", BA_CLOSED_TEXT);
        *out_code = BA_ERR_CLOSED;
        return 0;
    }
    struct ba_stream *entry = aws_mem_calloc(open->rt->alloc, 1, sizeof(struct ba_stream));
    if (entry == NULL) {
        s_leave(open);
        s_set_err(err_buf, err_cap, err_len, "out of memory");
        *out_code = BA_ERR_INTERNAL;
        return 0;
    }
    int32_t fd = -1;
    struct ba_http_call *call = s_http_start(
        open->rt,
        runtime,
        method,
        method_len,
        url,
        url_len,
        headers,
        headers_len,
        NULL,
        0,
        timeout_ms,
        1,
        streamed,
        true,
        &fd,
        out_code,
        err_buf,
        err_cap,
        err_len);
    if (call == NULL) {
        aws_mem_release(open->rt->alloc, entry);
        s_leave(open);
        return 0;
    }
    /* The reference s_http_start gave its caller is the entry's from here. */
    entry->runtime = runtime;
    entry->call = call;
    aws_mutex_lock(&s_streams_lock);
    entry->id = ++s_last_stream;
    entry->next = s_streams;
    s_streams = entry;
    uint64_t id = entry->id;
    aws_mutex_unlock(&s_streams_lock);
    s_leave(open);
    *out_code = BA_OK;
    return id;
}

/*
 * Hands the next piece of the body to the exchange `entered` names (blood_aws_stream_enter), or,
 * with `end`, says that the body is over; a call does one or the other.
 *   BA_OK: taken. A piece is on its way; the next one is taken when it is on the wire.
 *   BA_PENDING: not now. There is no connection yet, or the piece before is not written. The
 *     descriptor is quiet from this moment until that changes: the caller waits on it, or in
 *     blood_aws_exchange_wait, and asks again.
 *   BA_ANSWERED: the exchange is over before its body: the peer answered early, or the exchange
 *     failed. blood_aws_exchange_answer says which.
 *   BA_ERR_CLOSED: the exchange was closed.
 *   BA_ERR_INVALID_ARG: a piece after the end, more bytes than the content-length said, an end
 *     before that many, or a piece larger than BA_STREAM_WINDOW.
 * It never waits.
 */
int32_t blood_aws_exchange_write(
    void *entered,
    const uint8_t *data,
    size_t len,
    uint32_t end,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    struct ba_http_call *call = entered;
    s_set_err(err_buf, err_cap, err_len, "%s", "");
    if (call == NULL || !call->manual || (len > 0 && data == NULL)) {
        s_set_err(err_buf, err_cap, err_len, "a write needs an exchange whose body is written piece by piece");
        return BA_ERR_INVALID_ARG;
    }
    if (len > BA_STREAM_WINDOW) {
        s_set_err(err_buf, err_cap, err_len, "a piece is at most %zu bytes", BA_STREAM_WINDOW);
        return BA_ERR_INVALID_ARG;
    }
    if (end != 0 && len != 0) {
        s_set_err(err_buf, err_cap, err_len, "the end of a body is said without a piece");
        return BA_ERR_INVALID_ARG;
    }
    if (end == 0 && len == 0) {
        return BA_OK; /* nothing to write: to the CRT an empty chunk would be the last one */
    }

    struct ba_piece *piece = aws_mem_calloc(call->alloc, 1, sizeof(struct ba_piece) + len);
    if (piece == NULL) {
        s_set_err(err_buf, err_cap, err_len, "out of memory");
        return BA_ERR_INTERNAL;
    }
    piece->call = call;
    piece->len = len;
    if (len > 0) {
        memcpy(piece->data, data, len);
        piece->cursor = aws_byte_cursor_from_array(piece->data, len);
        piece->stream = aws_input_stream_new_from_cursor(call->alloc, &piece->cursor);
        if (piece->stream == NULL) {
            s_piece_destroy(piece);
            s_set_crt_err(err_buf, err_cap, err_len, "piece", aws_last_error());
            return BA_ERR_INTERNAL;
        }
    }

    int32_t code = BA_OK;
    aws_mutex_lock(&call->lock);
    if (call->shut) {
        s_set_err(err_buf, err_cap, err_len, "%s", BA_STREAM_CLOSED_TEXT);
        code = BA_ERR_CLOSED;
    } else if (call->over) {
        code = BA_ANSWERED;
    } else if (call->write_error != 0) {
        /* A piece that was not written: the exchange is ending under the writer, and says how in
         * a moment. A peer that answered and closed is heard that way. */
        s_wake_drain(&call->wake_write);
        code = BA_PENDING;
    } else if (end != 0 && call->end_asked) {
        /* The piece that filled the content-length ended the body with it. */
        code = BA_OK;
    } else if (call->end_asked) {
        s_set_err(err_buf, err_cap, err_len, "the body of this request is over: nothing is written behind its end");
        code = BA_ERR_INVALID_ARG;
    } else if (call->fixed && len > call->fixed_len - call->written) {
        s_set_err(
            err_buf,
            err_cap,
            err_len,
            "the body is longer than the %" PRIu64 " bytes its content-length says",
            call->fixed_len);
        code = BA_ERR_INVALID_ARG;
    } else if (end != 0 && call->fixed && call->written != call->fixed_len) {
        s_set_err(
            err_buf,
            err_cap,
            err_len,
            "the body ends after %" PRIu64 " bytes, and its content-length says %" PRIu64,
            call->written,
            call->fixed_len);
        code = BA_ERR_INVALID_ARG;
    } else if (!call->writable || call->write_busy || call->crt_stream == NULL) {
        if (!call->settled) {
            s_wake_drain(&call->wake_write);
        }
        code = BA_PENDING;
    } else {
        /* A body with a length is over with the piece that fills it: said with that piece, the
         * peer can answer without waiting for a word more. A body in chunks ends in a chunk of
         * its own, which a piece never is. */
        piece->end = end != 0 || (call->fixed && call->written + len == call->fixed_len);
        struct aws_http_stream_write_data_options options;
        AWS_ZERO_STRUCT(options);
        options.data = piece->stream;
        options.end_stream = piece->end;
        options.on_complete = s_on_piece_written;
        options.user_data = piece;
        aws_atomic_fetch_add(&call->refs, 1); /* the piece's */
        if (aws_http_stream_write_data(call->crt_stream, &options) == AWS_OP_SUCCESS) {
            call->write_busy = true;
            call->deadline = s_now_ns() + call->idle_ns; /* what the caller took to bring it does not count */
            call->written += len;
            call->end_asked = piece->end;
            call->end_asked_ns = s_now_ns();
            piece = NULL; /* the callback's from here */
        } else {
            int error = aws_last_error();
            aws_atomic_fetch_sub(&call->refs, 1); /* the lock is held by a holder of its own */
            if (error == AWS_ERROR_HTTP_STREAM_HAS_COMPLETED) {
                /* The exchange is ending under this write: its outcome is a moment away. */
                call->write_error = error;
                s_wake_drain(&call->wake_write);
                code = BA_PENDING;
            } else {
                s_set_err(err_buf, err_cap, err_len, "body: %s: %s", aws_error_name(error), aws_error_str(error));
                code = BA_ERR_IO;
            }
        }
    }
    aws_mutex_unlock(&call->lock);
    s_piece_destroy(piece);
    return code;
}

/* What ends the wait of a writer: a piece can be handed over, or the exchange has something to
 * say first. */
static bool s_exchange_can_write(void *user_data) {
    struct ba_http_call *call = user_data;
    return call->shut || call->over || (call->writable && !call->write_busy && call->write_error == 0);
}

/* What ends the wait for an answer: the exchange is over and its caller told, or the head of a
 * stream is there (s_call_has_news). */
static bool s_exchange_has_answer(void *user_data) {
    struct ba_http_call *call = user_data;
    return call->shut || call->settled || call->head_ready;
}

/*
 * The wait of a caller that has no descriptor to wait on. With `for_answer` it blocks until the
 * exchange has an answer (blood_aws_exchange_answer); without, until a piece can be handed over
 * or the exchange has something to say first. It returns 1 then, and 0 when `slice_ms` has gone
 * by, of which 0 is a day.
 */
uint32_t blood_aws_exchange_wait(void *entered, uint32_t for_answer, uint64_t slice_ms) {
    struct ba_http_call *call = entered;
    if (call == NULL) {
        return 1;
    }
    uint64_t until = s_now_ns() + s_timeout_ns(slice_ms, BA_MAX_TIMEOUT_MS);
    aws_mutex_lock(&call->lock);
    bool news =
        s_wait_until(&call->cv, &call->lock, until, for_answer != 0 ? s_exchange_has_answer : s_exchange_can_write, call);
    aws_mutex_unlock(&call->lock);
    return news ? 1 : 0;
}

/* Whether a wait of the kind blood_aws_exchange_wait names would end at once: what a caller that
 * waits on the descriptor asks when the descriptor has spoken. */
uint32_t blood_aws_exchange_ready(void *entered, uint32_t for_answer) {
    struct ba_http_call *call = entered;
    if (call == NULL) {
        return 1;
    }
    aws_mutex_lock(&call->lock);
    bool ready = for_answer != 0 ? s_exchange_has_answer(call) : s_exchange_can_write(call);
    if (!ready && !call->settled) {
        s_wake_drain(for_answer != 0 ? &call->wake : &call->wake_write);
    }
    aws_mutex_unlock(&call->lock);
    return ready ? 1 : 0;
}

/* The descriptor that becomes readable when a writer has news: a piece can be handed over, or
 * the exchange has something to say first. -1 where there is none: the writer then waits in
 * blood_aws_exchange_wait. It is the exchange's, and closed with it. */
int32_t blood_aws_exchange_write_fd(void *entered) {
    struct ba_http_call *call = entered;
    if (call == NULL) {
        return -1;
    }
    aws_mutex_lock(&call->lock);
    int32_t fd = (int32_t)call->wake_write.read_fd;
    aws_mutex_unlock(&call->lock);
    return fd;
}

/* Whether the next move is the caller's: the body is open and nothing of it is in flight. The
 * time of an exchange does not run then. A call that goes both ways may send its next event
 * whenever it has one, and a reader that waits for the answer meanwhile is not kept waiting by
 * the peer. */
static bool s_exchange_callers_move_locked(const struct ba_http_call *call) {
    return call->manual && call->writable && !call->write_busy && !call->end_asked && !call->over &&
           call->write_error == 0;
}

/* Nanoseconds until the exchange has waited as long as it waits: for a connection, since the
 * last piece went out, or for the answer. 0 once that time has passed. While the next move is
 * the caller's, the whole of its time is left. */
uint64_t blood_aws_exchange_left_ns(void *entered) {
    struct ba_http_call *call = entered;
    if (call == NULL) {
        return 0;
    }
    aws_mutex_lock(&call->lock);
    int64_t left = s_exchange_callers_move_locked(call) ? (int64_t)call->idle_ns : s_left_ns(call->deadline);
    aws_mutex_unlock(&call->lock);
    return left <= 0 ? 0 : (uint64_t)left;
}

/*
 * The answer of an exchange whose body was written: a result for blood_aws_result_free to
 * release, or NULL with *out_code set.
 *   *out_open == 0: the response is whole, and the exchange is over. Its number still names it,
 *     and is closed as every number is.
 *   *out_open == 1: the response is a stream. What is returned is its head; its body is read
 *     under the number of the exchange (blood_aws_stream_read), which is closed when it is read.
 *   *out_open == 2, with NULL and BA_ERR_INVALID_ARG: the answer was taken before. Nothing
 *     ended here, and the exchange is as it was.
 * Asked before there is an answer, this ends the exchange: as BA_ERR_TIMEOUT when its time is up,
 * and as BA_ERR_CANCELLED when it is not, as blood_aws_http_take does.
 */
void *blood_aws_exchange_answer(
    void *entered,
    uint32_t *out_open,
    int32_t *out_code,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    struct ba_http_call *call = entered;
    s_set_err(err_buf, err_cap, err_len, "%s", "");
    if (out_open != NULL) {
        *out_open = 0;
    }
    if (call == NULL || out_open == NULL || out_code == NULL) {
        if (out_code != NULL) {
            *out_code = BA_ERR_INVALID_ARG;
        }
        return NULL;
    }

    struct ba_result *out = NULL;
    aws_mutex_lock(&call->lock);
    if (call->shut) {
        s_set_err(err_buf, err_cap, err_len, "%s", BA_STREAM_CLOSED_TEXT);
        *out_code = BA_ERR_CLOSED;
    } else if (call->opened || call->taken) {
        s_set_err(err_buf, err_cap, err_len, "the answer of this exchange was taken before");
        *out_code = BA_ERR_INVALID_ARG;
        *out_open = 2; /* nothing ended here: the exchange is as it was */
    } else if (call->head_ready) {
        out = call->result;
        call->result = NULL;
        call->opened = true;
        *out_open = 1;
        *out_code = BA_OK;
    } else if (!call->over) {
        bool connecting = call->connection == NULL;
        bool late = !s_exchange_callers_move_locked(call) && s_left_ns(call->deadline) <= 0;
        bool sent = call->end_written;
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
        } else if (!sent) {
            s_set_err(err_buf, err_cap, err_len, "timed out writing the body of the request");
        } else {
            s_set_err(err_buf, err_cap, err_len, "timed out waiting for the response");
        }
    } else if (call->code != BA_OK) {
        s_set_err(err_buf, err_cap, err_len, "%.*s", (int)call->err_len, call->err);
        *out_code = call->code;
    } else {
        out = call->result;
        call->result = NULL;
        call->taken = true;
        *out_code = BA_OK;
    }
    aws_mutex_unlock(&call->lock);
    return out;
}

/* The clock every deadline in this file is read from, in nanoseconds: for a caller that bounds
 * its own wait between two pieces of a stream. It never goes back. */
uint64_t blood_aws_clock_ns(void) {
    return s_now_ns();
}

/* ------------------------------------------------------------------------------------------ */
/* IAM Identity Center (SSO): the session a profile names, its cached token, and its refresh   */
/* ------------------------------------------------------------------------------------------ */

/*
 * `aws sso login` leaves the token of a session in ~/.aws/sso/cache/<sha1 of its name>.json: the
 * access token, when it expires and, for a session that can be renewed, a refresh token with
 * the client registration it belongs to. The access token is what a service that takes a bearer
 * token is sent, and what the CRT's SSO credentials provider trades for the keys of a role.
 *
 * aws-c-auth reads that file (aws_token_provider_new_sso_session, in a header it does not
 * install) and refuses a token that has expired. It does not renew one: "TODO: Refresh token if
 * it is within refresh window and refreshble", token_provider_sso_session.c, v1.2.1. So the
 * reading is done again here, on the CRT's public functions, with the renewal the AWS SDKs do:
 * CreateToken of SSO OIDC with the grant type refresh_token, and the answer written back to the
 * cache, where the CRT's provider, the AWS CLI and the other SDKs find it. The steps and the
 * numbers are botocore's (tokens.py, SSOTokenProvider and DeferredRefreshableToken, 1.45.8).
 *
 * Nothing here puts a token, a refresh token or a client secret into a message.
 */

/* What the credential chain of a runtime is built as (ba_runtime.chain_kind). */
#define BA_CHAIN_DEFAULT 0 /* the CRT's default chain */
#define BA_CHAIN_SSO 1     /* the environment, then the IAM Identity Center role of the profile */
#define BA_CHAIN_LOGIN 2   /* the environment, then the `aws login` session of the profile */

/* A token that expires within this many seconds is renewed before it is handed out
 * (SSOTokenProvider._REFRESH_WINDOW). */
#define BA_SSO_EARLY_S ((int64_t)15 * 60)

/* After an attempt to renew, none is made for this long, whatever came of it
 * (DeferredRefreshableToken._attempt_timeout). */
#define BA_SSO_ATTEMPT_NS ((uint64_t)60 * 1000 * 1000 * 1000)

/* The longest a caller is kept by the renewal of a token that still holds. */
#define BA_SSO_EARLY_WAIT_NS ((uint64_t)5 * 1000 * 1000 * 1000)

/* The wall clock in seconds since 1970: what `expiresAt` is compared with. */
static int64_t s_wall_s(void) {
    uint64_t now = 0;
    aws_sys_clock_get_ticks(&now);
    return (int64_t)(now / 1000000000ull);
}

static struct aws_byte_cursor s_string_cur(const struct aws_string *text) {
    struct aws_byte_cursor none;
    AWS_ZERO_STRUCT(none);
    return text == NULL ? none : aws_byte_cursor_from_string(text);
}

/* The value of `name` in `profile`, which may be NULL. NULL when it is not set. */
static const struct aws_string *s_profile_value(
    struct aws_allocator *alloc,
    const struct aws_profile *profile,
    const char *name) {

    if (profile == NULL) {
        return NULL;
    }
    struct aws_string *key = aws_string_new_from_c_str(alloc, name);
    if (key == NULL) {
        return NULL;
    }
    const struct aws_profile_property *property = aws_profile_get_property(profile, key);
    aws_string_destroy(key);
    return property == NULL ? NULL : aws_profile_property_get_value(property);
}

/*
 * What the profile the environment selects asks of the chain. The profile provider of aws-c-auth
 * v1.2.1 knows static keys, role_arn and credential_process, and leaves the rest undone ("TODO:
 * SSO (priority 9), legacy SSO (priority 10), and login (priority 11) credentials providers are
 * not yet supported within the profile credentials provider", credentials_provider_profile.c).
 * This is that step.
 *
 * The order is botocore's, which is the AWS CLI's (credentials.py, create_credential_resolver
 * and ProfileProviderBuilder.providers, 1.45.8): a role to assume, a web identity token, IAM
 * Identity Center, the keys of the credentials file, `aws login`, credential_process, the keys of
 * the config file. So a profile that names an IAM Identity Center role (sso_account_id or
 * sso_role_name: the two settings botocore takes as the sign, SSOProvider) signs in through it
 * even with keys beside it, in either file; and one that names a login_session signs in through
 * that unless the credentials file has an access key for it. The comment of aws-c-auth lists
 * static keys before the three, as its priority 1; a profile that is used with the AWS CLI
 * behaves here as it does there.
 *
 * What stays with the CRT's default chain: a profile with role_arn, whatever else it has (the
 * role is assumed by the CRT's profile provider, which does not take an IAM Identity Center
 * profile as the source_profile of a role: that fails as a profile without keys does); a web
 * identity token named by the environment (AWS_WEB_IDENTITY_TOKEN_FILE with AWS_ROLE_ARN),
 * which botocore asks before a profile's session and the default chain asks after a profile
 * without keys; and everything else.
 *
 * The settings are read as the profile provider reads them: the config file and the
 * credentials file, merged. For a login profile *login_session is the session's name, for the
 * caller to destroy.
 */
static int s_chain_kind(struct ba_runtime *rt, struct aws_string **login_session) {
    *login_session = NULL;
    struct aws_byte_cursor none;
    AWS_ZERO_STRUCT(none);
    struct aws_string *config_path = aws_get_config_file_path(rt->alloc, &none);
    struct aws_string *credentials_path = aws_get_credentials_file_path(rt->alloc, &none);
    struct aws_string *name = aws_get_profile_name(rt->alloc, &none);
    struct aws_string *web_identity_file = aws_get_env_nonempty(rt->alloc, "AWS_WEB_IDENTITY_TOKEN_FILE");
    struct aws_string *web_identity_role = aws_get_env_nonempty(rt->alloc, "AWS_ROLE_ARN");
    struct aws_profile_collection *config =
        config_path == NULL ? NULL : aws_profile_collection_new_from_file(rt->alloc, config_path, AWS_PST_CONFIG);
    struct aws_profile_collection *credentials =
        credentials_path == NULL
            ? NULL
            : aws_profile_collection_new_from_file(rt->alloc, credentials_path, AWS_PST_CREDENTIALS);
    struct aws_profile_collection *merged =
        config == NULL && credentials == NULL
            ? NULL
            : aws_profile_collection_new_from_merge(rt->alloc, config, credentials);
    const struct aws_profile *profile =
        merged == NULL || name == NULL ? NULL : aws_profile_collection_get_profile(merged, name);
    const struct aws_profile *in_credentials_file =
        credentials == NULL || name == NULL ? NULL : aws_profile_collection_get_profile(credentials, name);

    int kind = BA_CHAIN_DEFAULT;
    bool web_identity = web_identity_file != NULL && web_identity_role != NULL;
    if (profile != NULL && !web_identity && s_profile_value(rt->alloc, profile, "role_arn") == NULL) {
        const struct aws_string *session = s_profile_value(rt->alloc, profile, "login_session");
        if (s_profile_value(rt->alloc, profile, "sso_account_id") != NULL ||
            s_profile_value(rt->alloc, profile, "sso_role_name") != NULL) {
            kind = BA_CHAIN_SSO;
        } else if (session != NULL && s_profile_value(rt->alloc, in_credentials_file, "aws_access_key_id") == NULL) {
            *login_session = aws_string_new_from_string(rt->alloc, session);
            kind = *login_session == NULL ? BA_CHAIN_DEFAULT : BA_CHAIN_LOGIN;
        }
    }

    aws_string_destroy(web_identity_role);
    aws_string_destroy(web_identity_file);
    aws_profile_collection_release(merged);
    aws_profile_collection_release(credentials);
    aws_profile_collection_release(config);
    aws_string_destroy(name);
    aws_string_destroy(credentials_path);
    aws_string_destroy(config_path);
    return kind;
}

/* The IAM Identity Center session of a profile, and where its token is cached. */
struct ba_sso_session {
    struct aws_string *profile;    /* the profile's name */
    struct aws_string *name;       /* the sso-session; NULL for a profile that names none (the old form) */
    struct aws_string *region;     /* sso_region */
    struct aws_string *token_path; /* the cache file */
};

static void s_sso_session_clean_up(struct ba_sso_session *session) {
    aws_string_destroy(session->profile);
    aws_string_destroy(session->name);
    aws_string_destroy(session->region);
    aws_string_destroy(session->token_path);
    AWS_ZERO_STRUCT(*session);
}

/* <cache directory>/<sha1 of `key`, in hexadecimal>.json, as aws_construct_sso_token_path builds it. */
static struct aws_string *s_sso_token_path(struct ba_runtime *rt, const struct aws_string *key) {
    struct aws_string *path = NULL;
    struct aws_byte_buf text;
    struct aws_byte_buf digest;
    AWS_ZERO_STRUCT(text);
    AWS_ZERO_STRUCT(digest);
    struct aws_string *home = NULL;
    struct aws_byte_cursor slash = aws_byte_cursor_from_c_str("/");
    struct aws_byte_cursor json = aws_byte_cursor_from_c_str(".json");
    struct aws_byte_cursor key_cursor = aws_byte_cursor_from_string(key);

    if (aws_byte_buf_init(&text, rt->alloc, 256) || aws_byte_buf_init(&digest, rt->alloc, AWS_SHA1_LEN)) {
        goto done;
    }
    if (rt->sso_cache_dir != NULL) {
        struct aws_byte_cursor dir = aws_byte_cursor_from_string(rt->sso_cache_dir);
        if (aws_byte_buf_append_dynamic(&text, &dir)) {
            goto done;
        }
    } else {
        struct aws_byte_cursor under_home = aws_byte_cursor_from_c_str("/.aws/sso/cache");
        home = aws_get_home_directory(rt->alloc);
        if (home == NULL) {
            goto done;
        }
        struct aws_byte_cursor home_cursor = aws_byte_cursor_from_string(home);
        if (aws_byte_buf_append_dynamic(&text, &home_cursor) || aws_byte_buf_append_dynamic(&text, &under_home)) {
            goto done;
        }
    }
    if (aws_byte_buf_append_dynamic(&text, &slash) || aws_sha1_compute(rt->alloc, &key_cursor, &digest, 0)) {
        goto done;
    }
    struct aws_byte_cursor digest_cursor = aws_byte_cursor_from_buf(&digest);
    if (aws_hex_encode_append_dynamic(&digest_cursor, &text) || aws_byte_buf_append_dynamic(&text, &json)) {
        goto done;
    }
    aws_normalize_directory_separator(&text);
    path = aws_string_new_from_buf(rt->alloc, &text);

done:
    aws_string_destroy(home);
    aws_byte_buf_clean_up(&digest);
    aws_byte_buf_clean_up(&text);
    return path;
}

/*
 * The session of the profile `name` in the config file `config_path`: BA_OK with *out filled,
 * for s_sso_session_clean_up, or BA_ERR_CREDENTIALS with what is missing. Called with sso_lock
 * held (s_sso_session_get), which guards where blood_aws_sso_look_in says to look. With `with_old_form`, a profile that names no
 * sso_session and has sso_start_url and sso_region of its own is taken too: its token is cached
 * under the start URL, and cannot be renewed. That form gives credentials and no bearer token
 * (botocore tokens.py: a profile without sso_session has no SSO token provider).
 *
 * What is asked of the settings is what aws-c-auth asks (token_provider_sso_session.c,
 * token_provider_sso_profile.c), so that this reads the file the CRT's provider reads.
 */
static int32_t s_sso_session_load(
    struct ba_runtime *rt,
    const struct aws_string *config_path,
    const struct aws_string *name,
    bool with_old_form,
    struct ba_sso_session *out,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    AWS_ZERO_STRUCT(*out);
    int32_t code = BA_ERR_CREDENTIALS;
    struct aws_profile_collection *config = NULL;
    const char *profile_text = aws_string_c_str(name);
    const char *path_text = aws_string_c_str(config_path);
    config = aws_profile_collection_new_from_file(rt->alloc, config_path, AWS_PST_CONFIG);
    if (config == NULL) {
        s_set_err(err_buf, err_cap, err_len, "no IAM Identity Center session: the config file %s could not be read", path_text);
        goto done;
    }
    const struct aws_profile *profile = aws_profile_collection_get_profile(config, name);
    if (profile == NULL) {
        s_set_err(err_buf, err_cap, err_len, "no IAM Identity Center session: %s has no profile `%s`", path_text, profile_text);
        goto done;
    }

    const struct aws_string *session_name = s_profile_value(rt->alloc, profile, "sso_session");
    const struct aws_string *profile_region = s_profile_value(rt->alloc, profile, "sso_region");
    const struct aws_string *profile_url = s_profile_value(rt->alloc, profile, "sso_start_url");
    const struct aws_string *region = NULL;
    const struct aws_string *cached_under = NULL;
    if (session_name != NULL) {
        const struct aws_profile *section =
            aws_profile_collection_get_section(config, AWS_PROFILE_SECTION_TYPE_SSO_SESSION, session_name);
        const char *session_text = aws_string_c_str(session_name);
        if (section == NULL) {
            s_set_err(
                err_buf, err_cap, err_len, "profile `%s` names the sso-session `%s`, and %s has no such section",
                profile_text, session_text, path_text);
            goto done;
        }
        region = s_profile_value(rt->alloc, section, "sso_region");
        const struct aws_string *url = s_profile_value(rt->alloc, section, "sso_start_url");
        if (region == NULL || url == NULL) {
            s_set_err(
                err_buf, err_cap, err_len, "the sso-session `%s` of profile `%s` lacks %s", session_text, profile_text,
                region == NULL ? "sso_region" : "sso_start_url");
            goto done;
        }
        if ((profile_region != NULL && !aws_string_eq(profile_region, region)) ||
            (profile_url != NULL && !aws_string_eq(profile_url, url))) {
            s_set_err(
                err_buf, err_cap, err_len,
                "profile `%s` and its sso-session `%s` give different values for sso_region or sso_start_url",
                profile_text, session_text);
            goto done;
        }
        cached_under = session_name;
        out->name = aws_string_new_from_string(rt->alloc, session_name);
    } else if (with_old_form && profile_region != NULL && profile_url != NULL) {
        region = profile_region;
        cached_under = profile_url;
    } else if (with_old_form) {
        s_set_err(
            err_buf, err_cap, err_len,
            "profile `%s` names no sso_session, and lacks sso_start_url or sso_region for the form without one",
            profile_text);
        goto done;
    } else {
        s_set_err(
            err_buf, err_cap, err_len,
            "profile `%s` names no sso_session: a bearer token comes from the IAM Identity Center session of a profile",
            profile_text);
        goto done;
    }

    out->profile = aws_string_new_from_string(rt->alloc, name);
    out->region = aws_string_new_from_string(rt->alloc, region);
    out->token_path = s_sso_token_path(rt, cached_under);
    if (out->profile == NULL || out->region == NULL || out->token_path == NULL ||
        (session_name != NULL && out->name == NULL)) {
        s_set_err(err_buf, err_cap, err_len, "the cache file of the IAM Identity Center session could not be named");
        s_sso_session_clean_up(out);
        code = BA_ERR_INTERNAL;
        goto done;
    }
    code = BA_OK;

done:
    aws_profile_collection_release(config);
    return code;
}

/*
 * A cached token, in memory of its own: nothing here points into what the file was parsed to,
 * and every member is wiped when it is let go.
 */
struct ba_sso_token {
    struct aws_byte_buf access_token;
    int64_t expires_s; /* expiresAt, in seconds since 1970 */
    /* What a renewal takes. `renewable` says all four are there. */
    bool renewable;
    struct aws_byte_buf client_id;
    struct aws_byte_buf client_secret;
    struct aws_byte_buf refresh_token;
    int64_t registration_expires_s;
};

static void s_sso_token_clean_up(struct ba_sso_token *token) {
    aws_byte_buf_clean_up_secure(&token->access_token);
    aws_byte_buf_clean_up_secure(&token->client_id);
    aws_byte_buf_clean_up_secure(&token->client_secret);
    aws_byte_buf_clean_up_secure(&token->refresh_token);
    AWS_ZERO_STRUCT(*token);
}

/* A copy of `from` in `to`, which holds nothing yet. */
static int s_secret_copy(struct aws_allocator *alloc, struct aws_byte_buf *to, struct aws_byte_cursor from) {
    AWS_ZERO_STRUCT(*to);
    return from.len == 0 ? AWS_OP_SUCCESS : aws_byte_buf_init_copy_from_cursor(to, alloc, from);
}

/* A copy of `from` in `to`, for s_sso_token_clean_up; AWS_OP_ERR leaves `to` empty. */
static int s_sso_token_copy(struct aws_allocator *alloc, struct ba_sso_token *to, const struct ba_sso_token *from) {
    AWS_ZERO_STRUCT(*to);
    to->expires_s = from->expires_s;
    to->renewable = from->renewable;
    to->registration_expires_s = from->registration_expires_s;
    if (s_secret_copy(alloc, &to->access_token, aws_byte_cursor_from_buf(&from->access_token)) ||
        s_secret_copy(alloc, &to->client_id, aws_byte_cursor_from_buf(&from->client_id)) ||
        s_secret_copy(alloc, &to->client_secret, aws_byte_cursor_from_buf(&from->client_secret)) ||
        s_secret_copy(alloc, &to->refresh_token, aws_byte_cursor_from_buf(&from->refresh_token))) {
        s_sso_token_clean_up(to);
        return AWS_OP_ERR;
    }
    return AWS_OP_SUCCESS;
}

/*
 * The cache file and the answer of SSO OIDC are parsed by the CRT (cJSON), into memory that it
 * frees as it is. So the strings of such a tree are overwritten before the tree is let go:
 * aws_json_value_get_string hands out the tree's own bytes. The names of the members stay; a
 * tree that the parser gave up on halfway is freed by the parser, as it is.
 */
static void s_json_wipe(const struct aws_json_value *value);

static int s_json_wipe_member(
    const struct aws_byte_cursor *name,
    const struct aws_json_value *value,
    bool *go_on,
    void *user_data) {

    (void)name;
    (void)user_data;
    *go_on = true;
    s_json_wipe(value);
    return AWS_OP_SUCCESS;
}

static int s_json_wipe_element(size_t index, const struct aws_json_value *value, bool *go_on, void *user_data) {
    (void)index;
    (void)user_data;
    *go_on = true;
    s_json_wipe(value);
    return AWS_OP_SUCCESS;
}

static void s_json_wipe(const struct aws_json_value *value) {
    struct aws_byte_cursor text;
    if (value == NULL) {
        return;
    }
    if (aws_json_value_is_string(value)) {
        if (aws_json_value_get_string(value, &text) == AWS_OP_SUCCESS && text.len > 0) {
            aws_secure_zero((void *)text.ptr, text.len);
        }
    } else if (aws_json_value_is_object(value)) {
        aws_json_const_iterate_object(value, s_json_wipe_member, NULL);
    } else if (aws_json_value_is_array(value)) {
        aws_json_const_iterate_array(value, s_json_wipe_element, NULL);
    }
}

static void s_json_destroy_secure(struct aws_json_value *value) {
    if (value != NULL) {
        s_json_wipe(value);
        aws_json_value_destroy(value);
    }
}

static int s_put(struct aws_byte_buf *out, const char *text) {
    struct aws_byte_cursor cursor = aws_byte_cursor_from_c_str(text);
    return aws_byte_buf_append_dynamic_secure(out, &cursor);
}

/* `text` as a JSON string, quotes included. A buffer that grows wipes what it leaves. */
static int s_json_write_text(struct aws_byte_buf *out, struct aws_byte_cursor text) {
    if (aws_byte_buf_append_byte_dynamic_secure(out, '"')) {
        return AWS_OP_ERR;
    }
    for (size_t i = 0; i < text.len; ++i) {
        uint8_t c = text.ptr[i];
        char escaped[8];
        const char *as = NULL;
        switch (c) {
            case '"':
                as = "\\\"";
                break;
            case '\\':
                as = "\\\\";
                break;
            case '\b':
                as = "\\b";
                break;
            case '\f':
                as = "\\f";
                break;
            case '\n':
                as = "\\n";
                break;
            case '\r':
                as = "\\r";
                break;
            case '\t':
                as = "\\t";
                break;
            default:
                if (c < 0x20) {
                    snprintf(escaped, sizeof(escaped), "\\u%04x", (unsigned)c);
                    as = escaped;
                }
        }
        if (as != NULL ? s_put(out, as) : aws_byte_buf_append_byte_dynamic_secure(out, c)) {
            return AWS_OP_ERR;
        }
    }
    return aws_byte_buf_append_byte_dynamic_secure(out, '"');
}

/*
 * `value` as JSON text without spaces, appended to `out`. The CRT's own aws_byte_buf_append_json_string
 * prints into memory that it frees as it is, with every secret of the tree in it: this one
 * writes to `out` only.
 */
struct ba_json_writer {
    struct aws_byte_buf *out;
    bool first;
    bool failed;
};

static int s_json_write(const struct aws_json_value *value, struct aws_byte_buf *out);

static int s_json_write_member(
    const struct aws_byte_cursor *name,
    const struct aws_json_value *value,
    bool *go_on,
    void *user_data) {

    struct ba_json_writer *writer = user_data;
    if ((!writer->first && s_put(writer->out, ",")) || s_json_write_text(writer->out, *name) || s_put(writer->out, ":") ||
        s_json_write(value, writer->out)) {
        writer->failed = true;
    }
    writer->first = false;
    *go_on = !writer->failed;
    return AWS_OP_SUCCESS;
}

static int s_json_write_element(size_t index, const struct aws_json_value *value, bool *go_on, void *user_data) {
    (void)index;
    struct ba_json_writer *writer = user_data;
    if ((!writer->first && s_put(writer->out, ",")) || s_json_write(value, writer->out)) {
        writer->failed = true;
    }
    writer->first = false;
    *go_on = !writer->failed;
    return AWS_OP_SUCCESS;
}

static int s_json_write(const struct aws_json_value *value, struct aws_byte_buf *out) {
    struct ba_json_writer writer = {.out = out, .first = true, .failed = false};
    struct aws_byte_cursor text;
    double number = 0;
    bool truth = false;
    char digits[40];
    if (aws_json_value_is_string(value)) {
        return aws_json_value_get_string(value, &text) == AWS_OP_SUCCESS ? s_json_write_text(out, text) : AWS_OP_ERR;
    }
    if (aws_json_value_is_object(value)) {
        return s_put(out, "{") || aws_json_const_iterate_object(value, s_json_write_member, &writer) || writer.failed ||
                       s_put(out, "}")
                   ? AWS_OP_ERR
                   : AWS_OP_SUCCESS;
    }
    if (aws_json_value_is_array(value)) {
        return s_put(out, "[") || aws_json_const_iterate_array(value, s_json_write_element, &writer) || writer.failed ||
                       s_put(out, "]")
                   ? AWS_OP_ERR
                   : AWS_OP_SUCCESS;
    }
    if (aws_json_value_is_number(value)) {
        if (aws_json_value_get_number(value, &number) != AWS_OP_SUCCESS) {
            return AWS_OP_ERR;
        }
        /* A whole number as one, anything else with the digits that give the same number back. */
        if (number >= -9007199254740992.0 && number <= 9007199254740992.0 && (double)(int64_t)number == number) {
            snprintf(digits, sizeof(digits), "%" PRId64, (int64_t)number);
        } else {
            snprintf(digits, sizeof(digits), "%.17g", number);
        }
        return s_put(out, digits);
    }
    if (aws_json_value_is_boolean(value)) {
        return aws_json_value_get_boolean(value, &truth) == AWS_OP_SUCCESS ? s_put(out, truth ? "true" : "false") : AWS_OP_ERR;
    }
    return aws_json_value_is_null(value) ? s_put(out, "null") : AWS_OP_ERR;
}

/* The member `name` of `object` when it is a string that is not empty. */
static bool s_json_text(const struct aws_json_value *object, const char *name, struct aws_byte_cursor *out) {
    struct aws_json_value *value = aws_json_value_get_from_object_c_str(object, name);
    return value != NULL && aws_json_value_is_string(value) && aws_json_value_get_string(value, out) == AWS_OP_SUCCESS &&
           out->len > 0;
}

/*
 * The member `name` of `object` when it is a time, in the format aws_sso_token_new_from_file
 * reads (ISO 8601). A time that ends in `UTC`, as early versions of the AWS CLI wrote it, is
 * read as one that ends in `Z`: botocore's parser takes it, and so the AWS CLI does.
 */
static bool s_json_time(const struct aws_json_value *object, const char *name, int64_t *out) {
    struct aws_byte_cursor text;
    struct aws_date_time when;
    char zulu[40];
    if (!s_json_text(object, name, &text)) {
        return false;
    }
    if (text.len > 3 && text.len < sizeof(zulu) - 1 && memcmp(text.ptr + text.len - 3, "UTC", 3) == 0) {
        memcpy(zulu, text.ptr, text.len - 3);
        zulu[text.len - 3] = 'Z';
        text = aws_byte_cursor_from_array(zulu, text.len - 2);
    }
    if (aws_date_time_init_from_str_cursor(&when, &text, AWS_DATE_FORMAT_ISO_8601) != AWS_OP_SUCCESS) {
        return false;
    }
    *out = (int64_t)aws_date_time_as_epoch_secs(&when);
    return true;
}

/* A token is sent in a header: one with a line break or another control character in it is none. */
static bool s_is_token_text(struct aws_byte_cursor text) {
    for (size_t i = 0; i < text.len; ++i) {
        if (text.ptr[i] < 0x20 || text.ptr[i] == 0x7f) {
            return false;
        }
    }
    return true;
}

/* A cache file is a few kilobytes: one that is longer than this is not one. */
#define BA_SSO_FILE_CAP ((size_t)1024 * 1024)

/*
 * The contents of the file `path` in `out`, for aws_byte_buf_clean_up_secure. Read without a
 * buffer in between where the system has such a read: the CRT's aws_byte_buf_init_from_file
 * goes through one of the C library, which is freed with the file in it.
 */
static int s_read_private_file(struct aws_allocator *alloc, const struct aws_string *path, struct aws_byte_buf *out) {
    AWS_ZERO_STRUCT(*out);
#if defined(_WIN32)
    return aws_byte_buf_init_from_file(out, alloc, aws_string_c_str(path));
#else
    int result = AWS_OP_ERR;
    struct stat status;
    int fd = open(aws_string_c_str(path), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return AWS_OP_ERR;
    }
    if (fstat(fd, &status) == 0 && S_ISREG(status.st_mode) && status.st_size >= 0 && (size_t)status.st_size <= BA_SSO_FILE_CAP &&
        aws_byte_buf_init(out, alloc, (size_t)status.st_size + 1) == AWS_OP_SUCCESS) {
        /* A file that grows while it is read is read as far as it was long. */
        for (;;) {
            ssize_t n = out->len == out->capacity ? 0 : read(fd, out->buffer + out->len, out->capacity - out->len);
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n >= 0) {
                out->len += (size_t)n;
            }
            if (n <= 0) {
                result = n == 0 ? AWS_OP_SUCCESS : AWS_OP_ERR;
                break;
            }
        }
    }
    close(fd);
    if (result != AWS_OP_SUCCESS) {
        aws_byte_buf_clean_up_secure(out);
    }
    return result;
#endif
}

#define BA_SSO_FILE_OK 0
#define BA_SSO_FILE_ABSENT 1  /* no file, or one that cannot be read */
#define BA_SSO_FILE_INVALID 2 /* not JSON, or without accessToken or expiresAt */

/*
 * Reads the cache file `path`: BA_SSO_FILE_OK with *out filled, for s_sso_token_clean_up. With
 * `root_out`, what the file was parsed to is handed over too, for s_json_destroy_secure.
 */
static int s_sso_file_read(
    struct aws_allocator *alloc,
    const struct aws_string *path,
    struct aws_json_value **root_out,
    struct ba_sso_token *out) {

    AWS_ZERO_STRUCT(*out);
    if (root_out != NULL) {
        *root_out = NULL;
    }
    struct aws_byte_buf contents;
    AWS_ZERO_STRUCT(contents);
    if (s_read_private_file(alloc, path, &contents) != AWS_OP_SUCCESS) {
        return BA_SSO_FILE_ABSENT;
    }
    struct aws_json_value *root = aws_json_value_new_from_string(alloc, aws_byte_cursor_from_buf(&contents));
    aws_byte_buf_clean_up_secure(&contents);

    int read = BA_SSO_FILE_INVALID;
    struct aws_byte_cursor access_token, refresh_token, client_id, client_secret;
    if (root != NULL && aws_json_value_is_object(root) && s_json_text(root, "accessToken", &access_token) &&
        s_is_token_text(access_token) && s_json_time(root, "expiresAt", &out->expires_s)) {
        out->renewable = s_json_text(root, "refreshToken", &refresh_token) && s_json_text(root, "clientId", &client_id) &&
                         s_json_text(root, "clientSecret", &client_secret) &&
                         s_json_time(root, "registrationExpiresAt", &out->registration_expires_s);
        if (s_secret_copy(alloc, &out->access_token, access_token) == AWS_OP_SUCCESS &&
            (!out->renewable || (s_secret_copy(alloc, &out->refresh_token, refresh_token) == AWS_OP_SUCCESS &&
                                 s_secret_copy(alloc, &out->client_id, client_id) == AWS_OP_SUCCESS &&
                                 s_secret_copy(alloc, &out->client_secret, client_secret) == AWS_OP_SUCCESS))) {
            read = BA_SSO_FILE_OK;
        }
    }
    if (read == BA_SSO_FILE_OK && root_out != NULL) {
        *root_out = root;
    } else {
        s_json_destroy_secure(root);
    }
    if (read != BA_SSO_FILE_OK) {
        s_sso_token_clean_up(out);
    }
    return read;
}

/* When a file was written, how long it is and which one it is: what tells a file that was
 * written again from the one that was read. */
struct ba_file_stamp {
    bool there;
    int64_t mtime_s;
    int64_t mtime_ns;
    uint64_t size;
    uint64_t node;
    int64_t seen_s; /* the wall clock when this was taken */
};

static void s_file_stamp(struct aws_allocator *alloc, const struct aws_string *path, struct ba_file_stamp *out) {
    AWS_ZERO_STRUCT(*out);
    out->seen_s = s_wall_s();
#if defined(_WIN32)
    /* Not compiled where this was written. */
    struct aws_wstring *wide = aws_string_convert_to_wstring(alloc, path);
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (wide != NULL && GetFileAttributesExW(aws_wstring_c_str(wide), GetFileExInfoStandard, &data)) {
        /* In units of 100 ns since 1601. */
        uint64_t ticks = ((uint64_t)data.ftLastWriteTime.dwHighDateTime << 32) | data.ftLastWriteTime.dwLowDateTime;
        out->there = true;
        out->mtime_s = (int64_t)(ticks / 10000000ull) - 11644473600ll;
        out->mtime_ns = (int64_t)(ticks % 10000000ull) * 100;
        out->size = ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
    }
    if (wide != NULL) {
        aws_wstring_destroy(wide);
    }
#else
    (void)alloc;
    struct stat status;
    if (stat(aws_string_c_str(path), &status) == 0) {
        out->there = true;
        out->mtime_s = (int64_t)status.st_mtime;
#if defined(__APPLE__)
        out->mtime_ns = (int64_t)status.st_mtimespec.tv_nsec;
#else
        out->mtime_ns = (int64_t)status.st_mtim.tv_nsec;
#endif
        out->size = (uint64_t)status.st_size;
        out->node = (uint64_t)status.st_ino;
    }
#endif
}

static bool s_file_stamp_same(const struct ba_file_stamp *a, const struct ba_file_stamp *b) {
    return a->there == b->there &&
           (!a->there || (a->mtime_s == b->mtime_s && a->mtime_ns == b->mtime_ns && a->size == b->size && a->node == b->node));
}

/* A file that was written in the two seconds before it was looked at may be written again
 * without its time changing, where a file system counts in whole seconds: such a stamp says
 * nothing yet, and the file is read again. */
static bool s_file_stamp_settled(const struct ba_file_stamp *stamp) {
    return !stamp->there || stamp->mtime_s + 2 <= stamp->seen_s;
}

/* `when` as 2026-01-31T12:00:00Z, the form the AWS CLI and botocore write `expiresAt` in. */
static void s_time_text(int64_t when, char *out, size_t cap) {
    struct aws_date_time date;
    aws_date_time_init_epoch_secs(&date, (double)when);
    struct aws_byte_buf text = aws_byte_buf_from_empty_array(out, cap - 1);
    if (aws_date_time_to_utc_time_str(&date, AWS_DATE_FORMAT_ISO_8601, &text) != AWS_OP_SUCCESS) {
        text.len = 0;
    }
    out[text.len] = '\0';
}

/*
 * Puts `text` in the file `path`, which only its owner may read. It is written under another
 * name first and then given this one: whoever reads meanwhile finds the old token or the new
 * one, never a part of one (botocore's JSONFileCache does the same). A write that fails leaves
 * the old file as it was.
 */
static int s_write_private_file(struct aws_allocator *alloc, const struct aws_string *path, struct aws_byte_cursor text) {
    int result = AWS_OP_ERR;
    uint64_t random = 0;
    char suffix[40];
    struct aws_byte_buf name;
    AWS_ZERO_STRUCT(name);
    struct aws_string *beside = NULL;
    struct aws_byte_cursor path_cursor = aws_byte_cursor_from_string(path);
    if (aws_device_random_u64(&random) != AWS_OP_SUCCESS) {
        return AWS_OP_ERR;
    }
    snprintf(suffix, sizeof(suffix), ".%016" PRIx64 ".tmp", random);
    struct aws_byte_cursor suffix_cursor = aws_byte_cursor_from_c_str(suffix);
    if (aws_byte_buf_init_copy_from_cursor(&name, alloc, path_cursor) ||
        aws_byte_buf_append_dynamic(&name, &suffix_cursor) ||
        (beside = aws_string_new_from_buf(alloc, &name)) == NULL) {
        goto done;
    }
#if defined(_WIN32)
    /* Not compiled where this was written. The new file is made under a name nothing has yet,
     * flushed, and then put in the place of the old one in one step that waits for the disk: a
     * move that fails leaves the old file as it was. */
    struct aws_wstring *wide_beside = aws_string_convert_to_wstring(alloc, beside);
    struct aws_wstring *wide_path = aws_string_convert_to_wstring(alloc, path);
    HANDLE file = wide_beside == NULL || wide_path == NULL
                      ? INVALID_HANDLE_VALUE
                      : CreateFileW(
                            aws_wstring_c_str(wide_beside), GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file != INVALID_HANDLE_VALUE) {
        bool written = true;
        size_t at = 0;
        while (written && at < text.len) {
            DWORD n = 0;
            DWORD want = text.len - at > 65536 ? 65536 : (DWORD)(text.len - at);
            written = WriteFile(file, text.ptr + at, want, &n, NULL) != 0 && n > 0;
            at += n;
        }
        written = FlushFileBuffers(file) != 0 && written;
        written = CloseHandle(file) != 0 && written;
        if (written &&
            MoveFileExW(
                aws_wstring_c_str(wide_beside), aws_wstring_c_str(wide_path),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0) {
            result = AWS_OP_SUCCESS;
        } else {
            DeleteFileW(aws_wstring_c_str(wide_beside));
        }
    }
    if (wide_beside != NULL) {
        aws_wstring_destroy(wide_beside);
    }
    if (wide_path != NULL) {
        aws_wstring_destroy(wide_path);
    }
#else
    int fd = open(aws_string_c_str(beside), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        goto done;
    }
    bool written = true;
    size_t at = 0;
    while (written && at < text.len) {
        ssize_t n = write(fd, text.ptr + at, text.len - at);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        written = n > 0;
        at += written ? (size_t)n : 0;
    }
    written = fsync(fd) == 0 && written;
    written = close(fd) == 0 && written;
    if (written && rename(aws_string_c_str(beside), aws_string_c_str(path)) == 0) {
        result = AWS_OP_SUCCESS;
    } else {
        unlink(aws_string_c_str(beside));
    }
#endif

done:
    aws_string_destroy(beside);
    aws_byte_buf_clean_up(&name);
    return result;
}

/*
 * The host name of SSO OIDC ends as the partition of the region does. The model's rule is
 * https://oidc.{Region}.{PartitionResult#dnsSuffix} (sso-oidc-2019-06-10.json); the partitions
 * and their prefixes are the table of aws-c-auth, credentials_utils.c, v1.2.1, which the CRT's
 * own SSO provider builds portal.sso.<region>.<suffix> from.
 */
static const char *s_dns_suffix(const struct aws_string *region) {
    static const char *const table[][2] = {
        {"cn-", "amazonaws.com.cn"},  {"eusc-", "amazonaws.eu"},      {"us-iso-", "c2s.ic.gov"},
        {"us-isob-", "sc2s.sgov.gov"}, {"eu-isoe-", "cloud.adc-e.uk"}, {"us-isof-", "csp.hci.ic.gov"},
    };
    struct aws_byte_cursor name = aws_byte_cursor_from_string(region);
    for (size_t i = 0; i < AWS_ARRAY_SIZE(table); ++i) {
        struct aws_byte_cursor prefix = aws_byte_cursor_from_c_str(table[i][0]);
        if (aws_byte_cursor_starts_with(&name, &prefix)) {
            return table[i][1];
        }
    }
    return "amazonaws.com";
}

/* A region is letters, digits and hyphens: anything else in sso_region would be part of a host name. */
static bool s_is_region(const struct aws_string *region) {
    struct aws_byte_cursor name = aws_byte_cursor_from_string(region);
    for (size_t i = 0; i < name.len; ++i) {
        uint8_t c = name.ptr[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) {
            return false;
        }
    }
    return name.len > 0 && name.len <= 63;
}

/* Sets the member `name` of `object` to the string `value`, in place of what it was. */
static int s_json_set_text(
    struct aws_allocator *alloc,
    struct aws_json_value *object,
    const char *name,
    struct aws_byte_cursor value) {

    struct aws_json_value *text = aws_json_value_new_string(alloc, value);
    if (text == NULL) {
        return AWS_OP_ERR;
    }
    if (aws_json_value_has_key_c_str(object, name)) {
        s_json_wipe(aws_json_value_get_from_object_c_str(object, name));
        aws_json_value_remove_from_object_c_str(object, name);
    }
    if (aws_json_value_add_to_object_c_str(object, name, text) != AWS_OP_SUCCESS) {
        s_json_destroy_secure(text);
        return AWS_OP_ERR;
    }
    return AWS_OP_SUCCESS;
}

/*
 * The host of `url` when it is one of `scheme` (as in "https://") with a host, an optional port
 * and nothing before the host: a URL with a name and a password in it is none, and neither is
 * one with a space or a control character anywhere.
 */
static bool s_url_host(struct aws_byte_cursor url, const char *scheme, struct aws_byte_cursor *host) {
    size_t scheme_len = strlen(scheme);
    if (url.len <= scheme_len || memcmp(url.ptr, scheme, scheme_len) != 0) {
        return false;
    }
    size_t end = scheme_len;
    for (size_t i = 0; i < url.len; ++i) {
        if (url.ptr[i] <= 0x20 || url.ptr[i] >= 0x7f) {
            return false;
        }
    }
    while (end < url.len && url.ptr[end] != '/' && url.ptr[end] != '?' && url.ptr[end] != '#') {
        if (url.ptr[end] == '@' || url.ptr[end] == '\\') {
            return false;
        }
        ++end;
    }
    size_t at = scheme_len;
    if (at < end && url.ptr[at] == '[') {
        while (at < end && url.ptr[at] != ']') {
            ++at;
        }
        if (at == end) {
            return false;
        }
        ++at;
    } else {
        while (at < end && url.ptr[at] != ':') {
            ++at;
        }
    }
    *host = aws_byte_cursor_from_array(url.ptr + scheme_len, at - scheme_len);
    if (at < end) {
        /* A port: a colon and digits. */
        if (url.ptr[at] != ':' || at + 1 == end) {
            return false;
        }
        for (size_t i = at + 1; i < end; ++i) {
            if (url.ptr[i] < '0' || url.ptr[i] > '9') {
                return false;
            }
        }
    }
    return host->len > 0;
}

/* Whether `url` is an http or https URL of this machine: 127.0.0.1, [::1] or localhost. */
static bool s_url_is_loopback(struct aws_byte_cursor url) {
    struct aws_byte_cursor host;
    if (!s_url_host(url, "http://", &host) && !s_url_host(url, "https://", &host)) {
        return false;
    }
    return aws_byte_cursor_eq_c_str(&host, "127.0.0.1") || aws_byte_cursor_eq_c_str(&host, "[::1]") ||
           aws_byte_cursor_eq_c_str_ignore_case(&host, "localhost");
}

/* The longest address of SSO OIDC, `/token` included. */
#define BA_SSO_URL_CAP 256

/*
 * Where CreateToken is sent, in `url` (BA_SSO_URL_CAP bytes): false with `why`.
 *
 * It is https://oidc.<sso_region>.<suffix>/token, built from a region that is checked to be the
 * name of one. Two things put another address in its place. AWS_ENDPOINT_URL_SSO_OIDC, the
 * variable the AWS SDKs and the AWS CLI take for this service (botocore makes its SSO OIDC
 * client as any other, so the variable applies there): it has to be an https URL, or one of this
 * machine, since what is sent is a client secret and a refresh token. And the address a check
 * gave with blood_aws_sso_look_in, which is one of this machine. The variable AWS_ENDPOINT_URL
 * and the `endpoint_url` of a profile, which botocore takes too, are not looked at.
 *
 * Called with sso_lock held.
 */
static bool s_sso_oidc_url(struct ba_runtime *rt, const struct ba_sso_session *session, char *url, char *why, size_t why_cap) {
    if (rt->sso_oidc_url != NULL) {
        snprintf(url, BA_SSO_URL_CAP, "%s", aws_string_c_str(rt->sso_oidc_url));
        return true;
    }
    struct aws_string *named = aws_get_env_nonempty(rt->alloc, "AWS_ENDPOINT_URL_SSO_OIDC");
    if (named != NULL) {
        struct aws_byte_cursor base = aws_byte_cursor_from_string(named);
        struct aws_byte_cursor host;
        while (base.len > 0 && base.ptr[base.len - 1] == '/') {
            --base.len;
        }
        bool taken = (s_url_host(base, "https://", &host) || s_url_is_loopback(base)) && base.len + sizeof("/token") <= BA_SSO_URL_CAP;
        if (taken) {
            snprintf(url, BA_SSO_URL_CAP, "%.*s/token", (int)base.len, (const char *)base.ptr);
        } else {
            snprintf(why, why_cap, "AWS_ENDPOINT_URL_SSO_OIDC is not an https URL, or is too long");
        }
        aws_string_destroy(named);
        return taken;
    }
    if (!s_is_region(session->region)) {
        snprintf(why, why_cap, "sso_region is not the name of a region");
        return false;
    }
    snprintf(url, BA_SSO_URL_CAP, "https://oidc.%s.%s/token", aws_string_c_str(session->region), s_dns_suffix(session->region));
    return true;
}

#define BA_SSO_RENEWED 0   /* SSO OIDC gave a new token */
#define BA_SSO_REFUSED 1   /* it was asked and gave none, or could not be reached */
#define BA_SSO_NOT_ASKED 2 /* nothing was sent: no time, no memory, a runtime that is closed */

/*
 * Asks SSO OIDC at `url` for a new token with the refresh token of `held`, until `until` at the
 * latest. BA_SSO_RENEWED fills *got, for s_sso_token_clean_up: the new token, the refresh token
 * that came with it if one did, and the client of `held`. Anything else comes with `why`, a few
 * words that hold no secret, and *timed_out says whether it was the time that ran out.
 *
 * The caller is the only one renewing (ba_runtime.sso_refreshing), and holds no lock.
 *
 * The request is CreateToken of SSO OIDC (POST /token, not signed: `smithy.api#auth: []` in the
 * model), with the four members botocore sends. It goes out as any request of this runtime does:
 * over its pools, and through the proxy the environment names. Of the answer, accessToken and
 * expiresIn are taken, and refreshToken when there is one.
 *
 * The body is written here and wiped here, and so is the answer. The copies the transport makes
 * of both on their way (the request the CRT holds while it is sent, the buffers of TLS) are not.
 */
static int s_sso_renew(
    struct ba_runtime *rt,
    const char *url,
    const struct ba_sso_token *held,
    uint64_t until,
    struct ba_sso_token *got,
    bool *timed_out,
    char *why,
    size_t why_cap) {

    int outcome = BA_SSO_NOT_ASKED;
    struct aws_json_value *answer = NULL;
    struct ba_result *result = NULL;
    struct aws_byte_buf body;
    AWS_ZERO_STRUCT(body);
    AWS_ZERO_STRUCT(*got);
    *timed_out = false;
    static const char headers[] = "content-type\napplication/json\n";
    uint8_t err[BA_MESSAGE_CAP];
    size_t err_len = 0;
    snprintf(why, why_cap, "out of memory");

    if (aws_byte_buf_init(&body, rt->alloc, 1024) || s_put(&body, "{\"grantType\":\"refresh_token\",\"clientId\":") ||
        s_json_write_text(&body, aws_byte_cursor_from_buf(&held->client_id)) || s_put(&body, ",\"clientSecret\":") ||
        s_json_write_text(&body, aws_byte_cursor_from_buf(&held->client_secret)) || s_put(&body, ",\"refreshToken\":") ||
        s_json_write_text(&body, aws_byte_cursor_from_buf(&held->refresh_token)) || s_put(&body, "}")) {
        goto done;
    }

    int64_t left = s_left_ns(until);
    if (left <= 0) {
        snprintf(why, why_cap, "no time was left for it");
        *timed_out = true;
        goto done;
    }
    uint64_t timeout_ms = (uint64_t)left / 1000000ull;
    int32_t sent = BA_OK;
    void *call = s_http_start(
        rt, rt->id, (const uint8_t *)"POST", 4, (const uint8_t *)url, strlen(url), (const uint8_t *)headers,
        sizeof(headers) - 1, body.buffer, body.len, timeout_ms == 0 ? 1 : timeout_ms, 0, 0, false, NULL, &sent, err,
        sizeof(err), &err_len);
    if (call != NULL) {
        (void)blood_aws_http_wait(call, 0);
        result = blood_aws_http_take(call, &sent, err, sizeof(err), &err_len);
        blood_aws_http_drop(call);
    }
    if (result == NULL) {
        /* The shim's own words for a request that failed: a host, a reason, never a body. */
        snprintf(why, why_cap, "%.*s", (int)err_len, (const char *)err);
        *timed_out = sent == BA_ERR_TIMEOUT;
        outcome = sent == BA_ERR_CLOSED ? BA_SSO_NOT_ASKED : BA_SSO_REFUSED;
        goto done;
    }

    outcome = BA_SSO_REFUSED;
    answer = aws_json_value_new_from_string(rt->alloc, aws_byte_cursor_from_buf(&result->body));
    if (result->status != 200) {
        /* An OAuth error is a short word, as in invalid_grant. Only such a word is passed on. */
        struct aws_byte_cursor word;
        AWS_ZERO_STRUCT(word);
        bool plain = answer != NULL && aws_json_value_is_object(answer) && s_json_text(answer, "error", &word) && word.len <= 48;
        for (size_t i = 0; plain && i < word.len; ++i) {
            plain = (word.ptr[i] >= 'a' && word.ptr[i] <= 'z') || word.ptr[i] == '_';
        }
        if (plain) {
            snprintf(why, why_cap, "IAM Identity Center answered %u, %.*s", (unsigned)result->status, (int)word.len, (const char *)word.ptr);
        } else {
            snprintf(why, why_cap, "IAM Identity Center answered %u", (unsigned)result->status);
        }
        goto done;
    }
    struct aws_byte_cursor access_token;
    struct aws_byte_cursor refresh_token;
    AWS_ZERO_STRUCT(refresh_token);
    double expires_in = 0;
    struct aws_json_value *lasts = answer == NULL ? NULL : aws_json_value_get_from_object_c_str(answer, "expiresIn");
    if (answer == NULL || !aws_json_value_is_object(answer) || !s_json_text(answer, "accessToken", &access_token) ||
        !s_is_token_text(access_token) || lasts == NULL || !aws_json_value_is_number(lasts) ||
        aws_json_value_get_number(lasts, &expires_in) != AWS_OP_SUCCESS || !(expires_in > 0) ||
        expires_in > 366.0 * 24 * 3600) {
        snprintf(why, why_cap, "the answer of IAM Identity Center has no accessToken or no expiresIn");
        goto done;
    }
    bool rotated = s_json_text(answer, "refreshToken", &refresh_token);
    got->expires_s = s_wall_s() + (int64_t)expires_in;
    got->renewable = rotated;
    got->registration_expires_s = held->registration_expires_s;
    if (s_secret_copy(rt->alloc, &got->access_token, access_token) ||
        s_secret_copy(rt->alloc, &got->client_id, aws_byte_cursor_from_buf(&held->client_id)) ||
        s_secret_copy(rt->alloc, &got->client_secret, aws_byte_cursor_from_buf(&held->client_secret)) ||
        (rotated && s_secret_copy(rt->alloc, &got->refresh_token, refresh_token))) {
        /* The server gave a token that there is no memory to keep: nothing to ask again for. */
        s_sso_token_clean_up(got);
        snprintf(why, why_cap, "out of memory");
        goto done;
    }
    why[0] = '\0';
    outcome = BA_SSO_RENEWED;

done:
    if (result != NULL) {
        aws_byte_buf_secure_zero(&result->body);
        s_result_destroy(result);
    }
    s_json_destroy_secure(answer);
    aws_byte_buf_clean_up_secure(&body);
    return outcome;
}

/*
 * What a runtime keeps of the IAM Identity Center session of its profile between two calls, so
 * that a call reads no file that has not changed: the session as the config file gave it, and
 * the token as the cache file gave it, each with the stamp of its file. ba_runtime.sso_lock
 * guards all of it.
 */
struct ba_sso_state {
    /* The session, where the profile names one (the form without an sso-session is read each time). */
    bool session_there;
    struct aws_string *config_path;
    struct ba_file_stamp config_stamp;
    struct ba_sso_session session;
    /* The token of `token_path`, once `token_there`: what reading the file came to, and the token
     * when that is BA_SSO_FILE_OK. */
    struct aws_string *token_path;
    bool token_there;
    int token_read;
    struct ba_file_stamp token_stamp;
    struct ba_sso_token token;
    /* The token is the answer of a renewal that could not be written to the file. */
    bool unwritten;
};

/* Forgets what was read, and keeps the state itself. */
static void s_sso_state_forget(struct ba_sso_state *state) {
    aws_string_destroy(state->config_path);
    s_sso_session_clean_up(&state->session);
    aws_string_destroy(state->token_path);
    s_sso_token_clean_up(&state->token);
    AWS_ZERO_STRUCT(*state);
}

static void s_sso_state_destroy(struct aws_allocator *alloc, struct ba_sso_state *state) {
    if (state != NULL) {
        s_sso_state_forget(state);
        aws_mem_release(alloc, state);
    }
}

static int s_sso_session_copy(struct aws_allocator *alloc, struct ba_sso_session *to, const struct ba_sso_session *from) {
    AWS_ZERO_STRUCT(*to);
    to->profile = aws_string_new_from_string(alloc, from->profile);
    to->name = from->name == NULL ? NULL : aws_string_new_from_string(alloc, from->name);
    to->region = aws_string_new_from_string(alloc, from->region);
    to->token_path = aws_string_new_from_string(alloc, from->token_path);
    if (to->profile == NULL || to->region == NULL || to->token_path == NULL || (from->name != NULL && to->name == NULL)) {
        s_sso_session_clean_up(to);
        return AWS_OP_ERR;
    }
    return AWS_OP_SUCCESS;
}

/*
 * s_sso_session_load, or what it gave last time when the config file is as it was then. Called
 * with sso_lock held.
 */
static int32_t s_sso_session_get(
    struct ba_runtime *rt,
    struct ba_sso_state *state,
    bool with_old_form,
    struct ba_sso_session *out,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    AWS_ZERO_STRUCT(*out);
    struct aws_byte_cursor config_override = s_string_cur(rt->sso_config_file);
    struct aws_byte_cursor profile_override = s_string_cur(rt->sso_profile);
    struct aws_string *config_path = aws_get_config_file_path(rt->alloc, &config_override);
    struct aws_string *name = aws_get_profile_name(rt->alloc, &profile_override);
    int32_t code = BA_ERR_CREDENTIALS;
    if (config_path == NULL || name == NULL) {
        s_set_err(err_buf, err_cap, err_len, "no IAM Identity Center session: the config file or the profile could not be named");
        goto done;
    }
    struct ba_file_stamp stamp;
    s_file_stamp(rt->alloc, config_path, &stamp);
    if (state->session_there && aws_string_eq(state->config_path, config_path) && aws_string_eq(state->session.profile, name) &&
        s_file_stamp_same(&state->config_stamp, &stamp) && s_file_stamp_settled(&state->config_stamp) &&
        s_sso_session_copy(rt->alloc, out, &state->session) == AWS_OP_SUCCESS) {
        code = BA_OK;
        goto done;
    }
    aws_string_destroy(state->config_path);
    state->config_path = NULL;
    s_sso_session_clean_up(&state->session);
    state->session_there = false;
    code = s_sso_session_load(rt, config_path, name, with_old_form, out, err_buf, err_cap, err_len);
    if (code == BA_OK && out->name != NULL && s_sso_session_copy(rt->alloc, &state->session, out) == AWS_OP_SUCCESS) {
        state->config_path = config_path;
        config_path = NULL;
        state->config_stamp = stamp;
        state->session_there = true;
    }

done:
    aws_string_destroy(name);
    aws_string_destroy(config_path);
    return code;
}

/*
 * Puts `token`, which reading the file came to as `read`, in the state, and empties `token`.
 * A token that is not the one that was there counts as a change (ba_runtime.sso_generation):
 * s_resolve asks the chain again after one.
 */
static void s_sso_keep(
    struct ba_runtime *rt,
    struct ba_sso_state *state,
    int read,
    struct ba_sso_token *token,
    const struct ba_file_stamp *stamp,
    bool unwritten) {

    bool changed = state->token_there &&
                   (state->token_read != read ||
                    (read == BA_SSO_FILE_OK && (state->token.expires_s != token->expires_s ||
                                                !aws_byte_buf_eq(&state->token.access_token, &token->access_token) ||
                                                !aws_byte_buf_eq(&state->token.refresh_token, &token->refresh_token))));
    s_sso_token_clean_up(&state->token);
    state->token = *token;
    AWS_ZERO_STRUCT(*token);
    state->token_there = true;
    state->token_read = read;
    state->token_stamp = *stamp;
    state->unwritten = unwritten;
    if (changed) {
        ++rt->sso_generation;
    }
}

/*
 * Brings the token in the state up to date with the cache file of `session`. The file is read
 * when it is not the one that was read last (another name, another stamp, or a stamp too young
 * to tell), and whenever the token is within BA_SSO_EARLY_S of its end or past it: that is
 * when another program is most likely to have renewed it, and a call is rare then. Otherwise a
 * call costs one look at the file's stamp, and a login by another program is seen by the next
 * call. Called with sso_lock held.
 */
static void s_sso_look(struct ba_runtime *rt, struct ba_sso_state *state, const struct ba_sso_session *session) {
    struct ba_file_stamp stamp;
    s_file_stamp(rt->alloc, session->token_path, &stamp);
    if (state->token_path == NULL || !aws_string_eq(state->token_path, session->token_path)) {
        aws_string_destroy(state->token_path);
        state->token_path = aws_string_new_from_string(rt->alloc, session->token_path);
        s_sso_token_clean_up(&state->token);
        state->token_there = false;
        state->unwritten = false;
    }
    if (state->token_path != NULL && state->token_there) {
        bool same = s_file_stamp_same(&state->token_stamp, &stamp);
        /* The file is as it was when the renewal could not be written: the token in memory is the newer one. */
        if (state->unwritten && same) {
            return;
        }
        bool lasting = state->token_read == BA_SSO_FILE_OK && state->token.expires_s - s_wall_s() >= BA_SSO_EARLY_S;
        if (same && lasting && s_file_stamp_settled(&state->token_stamp)) {
            return;
        }
    }
    struct ba_sso_token token;
    int read = s_sso_file_read(rt->alloc, session->token_path, NULL, &token);
    s_sso_keep(rt, state, read, &token, &stamp, false);
}

/*
 * Writes the token `got`, which a renewal with `asked_with` was answered with, to the cache file
 * of `session`, and keeps it in the state; `got` is emptied. True when the token of this
 * runtime is now `got`.
 *
 * The file is read again first. While SSO OIDC was asked, another program may have written it:
 * an `aws sso login` that ended, or the renewal of another process. Where its refresh token or
 * its expiry are no longer the ones this renewal set out with, or the file is gone, the file is
 * left alone and is what counts: writing over it would undo a login, and the refresh token this
 * renewal spent was no longer the session's. (A renewal that set out with a token that was in
 * memory only, `file_then` not NULL, has no file to compare with what it asked with: there the
 * file has to be the one that could not be written, by its stamp.) Otherwise the file keeps its
 * other members, gets the new token and its expiry, and loses its refresh token when the answer
 * brought none, as with botocore.
 *
 * A file that cannot be written (a cache directory that is read-only) does not cost the caller
 * the token SSO OIDC gave: it is kept in memory and handed out until it expires, with the
 * refresh token that came with it, and `why` says what happened, for the next failure. botocore
 * fails such a call (the exception of the write ends its refresh, tokens.py); the token is
 * valid, though, and the refresh token it was had with may be spent. The CRT's provider reads
 * the file, so credentials are not had with a token that is only here (s_resolve says so).
 *
 * Called with sso_lock held, by the one that renews.
 */
static bool s_sso_store(
    struct ba_runtime *rt,
    struct ba_sso_state *state,
    const struct ba_sso_session *session,
    const struct ba_sso_token *asked_with,
    const struct ba_file_stamp *file_then,
    struct ba_sso_token *got,
    char *why,
    size_t why_cap) {

    why[0] = '\0';
    struct aws_json_value *root = NULL;
    struct ba_sso_token on_disk;
    struct ba_file_stamp stamp;
    s_file_stamp(rt->alloc, session->token_path, &stamp);
    int read = s_sso_file_read(rt->alloc, session->token_path, &root, &on_disk);
    bool as_it_was = read == BA_SSO_FILE_OK &&
                     (file_then != NULL ? s_file_stamp_same(file_then, &stamp)
                                        : on_disk.expires_s == asked_with->expires_s &&
                                              aws_byte_buf_eq(&on_disk.refresh_token, &asked_with->refresh_token));
    if (!as_it_was) {
        s_json_destroy_secure(root);
        s_sso_token_clean_up(got);
        if (state->token_path != NULL && aws_string_eq(state->token_path, session->token_path)) {
            s_sso_keep(rt, state, read, &on_disk, &stamp, false);
        }
        s_sso_token_clean_up(&on_disk);
        return false;
    }
    s_sso_token_clean_up(&on_disk);

    struct aws_byte_buf file;
    AWS_ZERO_STRUCT(file);
    char expires_at[AWS_DATE_TIME_STR_MAX_LEN];
    s_time_text(got->expires_s, expires_at, sizeof(expires_at));
    bool built = expires_at[0] != '\0' && aws_byte_buf_init(&file, rt->alloc, 2048) == AWS_OP_SUCCESS &&
                 s_json_set_text(rt->alloc, root, "accessToken", aws_byte_cursor_from_buf(&got->access_token)) == AWS_OP_SUCCESS &&
                 s_json_set_text(rt->alloc, root, "expiresAt", aws_byte_cursor_from_c_str(expires_at)) == AWS_OP_SUCCESS;
    if (built) {
        s_json_wipe(aws_json_value_get_from_object_c_str(root, "refreshToken"));
        aws_json_value_remove_from_object_c_str(root, "refreshToken");
        built = (got->refresh_token.len == 0 ||
                 s_json_set_text(rt->alloc, root, "refreshToken", aws_byte_cursor_from_buf(&got->refresh_token)) == AWS_OP_SUCCESS) &&
                s_json_write(root, &file) == AWS_OP_SUCCESS;
    }
    bool written =
        built && s_write_private_file(rt->alloc, session->token_path, aws_byte_cursor_from_buf(&file)) == AWS_OP_SUCCESS;
    s_json_destroy_secure(root);
    aws_byte_buf_clean_up_secure(&file);
    if (!written) {
        snprintf(why, why_cap, "the new token could not be written to %s", aws_string_c_str(session->token_path));
    }
    s_file_stamp(rt->alloc, session->token_path, &stamp);
    if (state->token_path != NULL && aws_string_eq(state->token_path, session->token_path)) {
        s_sso_keep(rt, state, BA_SSO_FILE_OK, got, &stamp, !written);
    }
    s_sso_token_clean_up(got);
    return true;
}

/*
 * Renews the token in the state, which is the one of `session`: true when this call did. The
 * request is given until `until`; `deadline` is the caller's own. Called with sso_lock held,
 * which is let go of while SSO OIDC is asked: ba_runtime.sso_refreshing keeps the others out.
 *
 * The time of the next attempt is set before this one, as botocore does (tokens.py,
 * DeferredRefreshableToken._protected_refresh): whatever comes of it, the next is a minute
 * away, so that a token SSO OIDC gives a short life is not asked for at every call. It is put
 * back where nothing was learnt about the session: a caller whose own time ran out, a runtime
 * that was closed, no memory. Those do not keep the next caller from trying. *timed_out says
 * that the caller's time ran out.
 */
static bool s_sso_renew_held(
    struct ba_runtime *rt,
    struct ba_sso_state *state,
    const struct ba_sso_session *session,
    uint64_t until,
    uint64_t deadline,
    bool *timed_out,
    char *why,
    size_t why_cap) {

    char url[BA_SSO_URL_CAP];
    struct ba_sso_token asked_with;
    struct ba_sso_token got;
    AWS_ZERO_STRUCT(got);
    *timed_out = false;
    uint64_t before = rt->sso_next_attempt_ns;
    bool from_memory = state->unwritten;
    struct ba_file_stamp file_then = state->token_stamp;
    rt->sso_next_attempt_ns = s_now_ns() + BA_SSO_ATTEMPT_NS;
    if (!s_sso_oidc_url(rt, session, url, why, why_cap)) {
        snprintf(rt->sso_last_failure, sizeof(rt->sso_last_failure), "%s", why);
        return false;
    }
    if (s_sso_token_copy(rt->alloc, &asked_with, &state->token) != AWS_OP_SUCCESS) {
        rt->sso_next_attempt_ns = before;
        snprintf(why, why_cap, "out of memory");
        return false;
    }

    rt->sso_refreshing = true;
    aws_mutex_unlock(&rt->sso_lock);
    bool out_of_time = false;
    int outcome = s_sso_renew(rt, url, &asked_with, until, &got, &out_of_time, why, why_cap);
    aws_mutex_lock(&rt->sso_lock);

    bool renewed = false;
    if (outcome == BA_SSO_RENEWED) {
        renewed = s_sso_store(rt, state, session, &asked_with, from_memory ? &file_then : NULL, &got, why, why_cap);
        snprintf(rt->sso_last_failure, sizeof(rt->sso_last_failure), "%s", why);
    } else if (outcome == BA_SSO_NOT_ASKED || (out_of_time && until >= deadline)) {
        rt->sso_next_attempt_ns = before;
        *timed_out = out_of_time;
    } else {
        snprintf(rt->sso_last_failure, sizeof(rt->sso_last_failure), "%s", why);
    }
    rt->sso_refreshing = false;
    aws_condition_variable_notify_all(&rt->sso_cv);
    s_sso_token_clean_up(&asked_with);
    s_sso_token_clean_up(&got);
    return renewed;
}

static bool s_sso_not_renewing(void *user_data) {
    return !((struct ba_runtime *)user_data)->sso_refreshing;
}

/* How a caller that cannot be given a token is told to get one. */
static void s_sso_set_login_err(
    const struct ba_sso_session *session,
    const char *what,
    const char *why,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    const char *profile = aws_string_c_str(session->profile);
    if (session->name != NULL) {
        s_set_err(
            err_buf, err_cap, err_len, "the token of the IAM Identity Center session `%s` (profile `%s`) %s%s%s: run `aws sso login --profile %s`",
            aws_string_c_str(session->name), profile, what, why[0] == '\0' ? "" : ", and could not be renewed: ", why,
            profile);
    } else {
        s_set_err(
            err_buf, err_cap, err_len, "the IAM Identity Center token of profile `%s` %s%s%s: run `aws sso login --profile %s`",
            profile, what, why[0] == '\0' ? "" : ", and could not be renewed: ", why, profile);
    }
}

/* What s_sso_token did on the way to its answer. */
struct ba_sso_found {
    bool renewed;   /* this call renewed the token */
    bool waited;    /* this call waited for the renewal of another */
    bool unwritten; /* the token is in memory only: its renewal could not be written to the cache */
};

/*
 * The token of the session the selected profile names, renewed first when that is due. BA_OK
 * with a token that has not expired: appended to `token_out` and its expiry in *expires_out,
 * where those are not NULL. BA_ERR_CREDENTIALS when there is none to be had, with a message
 * that says to run `aws sso login`. BA_ERR_TIMEOUT when the token has expired and the caller's
 * time ran out while it was renewed, by this caller or by another.
 *
 * A renewal is due for a token that has expired and, with `early`, for one that expires within
 * BA_SSO_EARLY_S. It takes a refresh token and a client registration that has not expired, and
 * one caller at a time does it.
 *
 * A token that still holds is never waited for, and never refused: while another caller renews
 * it, and for BA_SSO_ATTEMPT_NS after an attempt, it is handed out as it is; the early renewal
 * of this caller is given BA_SSO_EARLY_WAIT_NS at most, and what comes of it changes nothing for
 * the call. botocore does not block in that window either (the advisory refresh of
 * DeferredRefreshableToken).
 *
 * A token that has expired is waited for: the others wait for the one that renews, then look
 * again. Within BA_SSO_ATTEMPT_NS of an attempt it is refused with the reason of that attempt.
 */
static int32_t s_sso_token(
    struct ba_runtime *rt,
    uint64_t deadline,
    bool early,
    bool with_old_form,
    struct aws_byte_buf *token_out,
    uint64_t *expires_out,
    struct ba_sso_found *found_out,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    struct ba_sso_found found = {false, false, false};
    if (found_out != NULL) {
        *found_out = found;
    }
    aws_mutex_lock(&rt->sso_lock);
    if (rt->sso_state == NULL) {
        rt->sso_state = aws_mem_calloc(rt->alloc, 1, sizeof(struct ba_sso_state));
    }
    struct ba_sso_state *state = rt->sso_state;
    if (state == NULL) {
        aws_mutex_unlock(&rt->sso_lock);
        s_set_err(err_buf, err_cap, err_len, "out of memory");
        return BA_ERR_INTERNAL;
    }
    struct ba_sso_session session;
    int32_t code = s_sso_session_get(rt, state, with_old_form, &session, err_buf, err_cap, err_len);
    if (code != BA_OK) {
        aws_mutex_unlock(&rt->sso_lock);
        return code;
    }

    char why[sizeof(rt->sso_last_failure)];
    why[0] = '\0';
    bool tried = false;
    bool timed_out = false;
    for (;;) {
        s_sso_look(rt, state, &session);
        if (state->token_read != BA_SSO_FILE_OK) {
            s_sso_set_login_err(
                &session,
                state->token_read == BA_SSO_FILE_ABSENT ? "is not in the cache" : "is cached in a file that cannot be understood",
                "", err_buf, err_cap, err_len);
            code = BA_ERR_CREDENTIALS;
            break;
        }
        const struct ba_sso_token *held = &state->token;
        int64_t now = s_wall_s();
        int64_t left = held->expires_s - now;
        bool due = left <= 0 || (early && left < BA_SSO_EARLY_S);
        bool can = held->renewable && held->registration_expires_s > now && session.name != NULL;

        if (due && can && !tried) {
            if (rt->sso_refreshing) {
                if (left <= 0) {
                    /* Another caller is at it: wait, and look at what it left. */
                    if (!s_wait_until(&rt->sso_cv, &rt->sso_lock, deadline, s_sso_not_renewing, rt)) {
                        s_set_err(err_buf, err_cap, err_len, "timed out waiting for the token of the IAM Identity Center session to be renewed");
                        code = BA_ERR_TIMEOUT;
                        break;
                    }
                    found.waited = true;
                    continue;
                }
            } else if (s_now_ns() < rt->sso_next_attempt_ns) {
                snprintf(
                    why, sizeof(why), "%s",
                    rt->sso_last_failure[0] != '\0' ? rt->sso_last_failure : "it was renewed less than a minute ago");
            } else {
                uint64_t until = deadline;
                if (left > 0 && s_now_ns() + BA_SSO_EARLY_WAIT_NS < until) {
                    until = s_now_ns() + BA_SSO_EARLY_WAIT_NS;
                }
                tried = true;
                if (s_sso_renew_held(rt, state, &session, until, deadline, &timed_out, why, sizeof(why))) {
                    found.renewed = true;
                }
                /* Look again either way: after a failure another program may have renewed it. */
                continue;
            }
        }

        if (left <= 0 && timed_out) {
            char when[AWS_DATE_TIME_STR_MAX_LEN];
            s_time_text(held->expires_s, when, sizeof(when));
            s_set_err(
                err_buf, err_cap, err_len,
                "timed out renewing the token of the IAM Identity Center session `%s` (profile `%s`), which expired at %s: %s",
                aws_string_c_str(session.name), aws_string_c_str(session.profile), when, why);
            code = BA_ERR_TIMEOUT;
        } else if (left <= 0) {
            char when[AWS_DATE_TIME_STR_MAX_LEN];
            char what[AWS_DATE_TIME_STR_MAX_LEN + 32];
            s_time_text(held->expires_s, when, sizeof(when));
            snprintf(what, sizeof(what), "expired at %s", when);
            if (why[0] == '\0' && !can && held->renewable && session.name != NULL) {
                snprintf(why, sizeof(why), "the registration of its client has expired too");
            }
            s_sso_set_login_err(&session, what, why, err_buf, err_cap, err_len);
            code = BA_ERR_CREDENTIALS;
        } else {
            code = BA_OK;
            struct aws_byte_cursor access_token = aws_byte_cursor_from_buf(&held->access_token);
            if (token_out != NULL && aws_byte_buf_append_dynamic_secure(token_out, &access_token) != AWS_OP_SUCCESS) {
                s_set_err(err_buf, err_cap, err_len, "out of memory");
                code = BA_ERR_INTERNAL;
            }
            if (expires_out != NULL) {
                *expires_out = (uint64_t)held->expires_s;
            }
        }
        break;
    }
    found.unwritten = state->unwritten;
    aws_mutex_unlock(&rt->sso_lock);
    if (found_out != NULL) {
        *found_out = found;
    }
    s_sso_session_clean_up(&session);
    return code;
}

/*
 * The bearer token of the IAM Identity Center session that the selected profile names
 * (AWS_PROFILE, or `default`): what `aws sso login` cached, renewed first when it has expired or
 * is about to (s_sso_token). BA_OK copies it to `token` and puts the second it expires at, since
 * 1970, in *expires_s. `timeout_ms` bounds the renewal; 0 means 30 seconds.
 *
 * A call that finds a token that holds for more than a quarter of an hour looks at the stamps of
 * two files and reads neither. One that finds a token about to expire may wait for the answer
 * of SSO OIDC, for a few seconds at most; one that finds an expired token waits for it as
 * blood_aws_credentials_get waits for its chain.
 */
int32_t blood_aws_sso_token_get(
    uint64_t runtime,
    uint64_t timeout_ms,
    uint8_t *token,
    size_t token_cap,
    size_t *token_len,
    uint64_t *expires_s,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    s_set_err(err_buf, err_cap, err_len, "%s", "");
    if (token_len == NULL) {
        return BA_ERR_INVALID_ARG;
    }
    *token_len = 0;
    struct ba_open *open = s_enter(runtime);
    if (open == NULL) {
        s_set_err(err_buf, err_cap, err_len, "%s", BA_CLOSED_TEXT);
        return BA_ERR_CLOSED;
    }
    uint64_t deadline = s_now_ns() + s_timeout_ns(timeout_ms, 30000);
    struct aws_byte_buf found;
    AWS_ZERO_STRUCT(found);
    int32_t code = BA_ERR_INTERNAL;
    if (aws_byte_buf_init(&found, open->rt->alloc, 2048) == AWS_OP_SUCCESS) {
        code = s_sso_token(open->rt, deadline, true, false, &found, expires_s, NULL, err_buf, err_cap, err_len);
    } else {
        s_set_err(err_buf, err_cap, err_len, "out of memory");
    }
    s_leave(open);
    if (code == BA_OK) {
        if (found.len > token_cap || token == NULL) {
            s_set_err(err_buf, err_cap, err_len, "the token is longer than its buffer");
            code = BA_ERR_INTERNAL;
        } else {
            memcpy(token, found.buffer, found.len);
            *token_len = found.len;
        }
    }
    aws_byte_buf_clean_up_secure(&found);
    return code;
}

/*
 * For the checks of this file and the tests of the Blood package: where blood_aws_sso_token_get
 * and the renewal look, in place of the environment. An empty value leaves the usual place:
 * `config_file` for AWS_CONFIG_FILE or ~/.aws/config, `profile` for AWS_PROFILE or `default`,
 * `cache_dir` for ~/.aws/sso/cache, `oidc_url` for https://oidc.<sso_region>.<suffix>/token.
 * The credential chain is not told: the CRT's SSO provider finds its files by the environment.
 *
 * `oidc_url` is where a client secret and a refresh token are sent, so only an address of this
 * machine is taken (127.0.0.1, [::1], localhost), in full: anything else, or one of
 * BA_SSO_URL_CAP bytes or more, is refused with BA_ERR_INVALID_ARG and changes nothing. A program
 * cannot send the secrets of a session elsewhere with this.
 *
 * The four are guarded as the token is, and a call waits for a renewal that is on. What the
 * runtime had read of the session is forgotten, and the wait after a failed renewal with it.
 */
int32_t blood_aws_sso_look_in(
    uint64_t runtime,
    const uint8_t *config_file,
    size_t config_file_len,
    const uint8_t *profile,
    size_t profile_len,
    const uint8_t *cache_dir,
    size_t cache_dir_len,
    const uint8_t *oidc_url,
    size_t oidc_url_len) {

    struct ba_open *open = s_enter(runtime);
    if (open == NULL) {
        return BA_ERR_CLOSED;
    }
    struct ba_runtime *rt = open->rt;
    const struct aws_byte_cursor given[4] = {
        s_cur(config_file, config_file_len), s_cur(profile, profile_len), s_cur(cache_dir, cache_dir_len),
        s_cur(oidc_url, oidc_url_len)};
    struct aws_string *taken[4] = {NULL, NULL, NULL, NULL};
    int32_t code = BA_OK;
    if (given[3].len != 0 && (given[3].len >= BA_SSO_URL_CAP || !s_url_is_loopback(given[3]))) {
        code = BA_ERR_INVALID_ARG;
    }
    for (size_t i = 0; code == BA_OK && i < 4; ++i) {
        taken[i] = given[i].len == 0 ? NULL : aws_string_new_from_cursor(rt->alloc, &given[i]);
        if (given[i].len != 0 && taken[i] == NULL) {
            code = BA_ERR_INTERNAL;
        }
    }
    if (code == BA_OK) {
        struct aws_string **kept[4] = {&rt->sso_config_file, &rt->sso_profile, &rt->sso_cache_dir, &rt->sso_oidc_url};
        aws_mutex_lock(&rt->sso_lock);
        while (rt->sso_refreshing) {
            aws_condition_variable_wait(&rt->sso_cv, &rt->sso_lock);
        }
        for (size_t i = 0; i < 4; ++i) {
            struct aws_string *old = *kept[i];
            *kept[i] = taken[i];
            taken[i] = old;
        }
        if (rt->sso_state != NULL) {
            s_sso_state_forget(rt->sso_state);
        }
        rt->sso_next_attempt_ns = 0;
        rt->sso_last_failure[0] = '\0';
        aws_mutex_unlock(&rt->sso_lock);
    }
    for (size_t i = 0; i < 4; ++i) {
        aws_string_destroy(taken[i]);
    }
    s_leave(open);
    return code;
}

/* For the checks: how many times this runtime asked the chain of its profile once more, after
 * the token of the session was renewed or seen to be another (s_resolve). */
uint64_t blood_aws_sso_asked_again(uint64_t runtime) {
    struct ba_open *open = s_enter(runtime);
    if (open == NULL) {
        return 0;
    }
    aws_mutex_lock(&open->rt->sso_lock);
    uint64_t count = open->rt->sso_asked_again;
    aws_mutex_unlock(&open->rt->sso_lock);
    s_leave(open);
    return count;
}

/* ------------------------------------------------------------------------------------------ */
/* Credentials                                                                                  */
/* ------------------------------------------------------------------------------------------ */

/*
 * The chain of a profile that names an IAM Identity Center role (BA_CHAIN_SSO) or an `aws login`
 * session (BA_CHAIN_LOGIN): the environment first, as in the default chain, and then that
 * session, with the CRT's provider for it. NULL with an error raised.
 *
 * Nothing comes after the session. Where the profile says how to sign in, a session that gives
 * no credentials is the answer, with its reason: the metadata service of an instance is not
 * asked instead, which on a laptop is a wait of seconds for an answer that says nothing of the
 * session. botocore stops there too (credentials.py, SSOProvider.load raises).
 *
 * Both providers cache nothing, so the pair is wrapped as the default chain wraps its own:
 * credentials are kept until they are about to expire, and for a quarter of an hour at most
 * (DEFAULT_CREDENTIAL_PROVIDER_REFRESH_MS in credentials_provider_default_chain.c).
 *
 * The SSO provider reads the cached token each time it is asked and calls GetRoleCredentials at
 * portal.sso.<sso_region>. The login provider calls CreateOAuth2Token at signin.<region> each
 * time it is asked, and writes the refresh token it gets back to ~/.aws/login/cache.
 */
static struct aws_credentials_provider *s_session_chain(
    struct ba_runtime *rt,
    const struct proxy_env_var_settings *proxy_env,
    const struct aws_string *login_session) {

    struct aws_credentials_provider *members[2] = {NULL, NULL};
    struct aws_credentials_provider *chain = NULL;
    struct aws_credentials_provider *cached = NULL;
    int error = AWS_ERROR_SUCCESS;

    struct aws_credentials_provider_environment_options environment_options;
    AWS_ZERO_STRUCT(environment_options);
    members[0] = aws_credentials_provider_new_environment(rt->alloc, &environment_options);
    if (members[0] != NULL && rt->chain_kind == BA_CHAIN_SSO) {
        struct aws_credentials_provider_sso_options sso_options;
        AWS_ZERO_STRUCT(sso_options);
        sso_options.bootstrap = rt->bootstrap;
        sso_options.tls_ctx = rt->tls_ctx;
        sso_options.proxy_ev_settings = proxy_env;
        members[1] = aws_credentials_provider_new_sso(rt->alloc, &sso_options);
    } else if (members[0] != NULL) {
        struct aws_credentials_provider_login_options login_options;
        AWS_ZERO_STRUCT(login_options);
        login_options.login_session = s_string_cur(login_session);
        login_options.bootstrap = rt->bootstrap;
        login_options.tls_ctx = rt->tls_ctx;
        login_options.proxy_ev_settings = proxy_env;
        members[1] = aws_credentials_provider_new_login(rt->alloc, &login_options);
    }
    if (members[0] != NULL && members[1] != NULL) {
        struct aws_credentials_provider_chain_options chain_options;
        AWS_ZERO_STRUCT(chain_options);
        chain_options.providers = members;
        chain_options.provider_count = 2;
        chain = aws_credentials_provider_new_chain(rt->alloc, &chain_options);
    }
    if (chain != NULL) {
        struct aws_credentials_provider_cached_options cached_options;
        AWS_ZERO_STRUCT(cached_options);
        cached_options.source = chain;
        cached_options.refresh_time_in_milliseconds = 15 * 60 * 1000;
        cached = aws_credentials_provider_new_cached(rt->alloc, &cached_options);
    }
    if (cached == NULL) {
        error = aws_last_error();
    }
    /* Each holds what it was built from: these were the references of this function. */
    aws_credentials_provider_release(chain);
    aws_credentials_provider_release(members[1]);
    aws_credentials_provider_release(members[0]);
    if (cached == NULL) {
        aws_raise_error(error);
    }
    return cached;
}

/*
 * The default chain: environment, profile files, web identity, the container endpoint, IMDS. NULL
 * with an error raised.
 *
 * A profile that names an IAM Identity Center role or an `aws login` session gets the chain of
 * s_session_chain instead: the CRT's default chain has no member for either (s_chain_kind).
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
        struct aws_string *login_session = NULL;
        rt->chain_kind = s_chain_kind(rt, &login_session);

        struct aws_credentials_provider_chain_default_options options;
        AWS_ZERO_STRUCT(options);
        options.bootstrap = rt->bootstrap;
        options.tls_ctx = rt->tls_ctx;
        options.proxy_ev_settings = &proxy_env;
        rt->provider = rt->chain_kind == BA_CHAIN_DEFAULT
                           ? aws_credentials_provider_new_chain_default(rt->alloc, &options)
                           : s_session_chain(rt, &proxy_env, login_session);
        aws_string_destroy(login_session);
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
 * `timeout_text`, BA_ERR_CREDENTIALS with the CRT's reason (its number in *crt_error where the
 * chain answered with one), BA_ERR_INTERNAL when memory ran out.
 *
 * A wait that runs out leaves the small ba_creds_call behind and nothing else: the chain's late
 * answer, if one ever comes, lets it go.
 */
static int32_t s_resolve_once(
    struct ba_runtime *rt,
    uint64_t deadline,
    const char *timeout_text,
    struct aws_credentials **out,
    int *crt_error,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    *out = NULL;
    *crt_error = AWS_ERROR_SUCCESS;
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
        *crt_error = call->error_code;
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

/*
 * s_resolve_once, and what a profile that signs in through a session adds to it.
 *
 * The CRT's SSO provider refuses a cached token that has expired and renews none. So when the
 * chain of an IAM Identity Center profile gives no credentials, the token is looked at here
 * (s_sso_token): one that has expired is renewed where the session allows it; one that cannot
 * be renewed fails the call with a message that says to run `aws sso login`. Where the token
 * holds, the CRT's reason stands: the network, or a role the session may not take.
 *
 * The chain is asked once more whenever its failure may be older than the token: this call
 * renewed it, or waited for the caller that did, or the token was seen to change since this
 * call began (ba_runtime.sso_generation: a renewal by another caller that ended in between, or
 * another program's, as in `aws sso login`), or the chain's own reason was that the token had
 * expired, and it holds now. Each caller asks for itself: the one that renewed is not the only
 * one whose first answer was had with the old token.
 *
 * The CRT's caching provider keeps no failure: with nothing cached, every ask goes to the
 * source (credentials_provider_cached.c, v1.2.1). It does hand the answer of a query that is
 * under way to whoever asks meanwhile, so an ask that follows a renewal can still be answered
 * by a query that read the old token. That answer says the token has expired, and the chain is
 * then asked a third time, and no more.
 *
 * The token is looked at after the chain has failed, not before it is asked: credentials that
 * the chain still holds are good until they expire themselves, whatever became of the token
 * they were had with. The CRT's provider connects to portal.sso before it reads the token, so
 * an expired token costs that connection first, and a machine without a network its timeout.
 */
static int32_t s_resolve(
    struct ba_runtime *rt,
    uint64_t deadline,
    const char *timeout_text,
    struct aws_credentials **out,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    char reason[BA_MESSAGE_CAP];
    size_t reason_len = 0;
    for (int asked = 1;; ++asked) {
        aws_mutex_lock(&rt->sso_lock);
        uint64_t generation = rt->sso_generation;
        aws_mutex_unlock(&rt->sso_lock);

        int crt_error = AWS_ERROR_SUCCESS;
        int32_t code = s_resolve_once(rt, deadline, timeout_text, out, &crt_error, err_buf, err_cap, err_len);
        if (code != BA_ERR_CREDENTIALS) {
            return code;
        }
        aws_mutex_lock(&rt->lock);
        int kind = rt->chain_kind;
        aws_mutex_unlock(&rt->lock);
        if (kind == BA_CHAIN_DEFAULT) {
            return code;
        }
        reason_len = err_buf == NULL || err_len == NULL ? 0 : *err_len;
        if (reason_len > 0) {
            memcpy(reason, err_buf, reason_len);
        }
        if (kind == BA_CHAIN_LOGIN) {
            s_set_err(
                err_buf, err_cap, err_len,
                "the `aws login` session of the profile (login_session) gave no credentials: %.*s", (int)reason_len, reason);
            return code;
        }
        struct ba_sso_found found;
        int32_t token = s_sso_token(rt, deadline, false, true, NULL, NULL, &found, err_buf, err_cap, err_len);
        if (token != BA_OK) {
            return token;
        }
        if (found.unwritten) {
            /* The token that holds is in this runtime's memory, and the CRT's provider reads the file. */
            s_set_err(
                err_buf, err_cap, err_len,
                "IAM Identity Center gave no credentials for the role of the profile (sso_account_id, sso_role_name): "
                "the token of its session was renewed, and could not be written to the cache it is read from "
                "(~/.aws/sso/cache): %.*s",
                (int)reason_len, reason);
            return code;
        }
        aws_mutex_lock(&rt->sso_lock);
        bool again = asked < 3 && (found.renewed || found.waited || rt->sso_generation != generation ||
                                   crt_error == AWS_AUTH_SSO_TOKEN_EXPIRED);
        if (again) {
            ++rt->sso_asked_again;
        }
        aws_mutex_unlock(&rt->sso_lock);
        if (!again) {
            break;
        }
    }
    s_set_err(
        err_buf, err_cap, err_len,
        "IAM Identity Center gave no credentials for the role of the profile (sso_account_id, sso_role_name): %.*s",
        (int)reason_len, reason);
    return BA_ERR_CREDENTIALS;
}

/*
 * The account of `credentials`, which is no secret and not needed to sign. One that does not fit
 * `out` reads as empty, as if its source had named none: it is not a reason to fail a lookup of
 * the keys, and a cut one would name another account.
 */
static void s_copy_account(const struct aws_credentials *credentials, uint8_t *out, size_t out_cap, size_t *out_len) {
    if (out_len == NULL) {
        return;
    }
    struct aws_byte_cursor value = aws_credentials_get_account_id(credentials);
    *out_len = 0;
    if (value.len > 0 && value.len <= out_cap && out != NULL) {
        memcpy(out, value.ptr, value.len);
        *out_len = value.len;
    }
}

/*
 * Whose the credentials of the default chain are: their access key id and the account their
 * source names, empty when it names none. Neither is a secret. The secret key and the session
 * token stay where they are: this is what a caller asks who only wants to know the account.
 * `timeout_ms`: 0 means 30 seconds.
 */
int32_t blood_aws_credentials_identity(
    uint64_t runtime,
    uint64_t timeout_ms,
    uint8_t *access_key,
    size_t access_key_cap,
    size_t *access_key_len,
    uint8_t *account,
    size_t account_cap,
    size_t *account_len,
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
    if (s_copy_field(aws_credentials_get_access_key_id(credentials), access_key, access_key_cap, access_key_len)) {
        s_set_err(err_buf, err_cap, err_len, "a credential is longer than its buffer");
        code = BA_ERR_INTERNAL;
    }
    s_copy_account(credentials, account, account_cap, account_len);
    aws_credentials_release(credentials);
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
    uint8_t *account,
    size_t account_cap,
    size_t *account_len,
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
    /* The account the source of the credentials names, empty when it names none. */
    s_copy_account(credentials, account, account_cap, account_len);
    aws_credentials_release(credentials);
    return code;
}

/* ------------------------------------------------------------------------------------------ */
/* Signing                                                                                      */
/* ------------------------------------------------------------------------------------------ */

/* What blood_aws_sign_how is asked for: mirrored by aws.crt in crt.blood. */
#define BA_SIGN_V4 0u
#define BA_SIGN_V4A 1u
#define BA_SIGN_S3EXPRESS 2u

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
 *
 * `payload` is what the signature says of the body in place of the hash of `body`, for a body
 * that is not at hand when the request is signed: the SHA-256 of it in 64 lowercase hex digits,
 * or UNSIGNED-PAYLOAD for a service that takes a body the signature does not cover, or
 * STREAMING-UNSIGNED-PAYLOAD-TRAILER for such a body that ends with a checksum of itself. A word
 * is said to the service in x-amz-content-sha256, whichever service it is. Empty, the body given
 * is hashed.
 *
 * `how` is the signature that is made:
 *
 * - BA_SIGN_V4: Signature Version 4, for the one region `signing_region`.
 * - BA_SIGN_V4A: Signature Version 4A (AWS4-ECDSA-P256-SHA256), for the regions `signing_region`
 *   lists, with commas between them, or `*` for all: they travel in X-Amz-Region-Set, and the
 *   scope of the credential names none. The CRT derives the P-256 key from the credentials for
 *   this one signature and lets it go with them: nothing of it is kept or copied here.
 * - BA_SIGN_S3EXPRESS: Signature Version 4 with the credentials of an S3 Express session, whose
 *   token travels in X-Amz-S3session-Token and not in X-Amz-Security-Token. The session is the
 *   caller's to give: with an empty access key this fails, because the credentials of the chain
 *   are not those of a session.
 */
static void *s_sign(
    struct ba_runtime *rt,
    uint32_t how,
    const uint8_t *method,
    size_t method_len,
    const uint8_t *url,
    size_t url_len,
    const uint8_t *headers,
    size_t headers_len,
    const uint8_t *body,
    size_t body_len,
    const uint8_t *payload,
    size_t payload_len,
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
    if (how != BA_SIGN_V4 && how != BA_SIGN_V4A && how != BA_SIGN_S3EXPRESS) {
        s_set_err(err_buf, err_cap, err_len, "no signature is known under the number %u", (unsigned)how);
        *out_code = BA_ERR_INVALID_ARG;
        return NULL;
    }
    if (how == BA_SIGN_S3EXPRESS && (access_key_len == 0 || secret_key_len == 0 || token_len == 0)) {
        s_set_err(
            err_buf,
            err_cap,
            err_len,
            "a request to S3 Express is signed with the access key, the secret key and the token of a session");
        *out_code = BA_ERR_CREDENTIALS;
        return NULL;
    }
    struct aws_byte_cursor said = s_cur(payload, payload_len);
    /* A body the signature does not cover, with or without a checksum behind it, or one whose
     * events are signed one by one: the service is told which in a header, whichever service
     * it is. */
    const bool unsigned_body = aws_byte_cursor_eq_c_str(&said, "UNSIGNED-PAYLOAD") ||
                               aws_byte_cursor_eq_c_str(&said, "STREAMING-UNSIGNED-PAYLOAD-TRAILER") ||
                               aws_byte_cursor_eq_c_str(&said, "STREAMING-AWS4-HMAC-SHA256-EVENTS");
    if (payload_len > 0 && !unsigned_body) {
        bool hex = payload_len == 64;
        for (size_t i = 0; hex && i < payload_len; ++i) {
            hex = (payload[i] >= '0' && payload[i] <= '9') || (payload[i] >= 'a' && payload[i] <= 'f');
        }
        if (!hex) {
            s_set_err(
                err_buf,
                err_cap,
                err_len,
                "what a signature says of a body is its SHA-256 in 64 lowercase hex digits, UNSIGNED-PAYLOAD, "
                "STREAMING-AWS4-HMAC-SHA256-EVENTS or STREAMING-UNSIGNED-PAYLOAD-TRAILER");
            *out_code = BA_ERR_INVALID_ARG;
            return NULL;
        }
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
    config.algorithm = how == BA_SIGN_V4A         ? AWS_SIGNING_ALGORITHM_V4_ASYMMETRIC
                       : how == BA_SIGN_S3EXPRESS ? AWS_SIGNING_ALGORITHM_V4_S3EXPRESS
                                                  : AWS_SIGNING_ALGORITHM_V4;
    config.signature_type = AWS_ST_HTTP_REQUEST_HEADERS;
    config.region = s_cur(signing_region, signing_region_len);
    config.service = s_cur(signing_name, signing_name_len);
    aws_date_time_init_epoch_millis(&config.date, epoch_ms);
    const bool like_s3 = s_signs_like_s3(signing_name, signing_name_len);
    config.flags.use_double_uri_encode = like_s3 ? 0 : 1;
    config.flags.should_normalize_uri_path = like_s3 ? 0 : 1;
    config.signed_body_header = like_s3 || unsigned_body ? AWS_SBHT_X_AMZ_CONTENT_SHA256 : AWS_SBHT_NONE;
    config.signed_body_value = said; /* empty: the CRT hashes the body */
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

void *blood_aws_sign_how(
    uint64_t runtime,
    uint32_t how,
    const uint8_t *method,
    size_t method_len,
    const uint8_t *url,
    size_t url_len,
    const uint8_t *headers,
    size_t headers_len,
    const uint8_t *body,
    size_t body_len,
    const uint8_t *payload,
    size_t payload_len,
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
        how,
        method,
        method_len,
        url,
        url_len,
        headers,
        headers_len,
        body,
        body_len,
        payload,
        payload_len,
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

/* blood_aws_sign_how for Signature Version 4. */
void *blood_aws_sign_as(
    uint64_t runtime,
    const uint8_t *method,
    size_t method_len,
    const uint8_t *url,
    size_t url_len,
    const uint8_t *headers,
    size_t headers_len,
    const uint8_t *body,
    size_t body_len,
    const uint8_t *payload,
    size_t payload_len,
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

    return blood_aws_sign_how(
        runtime,
        BA_SIGN_V4,
        method,
        method_len,
        url,
        url_len,
        headers,
        headers_len,
        body,
        body_len,
        payload,
        payload_len,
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
}

/* blood_aws_sign_as with the body at hand: its hash is what the signature says of it. */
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

    return blood_aws_sign_as(
        runtime,
        method,
        method_len,
        url,
        url_len,
        headers,
        headers_len,
        body,
        body_len,
        NULL,
        0,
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
}

/*
 * For the checks of this shim and of aws.crt, like blood_aws_runtime_pool_count: whether
 * `signature`, the hex digits a Signature Version 4A leaves in Authorization, is a signature of
 * `string_to_sign` under the P-256 public key whose coordinates are `pub_x` and `pub_y`, in hex.
 * Such a signature is different each time it is made, so a check cannot compare it with one it
 * knows: it verifies it, with the public key the test suite of aws-c-auth publishes for its
 * example credentials. BA_OK when it is, BA_ERR_SIGNING when it is not, BA_ERR_INVALID_ARG for
 * coordinates that are no point of the curve.
 */
int32_t blood_aws_sigv4a_verify(
    const uint8_t *string_to_sign,
    size_t string_to_sign_len,
    const uint8_t *signature,
    size_t signature_len,
    const uint8_t *pub_x,
    size_t pub_x_len,
    const uint8_t *pub_y,
    size_t pub_y_len) {

    struct aws_allocator *alloc = aws_default_allocator();
    aws_mutex_lock(&s_init_lock);
    s_init_locked(alloc);
    aws_mutex_unlock(&s_init_lock);
    struct aws_ecc_key_pair *key = aws_ecc_key_new_from_hex_coordinates(
        alloc, AWS_CAL_ECDSA_P256, s_cur(pub_x, pub_x_len), s_cur(pub_y, pub_y_len));
    if (key == NULL) {
        return BA_ERR_INVALID_ARG;
    }
    int verified = aws_validate_v4a_authorization_value(
        alloc, key, s_cur(string_to_sign, string_to_sign_len), s_cur(signature, signature_len));
    aws_ecc_key_pair_release(key);
    return verified == AWS_OP_SUCCESS ? BA_OK : BA_ERR_SIGNING;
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
