/*
 * shim.c: a small blocking facade over the AWS Common Runtime (CRT) for the Blood package
 * `aws.crt`.
 *
 * The CRT is asynchronous and callback driven: aws-c-http runs requests on event-loop threads,
 * aws-c-auth resolves credentials and signs on them too. Blood's FFI is at its best with plain
 * calls that take slices and return integers or opaque handles, so every entry point here starts
 * the CRT operation, waits for its callback on a condition variable (with a deadline) and hands
 * back a result the caller copies out. No CRT type, callback or pointer arithmetic crosses into
 * Blood.
 *
 * Conventions:
 *   - (ptr, len) pairs are byte slices; they are never NUL-terminated and may be (NULL, 0).
 *   - Header lists cross as one blob of "name\nvalue\n" pairs.
 *   - A failing call returns NULL (or a negative code), writes a BA_* code where there is an
 *     out_code, and writes a message of at most err_cap bytes into err_buf / *err_len.
 *   - A context shared with a CRT callback is reference counted, so a caller that gives up at
 *     its deadline never frees memory a late callback still writes to.
 */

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

#define BA_OK 0
#define BA_ERR_INVALID_ARG (-1)
#define BA_ERR_TIMEOUT (-2)
#define BA_ERR_IO (-3)
#define BA_ERR_CREDENTIALS (-4)
#define BA_ERR_SIGNING (-5)
#define BA_ERR_INTERNAL (-6)

/* A response larger than this is refused instead of buffered: this client holds bodies in memory. */
#define BA_MAX_BODY ((size_t)1 << 30)

/* How long a stopping runtime waits for its threads before it leaves them to finish alone. */
#define BA_STOP_WAIT_NS ((uint64_t)10 * 1000 * 1000 * 1000)

/* No call waits longer than a day, whatever timeout it is given. */
#define BA_MAX_TIMEOUT_MS ((uint64_t)24 * 60 * 60 * 1000)

/* ------------------------------------------------------------------------------------------ */
/* Errors                                                                                       */
/* ------------------------------------------------------------------------------------------ */

static void s_set_err(uint8_t *err_buf, size_t err_cap, size_t *err_len, const char *fmt, ...) {
    if (err_len != NULL) {
        *err_len = 0;
    }
    if (err_buf == NULL || err_cap == 0 || err_len == NULL) {
        return;
    }
    char tmp[512];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, args);
    va_end(args);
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

static void s_result_destroy(struct ba_result *r) {
    if (r == NULL) {
        return;
    }
    aws_byte_buf_clean_up(&r->headers);
    aws_byte_buf_clean_up_secure(&r->body);
    aws_mem_release(r->alloc, r);
}

/* Appends one "name\nvalue\n" pair; a line break inside either part becomes a space. */
static int s_result_add_header(struct ba_result *r, struct aws_byte_cursor name, struct aws_byte_cursor value) {
    size_t start = r->headers.len;
    struct aws_byte_cursor nl = aws_byte_cursor_from_c_str("\n");
    if (aws_byte_buf_append_dynamic(&r->headers, &name) || aws_byte_buf_append_dynamic(&r->headers, &nl)) {
        return AWS_OP_ERR;
    }
    size_t name_end = r->headers.len - 1;
    if (aws_byte_buf_append_dynamic(&r->headers, &value) || aws_byte_buf_append_dynamic(&r->headers, &nl)) {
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
    struct aws_mutex lock; /* guards pools and provider */
    struct ba_pool *pools;
    struct aws_credentials_provider *provider; /* the default chain, created on first use */
    uint32_t connect_timeout_ms;
    uint32_t max_connections;
    uint32_t proxy_from_env;
};

/* Guards the three variables below, and keeps a starting runtime apart from the final join. */
static struct aws_mutex s_init_lock = AWS_MUTEX_INIT;
static bool s_initialized = false;
static size_t s_live_runtimes = 0;
static bool s_stragglers = false; /* a runtime was freed while something still used its threads */

/* The CRT libraries are initialized once and stay up for the life of the process. */
static void s_init_locked(struct aws_allocator *alloc) {
    if (!s_initialized) {
        aws_http_library_init(alloc);
        aws_auth_library_init(alloc);
        aws_thread_set_managed_join_timeout_ns(BA_STOP_WAIT_NS);
        s_initialized = true;
    }
}

void blood_aws_runtime_free(void *runtime) {
    struct ba_runtime *rt = runtime;
    if (rt == NULL) {
        return;
    }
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
     * still in flight (a call abandoned at its deadline) keeps them alive and bounds the wait.
     */
    bool stopped = true;
    if (stop != NULL) {
        if (had_loops) {
            aws_mutex_lock(&stop->lock);
            aws_condition_variable_wait_for_pred(&stop->cv, &stop->lock, (int64_t)BA_STOP_WAIT_NS, s_loops_stopped, stop);
            stopped = stop->loops_stopped;
            aws_mutex_unlock(&stop->lock);
        }
        s_stop_release(stop);
    }

    aws_mutex_lock(&s_init_lock);
    --s_live_runtimes;
    if (!stopped) {
        s_stragglers = true;
    }
    if (s_live_runtimes == 0 && !s_stragglers) {
        /* No runtime is left: join the threads the CRT joins lazily (resolver, loop cleanup). */
        aws_thread_join_all_managed();
    }
    aws_mutex_unlock(&s_init_lock);
}

/*
 * ca_file: a PEM bundle that replaces the system trust store; empty keeps the system store.
 * proxy_from_env: non-zero honours HTTPS_PROXY / HTTP_PROXY / NO_PROXY.
 */
void *blood_aws_runtime_new(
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

    /* Counted before any thread starts: blood_aws_runtime_free joins only when no runtime is left. */
    aws_mutex_lock(&s_init_lock);
    s_init_locked(alloc);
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
        return NULL;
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
        s_set_crt_err(err_buf, err_cap, err_len, "TLS context", aws_last_error());
        goto fail;
    }
    return rt;

fail:
    blood_aws_runtime_free(rt);
    return NULL;
}

/* The pool for one scheme://host:port, created on first use. Returns NULL with a CRT error raised. */
static struct aws_http_connection_manager *s_pool_for(struct ba_runtime *rt, const struct aws_uri *uri, bool tls, uint32_t port) {
    char key_buf[320];
    int key_len = snprintf(
        key_buf,
        sizeof(key_buf),
        "%s://%.*s:%u",
        tls ? "https" : "http",
        (int)(uri->host_name.len > 255 ? 255 : uri->host_name.len),
        (const char *)uri->host_name.ptr,
        port);
    if (key_len <= 0 || (size_t)key_len >= sizeof(key_buf)) {
        aws_raise_error(AWS_ERROR_INVALID_ARGUMENT);
        return NULL;
    }
    struct aws_byte_cursor key = aws_byte_cursor_from_array(key_buf, (size_t)key_len);

    aws_mutex_lock(&rt->lock);
    struct aws_http_connection_manager *manager = NULL;
    for (struct ba_pool *p = rt->pools; p != NULL; p = p->next) {
        if (aws_string_eq_byte_cursor(p->key, &key)) {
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
            if (aws_tls_connection_options_set_server_name(&tls_connection, rt->alloc, &uri->host_name)) {
                goto unlock;
            }
        }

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
                pool->key = owned_key;
                pool->manager = created;
                pool->next = rt->pools;
                rt->pools = pool;
                manager = created;
            }
        }
    unlock:
        if (tls_ready) {
            aws_tls_connection_options_clean_up(&tls_connection);
        }
    }
    aws_mutex_unlock(&rt->lock);
    return manager;
}

/* ------------------------------------------------------------------------------------------ */
/* Requests                                                                                     */
/* ------------------------------------------------------------------------------------------ */

struct ba_request {
    struct aws_allocator *alloc;
    struct aws_uri uri;
    bool uri_ready;
    struct aws_byte_buf body; /* owned copy: the CRT reads it after the caller's slice is gone */
    struct aws_byte_cursor body_cursor;
    struct aws_input_stream *body_stream;
    struct aws_http_message *message;
};

static void s_request_clean_up(struct ba_request *req) {
    if (req->message != NULL) {
        aws_http_message_release(req->message);
    }
    if (req->body_stream != NULL) {
        aws_input_stream_release(req->body_stream);
    }
    aws_byte_buf_clean_up(&req->body);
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

/* The headers a signature adds; one already on a request to sign is a previous signature. */
static bool s_signer_owns(struct aws_byte_cursor name) {
    return aws_byte_cursor_eq_c_str_ignore_case(&name, "authorization") ||
           aws_byte_cursor_eq_c_str_ignore_case(&name, "x-amz-date") ||
           aws_byte_cursor_eq_c_str_ignore_case(&name, "x-amz-security-token");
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

    if (method.len == 0 || s_has_line_break(method) || s_has_line_break(url)) {
        s_set_err(err_buf, err_cap, err_len, "the method or URL is empty or holds a line break");
        return BA_ERR_INVALID_ARG;
    }
    if (aws_uri_init_parse(&req->uri, alloc, &url)) {
        s_set_crt_err(err_buf, err_cap, err_len, "URL", aws_last_error());
        return BA_ERR_INVALID_ARG;
    }
    req->uri_ready = true;
    /* The CRT parser is lenient ("not a url" parses as a host), so the shape is checked here. */
    if (s_scheme_is_tls(&req->uri) < 0) {
        s_set_err(err_buf, err_cap, err_len, "the URL scheme must be http or https");
        return BA_ERR_INVALID_ARG;
    }
    if (req->uri.host_name.len == 0) {
        s_set_err(err_buf, err_cap, err_len, "the URL has no host");
        return BA_ERR_INVALID_ARG;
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

static uint32_t s_port_of(const struct aws_uri *uri, bool tls) {
    return uri->port != 0 ? uri->port : (tls ? 443u : 80u);
}

/* ------------------------------------------------------------------------------------------ */
/* HTTP                                                                                         */
/* ------------------------------------------------------------------------------------------ */

struct ba_http_call {
    struct aws_allocator *alloc;
    struct aws_atomic_var refs;
    struct aws_mutex lock;
    struct aws_condition_variable cv;
    struct aws_http_connection_manager *manager;

    bool acquire_done;
    bool abandoned;
    int acquire_error;
    struct aws_http_connection *connection;

    bool complete;
    bool body_too_large;
    int error_code;
    struct ba_result *result;
};

static void s_http_call_release(struct ba_http_call *call) {
    if (aws_atomic_fetch_sub(&call->refs, 1) == 1) {
        s_result_destroy(call->result);
        aws_mutex_clean_up(&call->lock);
        aws_condition_variable_clean_up(&call->cv);
        aws_mem_release(call->alloc, call);
    }
}

static void s_on_connection(struct aws_http_connection *connection, int error_code, void *user_data) {
    struct ba_http_call *call = user_data;
    aws_mutex_lock(&call->lock);
    if (call->abandoned) {
        /* The caller left at its deadline: nobody will use this connection. */
        if (connection != NULL) {
            aws_http_connection_manager_release_connection(call->manager, connection);
        }
    } else {
        call->connection = connection;
        call->acquire_error = error_code;
        call->acquire_done = true;
        aws_condition_variable_notify_all(&call->cv);
    }
    aws_mutex_unlock(&call->lock);
    s_http_call_release(call);
}

static int s_on_response_headers(
    struct aws_http_stream *stream,
    enum aws_http_header_block block,
    const struct aws_http_header *headers,
    size_t count,
    void *user_data) {

    (void)stream;
    struct ba_http_call *call = user_data;
    if (block != AWS_HTTP_HEADER_BLOCK_MAIN) {
        return AWS_OP_SUCCESS;
    }
    for (size_t i = 0; i < count; ++i) {
        if (s_result_add_header(call->result, headers[i].name, headers[i].value)) {
            return AWS_OP_ERR;
        }
    }
    return AWS_OP_SUCCESS;
}

static int s_on_response_body(struct aws_http_stream *stream, const struct aws_byte_cursor *data, void *user_data) {
    (void)stream;
    struct ba_http_call *call = user_data;
    if (call->result->body.len + data->len > BA_MAX_BODY) {
        call->body_too_large = true; /* read by the caller once the stream completes */
        return aws_raise_error(AWS_ERROR_INVALID_BUFFER_SIZE);
    }
    return aws_byte_buf_append_dynamic(&call->result->body, data);
}

static void s_on_stream_complete(struct aws_http_stream *stream, int error_code, void *user_data) {
    struct ba_http_call *call = user_data;
    int status = 0;
    if (error_code == 0) {
        aws_http_stream_get_incoming_response_status(stream, &status);
    }
    aws_mutex_lock(&call->lock);
    call->result->status = (uint32_t)status;
    call->error_code = error_code;
    call->complete = true;
    aws_condition_variable_notify_all(&call->cv);
    aws_mutex_unlock(&call->lock);
}

static bool s_acquire_done(void *user_data) {
    return ((struct ba_http_call *)user_data)->acquire_done;
}

static bool s_stream_complete(void *user_data) {
    return ((struct ba_http_call *)user_data)->complete;
}

/* Nanoseconds left until `deadline`, or -1 when it has passed. */
static int64_t s_left_ns(uint64_t deadline) {
    uint64_t now = s_now_ns();
    return now >= deadline ? -1 : (int64_t)(deadline - now);
}

/*
 * Sends one request and returns its whole response, or NULL with *out_code set.
 * `timeout_ms` bounds the call from connection acquisition to the last body byte.
 */
void *blood_aws_http_send(
    void *runtime,
    const uint8_t *method,
    size_t method_len,
    const uint8_t *url,
    size_t url_len,
    const uint8_t *headers,
    size_t headers_len,
    const uint8_t *body,
    size_t body_len,
    uint64_t timeout_ms,
    int32_t *out_code,
    uint8_t *err_buf,
    size_t err_cap,
    size_t *err_len) {

    struct ba_runtime *rt = runtime;
    int32_t code = BA_OK;
    struct ba_result *out = NULL;
    s_set_err(err_buf, err_cap, err_len, "%s", "");
    if (rt == NULL || out_code == NULL) {
        if (out_code != NULL) {
            *out_code = BA_ERR_INVALID_ARG;
        }
        return NULL;
    }
    uint64_t deadline = s_now_ns() + s_timeout_ns(timeout_ms, 60000);

    struct ba_request req;
    code = s_request_init(
        &req,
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
        s_request_clean_up(&req);
        *out_code = code;
        return NULL;
    }

    int tls = s_scheme_is_tls(&req.uri);
    uint32_t port = s_port_of(&req.uri, tls == 1);

    /* The transport's own headers: the caller (and the signer) own everything else. */
    if (!s_header_named(req.message, "host")) {
        struct aws_http_header host;
        AWS_ZERO_STRUCT(host);
        host.name = aws_byte_cursor_from_c_str("host");
        host.value = req.uri.authority;
        aws_http_message_add_header(req.message, host);
    }
    char length_text[32];
    if (!s_header_named(req.message, "content-length") && !s_header_named(req.message, "transfer-encoding")) {
        snprintf(length_text, sizeof(length_text), "%zu", body_len);
        struct aws_http_header length;
        AWS_ZERO_STRUCT(length);
        length.name = aws_byte_cursor_from_c_str("content-length");
        length.value = aws_byte_cursor_from_c_str(length_text);
        aws_http_message_add_header(req.message, length);
    }

    struct aws_http_connection_manager *manager = s_pool_for(rt, &req.uri, tls == 1, port);
    if (manager == NULL) {
        s_set_crt_err(err_buf, err_cap, err_len, "connection pool", aws_last_error());
        s_request_clean_up(&req);
        *out_code = BA_ERR_IO;
        return NULL;
    }

    struct ba_http_call *call = aws_mem_calloc(rt->alloc, 1, sizeof(struct ba_http_call));
    struct ba_result *result = s_result_new(rt->alloc);
    if (call == NULL || result == NULL) {
        if (call != NULL) {
            aws_mem_release(rt->alloc, call);
        }
        s_result_destroy(result);
        s_set_err(err_buf, err_cap, err_len, "out of memory");
        s_request_clean_up(&req);
        *out_code = BA_ERR_INTERNAL;
        return NULL;
    }
    call->alloc = rt->alloc;
    call->manager = manager;
    call->result = result;
    aws_mutex_init(&call->lock);
    aws_condition_variable_init(&call->cv);
    aws_atomic_init_int(&call->refs, 2); /* this function and the acquisition callback */

    /* 1. A connection from the pool. */
    aws_http_connection_manager_acquire_connection(manager, s_on_connection, call);
    aws_mutex_lock(&call->lock);
    int64_t left = s_left_ns(deadline);
    if (left > 0) {
        aws_condition_variable_wait_for_pred(&call->cv, &call->lock, left, s_acquire_done, call);
    }
    if (!call->acquire_done) {
        call->abandoned = true;
        aws_mutex_unlock(&call->lock);
        s_set_err(err_buf, err_cap, err_len, "timed out connecting to %.*s", (int)req.uri.authority.len, (const char *)req.uri.authority.ptr);
        code = BA_ERR_TIMEOUT;
        goto done;
    }
    struct aws_http_connection *connection = call->connection;
    int acquire_error = call->acquire_error;
    aws_mutex_unlock(&call->lock);
    if (connection == NULL || acquire_error != 0) {
        s_set_crt_err(err_buf, err_cap, err_len, "connect", acquire_error != 0 ? acquire_error : AWS_ERROR_UNKNOWN);
        code = BA_ERR_IO;
        goto done;
    }

    /* 2. The exchange. */
    struct aws_http_make_request_options options;
    AWS_ZERO_STRUCT(options);
    options.self_size = sizeof(options);
    options.request = req.message;
    options.user_data = call;
    options.on_response_headers = s_on_response_headers;
    options.on_response_body = s_on_response_body;
    options.on_complete = s_on_stream_complete;

    struct aws_http_stream *stream = aws_http_connection_make_request(connection, &options);
    if (stream == NULL || aws_http_stream_activate(stream) != AWS_OP_SUCCESS) {
        s_set_crt_err(err_buf, err_cap, err_len, "request", aws_last_error());
        if (stream != NULL) {
            aws_http_stream_release(stream);
        }
        aws_http_connection_close(connection);
        aws_http_connection_manager_release_connection(manager, connection);
        code = BA_ERR_IO;
        goto done;
    }

    bool timed_out = false;
    aws_mutex_lock(&call->lock);
    left = s_left_ns(deadline);
    if (left > 0) {
        aws_condition_variable_wait_for_pred(&call->cv, &call->lock, left, s_stream_complete, call);
    }
    if (!call->complete) {
        /* Closing the connection completes the stream with an error; wait for that callback. */
        timed_out = true;
        aws_mutex_unlock(&call->lock);
        aws_http_connection_close(connection);
        aws_mutex_lock(&call->lock);
        aws_condition_variable_wait_pred(&call->cv, &call->lock, s_stream_complete, call);
    }
    int stream_error = call->error_code;
    bool body_too_large = call->body_too_large;
    aws_mutex_unlock(&call->lock);

    aws_http_stream_release(stream);
    aws_http_connection_manager_release_connection(manager, connection);

    if (body_too_large) {
        s_set_err(err_buf, err_cap, err_len, "the response body is larger than %zu bytes", BA_MAX_BODY);
        code = BA_ERR_IO;
    } else if (timed_out) {
        s_set_err(err_buf, err_cap, err_len, "timed out waiting for the response");
        code = BA_ERR_TIMEOUT;
    } else if (stream_error != 0) {
        s_set_crt_err(err_buf, err_cap, err_len, "exchange", stream_error);
        code = BA_ERR_IO;
    } else {
        out = call->result;
        call->result = NULL;
    }

done:
    s_http_call_release(call);
    s_request_clean_up(&req);
    *out_code = code;
    return out;
}

/* ------------------------------------------------------------------------------------------ */
/* Credentials                                                                                  */
/* ------------------------------------------------------------------------------------------ */

/* The default chain: environment, profile files, web identity, ECS, IMDS. NULL with an error raised. */
static struct aws_credentials_provider *s_provider(struct ba_runtime *rt) {
    aws_mutex_lock(&rt->lock);
    if (rt->provider == NULL) {
        struct aws_credentials_provider_chain_default_options options;
        AWS_ZERO_STRUCT(options);
        options.bootstrap = rt->bootstrap;
        options.tls_ctx = rt->tls_ctx;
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

/* Resolves credentials through the default chain and copies them out. */
int32_t blood_aws_credentials_get(
    void *runtime,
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

    struct ba_runtime *rt = runtime;
    s_set_err(err_buf, err_cap, err_len, "%s", "");
    if (rt == NULL) {
        return BA_ERR_INVALID_ARG;
    }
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
    aws_condition_variable_wait_for_pred(
        &call->cv, &call->lock, (int64_t)s_timeout_ns(timeout_ms, 30000), s_creds_done, call);
    if (!call->done) {
        s_set_err(err_buf, err_cap, err_len, "timed out resolving credentials");
        code = BA_ERR_TIMEOUT;
    } else if (call->credentials == NULL) {
        s_set_crt_err(
            err_buf, err_cap, err_len, "no credentials", call->error_code != 0 ? call->error_code : AWS_AUTH_CREDENTIALS_PROVIDER_INVALID_ENVIRONMENT);
        code = BA_ERR_CREDENTIALS;
    } else {
        const struct aws_credentials *c = call->credentials;
        if (s_copy_field(aws_credentials_get_access_key_id(c), access_key, access_key_cap, access_key_len) ||
            s_copy_field(aws_credentials_get_secret_access_key(c), secret_key, secret_key_cap, secret_key_len) ||
            s_copy_field(aws_credentials_get_session_token(c), token, token_cap, token_len)) {
            s_set_err(err_buf, err_cap, err_len, "a credential is longer than its buffer");
            code = BA_ERR_INTERNAL;
        }
    }
    aws_mutex_unlock(&call->lock);
    s_creds_call_release(call);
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
 * Signs a request with Signature Version 4 and returns every header of the signed request
 * (blood_aws_result_copy_headers), or NULL with *out_code set.
 *
 * With an empty access key the runtime's default credential chain supplies the credentials and
 * they never leave C. Otherwise the given access key, secret key and optional session token sign.
 *
 * A request to Amazon S3 (s_signs_like_s3) also gets the header x-amz-content-sha256.
 */
void *blood_aws_sign(
    void *runtime,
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

    struct ba_runtime *rt = runtime;
    s_set_err(err_buf, err_cap, err_len, "%s", "");
    if (rt == NULL || out_code == NULL) {
        if (out_code != NULL) {
            *out_code = BA_ERR_INVALID_ARG;
        }
        return NULL;
    }
    if (signing_region_len == 0 || signing_name_len == 0) {
        s_set_err(err_buf, err_cap, err_len, "the signing region and name must not be empty");
        *out_code = BA_ERR_INVALID_ARG;
        return NULL;
    }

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
        struct aws_http_header host;
        AWS_ZERO_STRUCT(host);
        host.name = aws_byte_cursor_from_c_str("host");
        host.value = call->req.uri.authority;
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
        config.credentials_provider = s_provider(rt);
        if (config.credentials_provider == NULL) {
            s_set_crt_err(err_buf, err_cap, err_len, "credential chain", aws_last_error());
            code = BA_ERR_CREDENTIALS;
            goto done;
        }
    }

    aws_atomic_fetch_add(&call->refs, 1); /* the completion callback */
    if (aws_sign_request_aws(
            rt->alloc, call->signable, (const struct aws_signing_config_base *)&config, s_on_signed, call) !=
        AWS_OP_SUCCESS) {
        s_set_crt_err(err_buf, err_cap, err_len, "signing", aws_last_error());
        s_sign_call_release(call); /* the callback's reference: it will never run */
        code = BA_ERR_SIGNING;
        goto done;
    }

    aws_mutex_lock(&call->lock);
    aws_condition_variable_wait_for_pred(
        &call->cv, &call->lock, (int64_t)s_timeout_ns(timeout_ms, 30000), s_sign_done, call);
    if (!call->done) {
        call->abandoned = true;
        aws_mutex_unlock(&call->lock);
        s_set_err(err_buf, err_cap, err_len, "timed out resolving credentials for signing");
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

/* ------------------------------------------------------------------------------------------ */
/* Versions                                                                                     */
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
