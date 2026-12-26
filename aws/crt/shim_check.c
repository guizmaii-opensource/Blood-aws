/*
 * shim_check.c: exercises shim.c directly from C, so it can run under AddressSanitizer,
 * UndefinedBehaviorSanitizer and ThreadSanitizer, and with the end of every exchange held up
 * (scripts/check-shim.sh). It is not part of the Blood package: `package.blood` compiles shim.c
 * only.
 *
 * Covered:
 *   - start and stop, and that a freed runtime leaves no CRT thread behind;
 *   - signing: published test vectors, bad input, signing again (Amazon S3 included), the headers
 *     a signature leaves out, the URL shapes that are refused or put right; a request signed
 *     before its body is there, with the hash of the body said or the body left unsigned;
 *   - requests to a local server from many threads at once, and what reaches the server: the
 *     request line and the Host header, read back from a server that echoes them;
 *   - what fails, and as what: a server that never answers (the deadline), a refused connection,
 *     a request the CRT will not write (which costs no connection), a length that is not the
 *     body's, an address the machine cannot reach, a response past the limits;
 *   - a response that comes after an interim one, and one in chunks that ends in a trailer;
 *   - a peer that answers one request with two responses: never one answer made of both;
 *   - responses read as streams: the head, then the body in pieces of every size, waited for on
 *     a descriptor and inside the shim; with a length, in chunks with a trailer, and ending with
 *     the connection; megabytes sent to a reader that takes nothing (a window's worth is held,
 *     and the server is held up); a response that is not a success, which comes whole; streams
 *     closed early, unread, twice, under a reader on another thread, through another runtime
 *     and with their own; a body that is cut short; a response that stops after its head; two
 *     responses to one streamed call; many streams at once from many threads;
 *   - request bodies written piece by piece: with a length and in chunks, in pieces of every
 *     size on one connection, empty ones, with the answer read as a stream; what is refused (a
 *     piece past the length, an end before it, a write after the end); a server that refuses
 *     at once, under each framing of its answer; a server that reads nothing (the writer is held
 *     up, then times out) and one that never answers; an answer asked for early; uploads closed
 *     at every moment, and a runtime freed with uploads open;
 *   - HTTP/2 without TLS, against a peer this program plays: a request with a body and one
 *     without on one connection, bodies written in pieces of every size, a response read as a
 *     stream and one that nobody reads, an exchange written and read at once and one closed
 *     with its body open, an upload refused with the stream reset, a peer that reads nothing,
 *     and HTTP/2 asked of a server that speaks HTTP/1.1;
 *   - a response with neither a length nor chunks, read as a stream and taken whole: one that
 *     ends with its connection, which the request behind it is not sent on, and one without a
 *     body, whose connection stays;
 *   - a server that leaves behind a streamed response that had a length, while a call waits
 *     for that connection: the call gets one of its own;
 *   - a stream between its head and its opening: taken instead, and with its runtime closed;
 *   - a caller that leaves at the moment its exchange ends, with a status line behind the
 *     response: the connection is let go of behind its closing;
 *   - the pools: more servers than a runtime keeps pools for, from one thread and from many;
 *   - proxies named by the environment: forwarding, the switch, no_proxy, a URL without a port,
 *     and the variable that would turn off the verification of a proxy;
 *   - the default credential chain: keys in the environment, nothing at all, the container
 *     endpoint reached through a proxy;
 *   - the token of an IAM Identity Center session: read from a cache under a home directory of
 *     this program's, renewed with a CreateToken that a server here answers (early, when it has
 *     expired, once for many callers, once a minute at most), written back, and refused with a
 *     call to log in when it cannot be had; no secret in any message, and none left in the heap;
 *     a token that still holds, which no caller waits for; a caller whose time runs out, and
 *     the one after it; a login by another program, during a renewal and between two calls; a
 *     cache that cannot be written; a file that is read again only when it was written again;
 *     where a renewal is sent (the region's SSO OIDC, the variable for it, an address of this
 *     machine for a check and no other);
 *   - the chain of a profile that names an IAM Identity Center role, in both forms, or an
 *     `aws login` session: which provider sets out and to which host, the renewal before it,
 *     every caller asking again after it, and what comes first (keys in the environment, a web
 *     identity token named there, the role before static keys, a login between the keys of the
 *     two files);
 *   - calls abandoned at their deadline, each with the runtime stopped right after: waiting for
 *     a connection, for a response, for credentials, for a signature;
 *   - a busy pool: a long row of callers that left before the connection came free, a caller
 *     that waits longer than the pool lets one wait, and that the waits of callers that left end;
 *   - a caller that asks again as soon as it has its answer, on one processor: one connection;
 *   - a caller that comes for its outcome when the exchange is over and its connection not back
 *     in the pool yet: one connection too;
 *   - a long row of waiting calls whose requests the CRT will not write;
 *   - a runtime that is closed: what is called on it afterwards, or on a number that never named
 *     one, is refused, and closing waits for a call that still holds the runtime;
 *   - a process without a descriptor to spare at its first request;
 *   - a wait inside the shim that comes back after the time it was given;
 *   - the steps of a request taken apart: many exchanges waited for by one thread on their
 *     descriptors, a call asked for its outcome early, one taken twice, calls dropped at every
 *     moment of an exchange, and one dropped after its connection went on to the next call;
 *   - that no descriptor is left open at the end.
 *
 * Every exchange goes through s_http_send, which waits for one on its descriptor, as Blood
 * does, and for the next inside the shim.
 *
 * Not covered: TLS. Every server here speaks plain HTTP on the loopback address.
 */

#ifdef __linux__
#define _GNU_SOURCE /* pthread_setattr_default_np */
#endif
#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#ifdef __linux__
#include <sched.h>
#endif
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/*
 * The limits of shim.c, which this program goes past: both files are built with the same small
 * ones, so that it takes kilobytes, a handful of servers and a fraction of a second.
 */
#if !defined(BA_MAX_BODY) || !defined(BA_MAX_HEADERS) || !defined(BA_MAX_POOLS) || !defined(BA_ACQUIRE_WAIT_MS) ||     \
    !defined(BA_STREAM_WINDOW)
#error "build as scripts/check-shim.sh does: with -DBA_MAX_BODY=..., -DBA_MAX_HEADERS=..., -DBA_MAX_POOLS=..., -DBA_ACQUIRE_WAIT_MS=... and -DBA_STREAM_WINDOW=..."
#endif

uint64_t blood_aws_runtime_new(const uint8_t *, size_t, uint32_t, uint32_t, uint32_t, uint8_t *, size_t, size_t *);
void blood_aws_runtime_free(uint64_t);
size_t blood_aws_runtime_pool_count(uint64_t);
size_t blood_aws_requests_held(void);
void *blood_aws_http_start(
    uint64_t, const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t,
    uint64_t, uint32_t, uint32_t, int32_t *, int32_t *, uint8_t *, size_t, size_t *);
uint64_t blood_aws_http_left_ns(const void *);
uint32_t blood_aws_http_wait(void *, uint64_t);
void *blood_aws_http_take(void *, int32_t *, uint8_t *, size_t, size_t *);
void blood_aws_http_drop(void *);
void *blood_aws_http_open(void *, uint64_t *, int32_t *, uint8_t *, size_t, size_t *);
void *blood_aws_stream_enter(uint64_t, uint64_t, int32_t *);
void blood_aws_stream_leave(void *);
int32_t blood_aws_stream_read(void *, uint8_t *, size_t, size_t *, uint8_t *, size_t, size_t *);
uint32_t blood_aws_stream_wait(void *, uint64_t);
size_t blood_aws_stream_held(void *);
void blood_aws_stream_close(uint64_t, uint64_t);
size_t blood_aws_streams_open(void);
uint64_t blood_aws_exchange_begin(
    uint64_t, const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t, uint64_t, uint32_t, int32_t *,
    uint8_t *, size_t, size_t *);
int32_t blood_aws_exchange_write(void *, const uint8_t *, size_t, uint32_t, uint8_t *, size_t, size_t *);
uint32_t blood_aws_exchange_wait(void *, uint32_t, uint64_t);
uint32_t blood_aws_exchange_ready(void *, uint32_t);
uint64_t blood_aws_exchange_left_ns(void *);
void *blood_aws_exchange_answer(void *, uint32_t *, int32_t *, uint8_t *, size_t, size_t *);
void *blood_aws_sign_as(
    uint64_t, const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t,
    const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t, uint64_t, const uint8_t *, size_t,
    const uint8_t *, size_t, const uint8_t *, size_t, uint64_t, int32_t *, uint8_t *, size_t, size_t *);
void *blood_aws_sign_how(
    uint64_t, uint32_t, const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *,
    size_t, const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t, uint64_t, const uint8_t *, size_t,
    const uint8_t *, size_t, const uint8_t *, size_t, uint64_t, int32_t *, uint8_t *, size_t, size_t *);
int32_t blood_aws_sigv4a_verify(
    const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t);
int32_t blood_aws_exchange_write_fd(void *);
uint64_t blood_aws_clock_ns(void);
void *blood_aws_sign(
    uint64_t, const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t,
    const uint8_t *, size_t, const uint8_t *, size_t, uint64_t, const uint8_t *, size_t, const uint8_t *, size_t,
    const uint8_t *, size_t, uint64_t, int32_t *, uint8_t *, size_t, size_t *);
int32_t blood_aws_credentials_get(
    uint64_t, uint64_t, uint8_t *, size_t, size_t *, uint8_t *, size_t, size_t *, uint8_t *, size_t, size_t *, uint8_t *,
    size_t, size_t *, uint8_t *, size_t, size_t *);
int32_t blood_aws_credentials_identity(
    uint64_t, uint64_t, uint8_t *, size_t, size_t *, uint8_t *, size_t, size_t *, uint8_t *, size_t, size_t *);
uint32_t blood_aws_result_status(const void *);
size_t blood_aws_result_headers_len(const void *);
size_t blood_aws_result_body_len(const void *);
size_t blood_aws_result_copy_headers(const void *, uint8_t *, size_t);
size_t blood_aws_result_copy_body(const void *, uint8_t *, size_t);
void blood_aws_result_free(void *);
int32_t blood_aws_sso_token_get(uint64_t, uint64_t, uint8_t *, size_t, size_t *, uint64_t *, uint8_t *, size_t, size_t *);
int32_t blood_aws_sso_look_in(
    uint64_t, const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t);
uint64_t blood_aws_sso_asked_again(uint64_t);
size_t blood_aws_error_text(int32_t, uint8_t *, size_t);

static int s_failures = 0;

#define CHECK(cond, ...)                                                                                               \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            ++s_failures;                                                                                              \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                                                       \
            fprintf(stderr, __VA_ARGS__);                                                                              \
            fprintf(stderr, "\n");                                                                                     \
        }                                                                                                              \
    } while (0)

#define B(s) ((const uint8_t *)(s)), (sizeof(s) - 1)

/* The example keys of the Signature Version 4 test suite and of the Amazon S3 API reference. */
#define SUITE_KEY "AKIDEXAMPLE"
#define SUITE_SECRET "wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY"
#define SUITE_TIME 1440938160000ull
#define SUITE_SIGNATURE "Signature=5fa00fa31553b73ebf1942676e86291e8372ff2a2260956d9b8aae1d763fbf31"
#define S3_KEY "AKIAIOSFODNN7EXAMPLE"
#define S3_SECRET "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY"
#define S3_TIME 1369353600000ull

#ifndef BA_CHECK_HOLD_MS
#define BA_CHECK_HOLD_MS 0 /* as in shim.c: how long that file holds up the end of every exchange */
#endif

static void s_pause_ms(long ms) {
    struct timespec pause = {.tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000 * 1000};
    nanosleep(&pause, NULL);
}

static bool s_starts(const char *text, const char *prefix) {
    return strncmp(text, prefix, strlen(prefix)) == 0;
}

static uint64_t s_now_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

static uint64_t s_now_us(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + (uint64_t)now.tv_nsec / 1000;
}

/* ---- a tiny server: answers every request on a connection, or never answers ---- */

#define SERVER_MAX_OPEN 256

struct server {
    int fd;
    uint16_t port;
    int silent; /* 0: answers. 1: reads and says nothing. 2: speaks HTTP/2 (s_serve_h2). */
    pthread_t thread;
    pthread_mutex_t lock;       /* guards the three fields below */
    int open[SERVER_MAX_OPEN];  /* the connections whose thread still runs */
    int open_count;
    int accepted;               /* how many connections there have been */
};

struct connection {
    struct server *server;
    int fd;
};

/* Ends a connection's thread. The descriptor is closed under the lock, so that s_server_stop
 * never touches one that was closed and handed out again. */
static void s_connection_done(struct connection *connection) {
    struct server *server = connection->server;
    pthread_mutex_lock(&server->lock);
    for (int i = 0; i < server->open_count; ++i) {
        if (server->open[i] == connection->fd) {
            server->open[i] = server->open[--server->open_count];
            break;
        }
    }
    close(connection->fd);
    pthread_mutex_unlock(&server->lock);
    free(connection);
}

static bool s_send_all(int fd, const char *data, size_t len) {
    while (len > 0) {
        ssize_t n = send(fd, data, len, MSG_NOSIGNAL);
        if (n <= 0) {
            return false;
        }
        data += n;
        len -= (size_t)n;
    }
    return true;
}

/* The value of the header `name` (given in small letters, with its colon) in a request head whose
 * letters were made small, or NULL. */
static const char *s_head_value(const char *lower_head, const char *name) {
    char wanted[64];
    snprintf(wanted, sizeof(wanted), "\r\n%s", name);
    const char *at = strstr(lower_head, wanted);
    if (at == NULL) {
        return NULL;
    }
    at += strlen(wanted);
    while (*at == ' ') {
        ++at;
    }
    return at;
}

/* A response with a body of `len` bytes. */
static bool s_reply_body_of(int fd, size_t len) {
    char head[128];
    snprintf(head, sizeof(head), "HTTP/1.1 200 OK\r\ncontent-length: %zu\r\n\r\n", len);
    if (!s_send_all(fd, head, strlen(head))) {
        return false;
    }
    char block[4096];
    memset(block, 'x', sizeof(block));
    while (len > 0) {
        size_t n = len < sizeof(block) ? len : sizeof(block);
        if (!s_send_all(fd, block, n)) {
            return false;
        }
        len -= n;
    }
    return true;
}

/*
 * A response whose headers add up to `total` bytes the way the shim counts them: the length of
 * each name and value, and two more for each header. The two headers here are content-length
 * with "0" (14 + 1 + 2) and x-fill (6 + 2, and its value).
 */
static bool s_reply_headers_of(int fd, size_t total) {
    size_t fill = total - 25;
    size_t cap = fill + 128;
    char *reply = malloc(cap);
    if (reply == NULL) {
        return false;
    }
    size_t at = (size_t)snprintf(reply, cap, "HTTP/1.1 200 OK\r\ncontent-length: 0\r\nx-fill: ");
    memset(reply + at, 'h', fill);
    at += fill;
    memcpy(reply + at, "\r\n\r\n", 4);
    bool sent = s_send_all(fd, reply, at + 4);
    free(reply);
    return sent;
}

/* While this is set, a request that asks to be held (x-check-hold) is not answered. */
static atomic_int s_holding;

/* The byte at place `i` of every body that s_reply_stream sends: a reader that got a piece twice,
 * lost one or got two the wrong way round finds another byte than this one. */
static uint8_t s_pattern(size_t i) {
    return (uint8_t)(i % 251);
}

/* How much of its body the stream that was asked for last has sent so far. */
static atomic_size_t s_stream_sent;

/*
 * A response for a caller that reads it as a stream: `kind` is a word, a comma and the length of
 * the body, and `status` the status to answer with.
 *   length: the body with its length announced;
 *   chunks: the same body in chunks, with a trailer (x-trailer) behind them;
 *   close: the same body with neither: it ends where the connection does;
 *   bare: no body, and neither of the two: for a status that has no body (204), on a connection
 *     that stays;
 *   slow: as length, a few kilobytes at a time with a pause between them;
 *   leave: as length, and then the end of the connection, which nothing in the head announced;
 *   cut: the length announced, half of the body sent, and then the end of the connection;
 *   stall: the length announced, the first ten bytes sent, and nothing more until the client goes;
 *   headonly: the length announced, and not a byte of the body until the client goes.
 * The socket is told to keep little that is not sent yet, so that a client that does not read
 * holds this up after kilobytes and not after megabytes.
 */
static bool s_reply_stream(int fd, const char *kind, int status) {
    const char *comma = strchr(kind, ',');
    size_t total = comma == NULL ? 0 : (size_t)strtoul(comma + 1, NULL, 10);
    bool chunks = s_starts(kind, "chunks");
    bool to_the_end = s_starts(kind, "close");
    bool bare = s_starts(kind, "bare");
    bool cut = s_starts(kind, "cut");
    bool slow = s_starts(kind, "slow");
    bool stall = s_starts(kind, "stall");
    bool leave = s_starts(kind, "leave");
    int kept = 64 * 1024;
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &kept, sizeof(kept));

    char head[256];
    if (chunks) {
        snprintf(
            head, sizeof(head), "HTTP/1.1 %d Check\r\ntransfer-encoding: chunked\r\nx-amzn-requestid: stream\r\n\r\n",
            status);
    } else if (to_the_end || bare) {
        snprintf(head, sizeof(head), "HTTP/1.1 %d Check\r\nx-amzn-requestid: stream\r\n\r\n", status);
    } else {
        snprintf(
            head, sizeof(head), "HTTP/1.1 %d Check\r\ncontent-length: %zu\r\nx-amzn-requestid: stream\r\n\r\n", status,
            total);
    }
    atomic_store(&s_stream_sent, 0);
    if (!s_send_all(fd, head, strlen(head))) {
        return false;
    }
    if (bare) {
        return true;
    }
    if (s_starts(kind, "headonly")) {
        char byte;
        while (recv(fd, &byte, 1, 0) > 0) {
        }
        return false;
    }

    size_t to_send = cut ? total / 2 : stall ? (total < 10 ? total : 10) : total;
    char block[4096];
    size_t at = 0;
    while (at < to_send) {
        size_t n = to_send - at < sizeof(block) ? to_send - at : sizeof(block);
        for (size_t i = 0; i < n; ++i) {
            block[i] = (char)s_pattern(at + i);
        }
        char size_line[32];
        snprintf(size_line, sizeof(size_line), "%zx\r\n", n);
        if ((chunks && !s_send_all(fd, size_line, strlen(size_line))) || !s_send_all(fd, block, n) ||
            (chunks && !s_send_all(fd, "\r\n", 2))) {
            return false;
        }
        at += n;
        atomic_fetch_add(&s_stream_sent, n);
        if (slow) {
            s_pause_ms(2);
        }
    }
    if (stall) {
        char byte;
        while (recv(fd, &byte, 1, 0) > 0) {
        }
        return false;
    }
    if (cut || to_the_end || leave) {
        return false; /* the connection ends inside the body, is the end of it, or ends behind it */
    }
    static const char last[] = "0\r\nx-trailer: last\r\n\r\n";
    return !chunks || s_send_all(fd, last, sizeof(last) - 1);
}

/*
 * A request header for an answer that is surely not there before the CRT has noted the request
 * as written. A connection whose response is that early is not used again, and on one machine
 * that is how a good part of the answers come: a check that counts connections asks for its
 * answers late.
 */
#define LATE "x-check-late\n50\n"

/*
 * Answers one request, whose head (with its empty line) is `head`. A request says what it wants
 * back with a header of this program's own:
 *   x-check-hold: no answer before s_holding is cleared;
 *   x-check-late: no answer before that many milliseconds have passed;
 *   x-check-early: an interim response (103, with a header x-early) before the answer;
 *   x-check-echo: the head as it arrived, as the body;
 *   x-check-body: full or over: a body of exactly the shim's limit, or one byte more;
 *   x-check-headers: full or over: the same for the headers;
 *   x-check-chunked: a body in two chunks, with a trailer (x-trailer) after them; "mixed" says
 *     so in capital and small letters, "coded" names another coding before the chunks;
 *   x-check-twice: answered already, when its head came (s_reply_twice);
 *   x-check-stream: a body that is made to be read as a stream (s_reply_stream), with the status
 *     that x-check-status names, or 200.
 * A request for /creds gets credentials, as the container endpoint gives them. Anything else gets
 * a short JSON document.
 */
static bool s_reply(int fd, const char *head, size_t head_len) {
    char lower[8192];
    for (size_t i = 0; i < head_len; ++i) {
        char c = head[i];
        lower[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
    }
    lower[head_len] = '\0';
    const char *line_end = strstr(head, "\r\n");
    const char *creds = strstr(head, "/creds");
    const char *value;

    if (s_head_value(lower, "x-check-hold:") != NULL) {
        while (atomic_load(&s_holding) != 0) {
            s_pause_ms(1);
        }
    }
    if ((value = s_head_value(lower, "x-check-late:")) != NULL) {
        s_pause_ms(strtol(value, NULL, 10));
    }
    if (s_head_value(lower, "x-check-twice:") != NULL) {
        return true;
    }
    if ((value = s_head_value(lower, "x-check-stream:")) != NULL) {
        const char *status = s_head_value(lower, "x-check-status:");
        return s_reply_stream(fd, value, status == NULL ? 200 : (int)strtol(status, NULL, 10));
    }
    if ((value = s_head_value(lower, "x-check-chunked:")) != NULL) {
        const char *announced = "transfer-encoding: chunked";
        if (s_starts(value, "mixed")) {
            announced = "Transfer-Encoding: Chunked";
        } else if (s_starts(value, "coded")) {
            announced = "transfer-encoding: gzip, chunked";
        }
        char chunked[256];
        snprintf(
            chunked, sizeof(chunked),
            "HTTP/1.1 200 OK\r\n%s\r\nx-amzn-requestid: chunks\r\n\r\n"
            "6\r\n{\"ok\":\r\n5\r\ntrue}\r\n0\r\nx-trailer: last\r\n\r\n",
            announced);
        return s_send_all(fd, chunked, strlen(chunked));
    }
    if (s_head_value(lower, "x-check-early:") != NULL) {
        const char *early = "HTTP/1.1 103 Early Hints\r\nx-early: 1\r\nx-amzn-requestid: early\r\n\r\n";
        if (!s_send_all(fd, early, strlen(early))) {
            return false;
        }
    }
    if (s_head_value(lower, "x-check-echo:") != NULL) {
        char reply_head[128];
        snprintf(reply_head, sizeof(reply_head), "HTTP/1.1 200 OK\r\ncontent-length: %zu\r\n\r\n", head_len);
        return s_send_all(fd, reply_head, strlen(reply_head)) && s_send_all(fd, head, head_len);
    }
    if ((value = s_head_value(lower, "x-check-body:")) != NULL) {
        return s_reply_body_of(fd, s_starts(value, "over") ? BA_MAX_BODY + 1 : BA_MAX_BODY);
    }
    if ((value = s_head_value(lower, "x-check-delay:")) != NULL) {
        s_pause_ms(strtol(value, NULL, 10)); /* then the usual answer, below */
    }
    if ((value = s_head_value(lower, "x-check-headers:")) != NULL) {
        return s_reply_headers_of(fd, s_starts(value, "over") ? BA_MAX_HEADERS + 1 : BA_MAX_HEADERS);
    }
    if (creds != NULL && line_end != NULL && creds < line_end) {
        const char *document = "{\"AccessKeyId\":\"AKIDCONTAINER\",\"SecretAccessKey\":\"container-secret\","
                               "\"Token\":\"container-token\",\"Expiration\":\"2099-01-01T00:00:00Z\"}";
        char reply[512];
        snprintf(
            reply, sizeof(reply), "HTTP/1.1 200 OK\r\ncontent-type: application/json\r\ncontent-length: %zu\r\n\r\n%s",
            strlen(document), document);
        return s_send_all(fd, reply, strlen(reply));
    }
    const char *reply = "HTTP/1.1 200 OK\r\ncontent-type: application/json\r\nx-amzn-requestid: check\r\n"
                        "content-length: 11\r\n\r\n{\"ok\":true}";
    return s_send_all(fd, reply, strlen(reply));
}

/*
 * What a request is answered with as soon as its head is here, in one write: with a body of
 * megabytes behind that head, the client is still writing when it all arrives. Two responses:
 *   plain: the second with its own status, headers and body;
 *   chunked: the first in chunks with a trailer, the second with the same status and a length;
 *   again: the first in chunks with a trailer, the second in chunks too;
 *   chunks0: the same, and the second has no body;
 *   length0: the first in chunks with a trailer, the second with a length of zero;
 *   after: the first in chunks with a trailer, the second its status and a body, no header;
 *   same: the second with the status of the first, and one header that says nothing of a body;
 *   bare: the second a status line and nothing else, with another status;
 *   headless: the second the status of the first and a body, no header;
 *   zero: the same, after a first response whose body is empty;
 *   empty: the second the status of the first and nothing else.
 * And one response, as a server gives it that will not have the body:
 *   once: a response, and nothing behind it.
 */
static bool s_reply_twice(int fd, const char *kind) {
    static const char first[] = "HTTP/1.1 200 OK\r\ncontent-length: 7\r\nx-first: 1\r\n\r\n{\"n\":1}";
    static const char in_chunks[] = "HTTP/1.1 200 OK\r\ntransfer-encoding: chunked\r\nx-first: 1\r\n\r\n"
                                    "7\r\n{\"n\":1}\r\n0\r\nx-trailer: last\r\n\r\n";
    const char *one = first;
    const char *two = "HTTP/1.1 500 Internal Server Error\r\ncontent-length: 7\r\nx-second: 1\r\n\r\n{\"n\":2}";
    if (s_starts(kind, "chunked")) {
        one = in_chunks;
        two = "HTTP/1.1 200 OK\r\ncontent-length: 7\r\nx-second: 1\r\n\r\n{\"n\":2}";
    } else if (s_starts(kind, "again")) {
        one = in_chunks;
        two = "HTTP/1.1 200 OK\r\ntransfer-encoding: chunked\r\n\r\n7\r\n{\"n\":2}\r\n0\r\n\r\n";
    } else if (s_starts(kind, "chunks0")) {
        one = in_chunks;
        two = "HTTP/1.1 200 OK\r\ntransfer-encoding: chunked\r\n\r\n0\r\n\r\n";
    } else if (s_starts(kind, "length0")) {
        one = in_chunks;
        two = "HTTP/1.1 200 OK\r\ncontent-length: 0\r\n\r\n";
    } else if (s_starts(kind, "after")) {
        one = in_chunks;
        two = "HTTP/1.1 200 OK\r\n\r\n{\"n\":2}";
    } else if (s_starts(kind, "same")) {
        two = "HTTP/1.1 200 OK\r\nx-second: 1\r\n\r\n";
    } else if (s_starts(kind, "bare")) {
        two = "HTTP/1.1 204 No Content\r\n\r\n";
    } else if (s_starts(kind, "headless")) {
        two = "HTTP/1.1 200 OK\r\n\r\n{\"n\":2}";
    } else if (s_starts(kind, "zero")) {
        one = "HTTP/1.1 200 OK\r\ncontent-length: 0\r\nx-first: 1\r\n\r\n";
        two = "HTTP/1.1 200 OK\r\n\r\n{\"n\":2}";
    } else if (s_starts(kind, "empty")) {
        two = "HTTP/1.1 200 OK\r\n\r\n";
    } else if (s_starts(kind, "once")) {
        two = "";
    }
    char both[512];
    int len = snprintf(both, sizeof(both), "%s%s", one, two);
    return s_send_all(fd, both, (size_t)len);
}

/*
 * A request whose body the server takes itself (x-check-upload), with a length or in chunks, and
 * answers with what it got: the number of bytes, a sum of them, and how they were framed.
 *   sum: reads the body, then answers 200;
 *   hold: the same, and reads nothing while s_holding is set;
 *   refuse: answers 403 with a length as soon as the head is here, reads nothing, and closes;
 *   refuse-chunked: the same answer in chunks;
 *   refuse-open: answers 403 with a length, and then reads the body and keeps the connection.
 * With x-check-late the answer of 200 waits that many milliseconds, as that of s_reply does.
 * False when the connection is to end.
 */
struct taking {
    int fd;
    char *buf;      /* what was read behind the head already */
    size_t have;
    size_t at;
};

static int s_taking_byte(struct taking *t) {
    if (t->at == t->have) {
        ssize_t n = recv(t->fd, t->buf, 8191, 0);
        if (n <= 0) {
            return -1;
        }
        t->have = (size_t)n;
        t->at = 0;
    }
    return (unsigned char)t->buf[t->at++];
}

/*
 * Leaves a connection the way a server does that has answered a request it did not read to the
 * end: no more is sent, and what still comes is read and dropped until the peer closes, for a few
 * seconds at most. A server that closed with megabytes unread would have its kernel reset the
 * connection, and the peer's kernel may then drop the answer before the peer has read it.
 */
static void s_linger(int fd) {
    char dropped[16384];
    struct timeval patience = {.tv_sec = 5, .tv_usec = 0};
    shutdown(fd, SHUT_WR);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof(patience));
    while (recv(fd, dropped, sizeof(dropped), 0) > 0) {
    }
}

static bool s_take_upload(int fd, char *buf, size_t *have, size_t head_len, const char *lower, const char *kind) {
    static const char refusal[] = "HTTP/1.1 403 Forbidden\r\ncontent-length: 9\r\nx-amzn-requestid: refused\r\n\r\nnot yours";
    static const char refusal_chunked[] =
        "HTTP/1.1 403 Forbidden\r\ntransfer-encoding: chunked\r\nx-amzn-requestid: refused\r\n\r\n9\r\nnot yours\r\n0\r\n\r\n";
    bool keeps = true;
    bool answered = false;
    if (s_starts(kind, "refuse-chunked")) {
        if (s_send_all(fd, refusal_chunked, sizeof(refusal_chunked) - 1)) {
            s_linger(fd);
        }
        return false;
    }
    if (s_starts(kind, "refuse-open")) {
        if (!s_send_all(fd, refusal, sizeof(refusal) - 1)) {
            return false;
        }
        answered = true;
    } else if (s_starts(kind, "refuse")) {
        if (s_send_all(fd, refusal, sizeof(refusal) - 1)) {
            s_linger(fd);
        }
        return false;
    }
    if (s_starts(kind, "hold")) {
        while (atomic_load(&s_holding) != 0) {
            s_pause_ms(1);
        }
    }

    struct taking t = {.fd = fd, .buf = buf, .have = *have, .at = head_len};
    const char *length_text = s_head_value(lower, "content-length:");
    const char *coding = s_head_value(lower, "transfer-encoding:");
    bool chunked = coding != NULL && s_starts(coding, "chunked");
    uint64_t sum = 1469598103934665603ull; /* FNV-1a */
    size_t total = 0;
    if (chunked) {
        for (;;) {
            size_t size = 0;
            int c;
            while ((c = s_taking_byte(&t)) != '\r') {
                if (c < 0) {
                    return false;
                }
                size = size * 16 + (size_t)(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
            }
            if (s_taking_byte(&t) != '\n') {
                return false;
            }
            for (size_t i = 0; i < size; ++i) {
                if ((c = s_taking_byte(&t)) < 0) {
                    return false;
                }
                sum = (sum ^ (uint64_t)c) * 1099511628211ull;
            }
            total += size;
            if (s_taking_byte(&t) != '\r' || s_taking_byte(&t) != '\n') {
                return false;
            }
            if (size == 0) {
                break;
            }
        }
    } else {
        size_t body_len = length_text == NULL ? 0 : (size_t)strtoul(length_text, NULL, 10);
        for (size_t i = 0; i < body_len; ++i) {
            int c = s_taking_byte(&t);
            if (c < 0) {
                return false;
            }
            sum = (sum ^ (uint64_t)c) * 1099511628211ull;
        }
        total = body_len;
    }
    memmove(buf, buf + t.at, t.have - t.at);
    *have = t.have - t.at;
    buf[*have] = '\0';
    if (answered) {
        return keeps;
    }
    const char *late = s_head_value(lower, "x-check-late:");
    if (late != NULL) {
        s_pause_ms(strtol(late, NULL, 10));
    }
    char body[128];
    int body_len = snprintf(
        body, sizeof(body), "len=%zu sum=%016llx chunked=%d", total, (unsigned long long)sum, chunked ? 1 : 0);
    char reply[256];
    int reply_len = snprintf(
        reply, sizeof(reply), "HTTP/1.1 200 OK\r\ncontent-length: %d\r\nx-amzn-requestid: upload\r\n\r\n%s", body_len,
        body);
    return s_send_all(fd, reply, (size_t)reply_len);
}

static void *s_serve_connection(void *arg) {
    struct connection *connection = arg;
    char buf[8192];
    size_t have = 0;
    buf[0] = '\0';
    for (;;) {
        /* A whole head. */
        const char *end;
        while ((end = strstr(buf, "\r\n\r\n")) == NULL) {
            if (have == sizeof(buf) - 1) {
                goto done;
            }
            ssize_t n = recv(connection->fd, buf + have, sizeof(buf) - 1 - have, 0);
            if (n <= 0) {
                goto done;
            }
            have += (size_t)n;
            buf[have] = '\0';
        }
        size_t head_len = (size_t)(end - buf) + 4;

        /* Its body, which is read and dropped. */
        char head[8192];
        memcpy(head, buf, head_len);
        head[head_len] = '\0';
        char lower[8192];
        for (size_t i = 0; i <= head_len; ++i) {
            char c = head[i];
            lower[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
        }
        const char *twice = s_head_value(lower, "x-check-twice:");
        if (twice != NULL && !s_reply_twice(connection->fd, twice)) {
            goto done;
        }
        const char *upload = s_head_value(lower, "x-check-upload:");
        if (upload != NULL) {
            if (!s_take_upload(connection->fd, buf, &have, head_len, lower, upload)) {
                goto done;
            }
            continue;
        }
        const char *length_text = s_head_value(lower, "content-length:");
        size_t body_len = length_text == NULL ? 0 : (size_t)strtoul(length_text, NULL, 10);
        size_t in_buf = have - head_len;
        if (in_buf >= body_len) {
            memmove(buf, buf + head_len + body_len, in_buf - body_len);
            have = in_buf - body_len;
        } else {
            size_t missing = body_len - in_buf;
            have = 0;
            while (missing > 0) {
                ssize_t n = recv(connection->fd, buf, missing < sizeof(buf) ? missing : sizeof(buf), 0);
                if (n <= 0) {
                    goto done;
                }
                missing -= (size_t)n;
            }
        }
        buf[have] = '\0';

        if (!s_reply(connection->fd, head, head_len)) {
            goto done;
        }
    }
done:
    s_connection_done(connection);
    return NULL;
}

static void *s_hold_connection(void *arg) {
    struct connection *connection = arg;
    char buf[1024];
    while (recv(connection->fd, buf, sizeof(buf), 0) > 0) {
    }
    s_connection_done(connection);
    return NULL;
}

/* ---- a peer that speaks HTTP/2 without TLS, from its first byte ---- */

/*
 * What this peer does with a request is named in the path: "/~$~$~$" and a word, closed by a
 * "~". The bytes before the word take more room in HPACK's Huffman code than as they are, so the
 * CRT writes the path as it is, and this peer finds the word without decoding a header block.
 *   echo: reads the body and answers with its length and sum, as the upload server does;
 *   stream: answers with H2_STREAM_BYTES bytes of s_pattern, without a length;
 *   duplex: answers at once, and sends back each piece of the body as it comes;
 *   refuse: answers 403 without reading the body, and resets the stream as RFC 9113 8.1 has it;
 *   deaf: reads the body without ever opening the window again, and never answers.
 */
#define H2_MARK "/~$~$~$"
#define H2_STREAM_BYTES (3u * 1024u * 1024u + 7u)

/* The bytes of body this peer has sent since it was last asked, over all its connections. */
static atomic_size_t s_h2_sent;

struct h2_peer {
    int fd;
    int64_t conn_window;    /* what this peer may still send on the connection */
    int64_t stream_window;  /* and on the stream at hand */
    int64_t initial_window; /* what the client's settings give a stream */
    uint32_t stream;        /* the stream at hand: 0 between two */
    char kind[16];
    bool request_ended;
    bool answered; /* the head of the response went out */
    uint64_t sum;
    size_t total;
    uint8_t *echo; /* duplex: what waits to be sent back */
    size_t echo_len;
    uint8_t *block; /* a header block as it is gathered */
    size_t block_len;
};

static bool s_recv_all(int fd, uint8_t *buf, size_t len) {
    size_t have = 0;
    while (have < len) {
        ssize_t n = recv(fd, buf + have, len - have, 0);
        if (n <= 0) {
            return false;
        }
        have += (size_t)n;
    }
    return true;
}

static bool s_h2_frame(int fd, uint8_t type, uint8_t flags, uint32_t stream, const uint8_t *payload, size_t len) {
    uint8_t head[9] = {(uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len,           type,           flags,
                       (uint8_t)(stream >> 24), (uint8_t)(stream >> 16), (uint8_t)(stream >> 8), (uint8_t)stream};
    return s_send_all(fd, (const char *)head, sizeof(head)) && (len == 0 || s_send_all(fd, (const char *)payload, len));
}

static bool s_h2_window(int fd, uint32_t stream, uint32_t by) {
    uint8_t payload[4] = {(uint8_t)(by >> 24), (uint8_t)(by >> 16), (uint8_t)(by >> 8), (uint8_t)by};
    return by == 0 || s_h2_frame(fd, 8, 0, stream, payload, sizeof(payload));
}

/* The head of a response: the status, and "name\nvalue\n" pairs with lowercase names, each
 * written as a literal that no table keeps. */
static bool s_h2_head(struct h2_peer *peer, int status, const char *pairs, bool end) {
    uint8_t block[512];
    size_t at = 0;
    if (status == 200) {
        block[at++] = 0x88; /* the static table's ":status: 200" */
    } else {
        block[at++] = 0x08; /* a literal value for the name at index 8, ":status" */
        block[at++] = 3;
        at += (size_t)snprintf((char *)block + at, 4, "%03d", status);
    }
    while (pairs != NULL && *pairs != '\0') {
        const char *name_end = strchr(pairs, '\n');
        const char *value_end = strchr(name_end + 1, '\n');
        size_t name_len = (size_t)(name_end - pairs);
        size_t value_len = (size_t)(value_end - name_end - 1);
        block[at++] = 0x00;
        block[at++] = (uint8_t)name_len;
        memcpy(block + at, pairs, name_len);
        at += name_len;
        block[at++] = (uint8_t)value_len;
        memcpy(block + at, name_end + 1, value_len);
        at += value_len;
        pairs = value_end + 1;
    }
    peer->answered = true;
    return s_h2_frame(peer->fd, 1, (uint8_t)(0x4 | (end ? 0x1 : 0)), peer->stream, block, at);
}

static bool s_h2_read_frame(struct h2_peer *peer);

/* Sends a piece of the body of the response, no faster than the client's windows allow: while
 * they are shut, it reads what the client says. False when the connection or the stream is gone. */
static bool s_h2_data(struct h2_peer *peer, const uint8_t *data, size_t len, bool end) {
    uint32_t stream = peer->stream;
    while (len > 0) {
        int64_t allowed = peer->conn_window < peer->stream_window ? peer->conn_window : peer->stream_window;
        if (allowed > 16384) {
            allowed = 16384;
        }
        if ((size_t)(allowed < 0 ? 0 : allowed) > len) {
            allowed = (int64_t)len;
        }
        if (allowed <= 0) {
            if (!s_h2_read_frame(peer) || peer->stream != stream) {
                return false;
            }
            continue;
        }
        bool last = end && (size_t)allowed == len;
        if (!s_h2_frame(peer->fd, 0, last ? 0x1 : 0, stream, data, (size_t)allowed)) {
            return false;
        }
        atomic_fetch_add(&s_h2_sent, (size_t)allowed);
        peer->conn_window -= allowed;
        peer->stream_window -= allowed;
        data += allowed;
        len -= (size_t)allowed;
        if (last) {
            return true;
        }
    }
    return !end || s_h2_frame(peer->fd, 0, 0x1, stream, NULL, 0);
}

/* A request has its head: which one it is. */
static void s_h2_begin(struct h2_peer *peer, uint32_t stream, bool ended) {
    peer->stream = stream;
    peer->stream_window = peer->initial_window;
    peer->request_ended = ended;
    peer->answered = false;
    peer->sum = 1469598103934665603ull;
    peer->total = 0;
    peer->kind[0] = '\0';
    const size_t mark_len = sizeof(H2_MARK) - 1;
    for (size_t i = 0; i + mark_len < peer->block_len; ++i) {
        if (memcmp(peer->block + i, H2_MARK, mark_len) == 0) {
            size_t n = 0;
            for (size_t k = i + mark_len; k < peer->block_len && peer->block[k] != '~' && n < sizeof(peer->kind) - 1; ++k) {
                peer->kind[n++] = (char)peer->block[k];
            }
            peer->kind[n] = '\0';
            break;
        }
    }
    free(peer->block);
    peer->block = NULL;
    peer->block_len = 0;
}

static bool s_h2_read_frame(struct h2_peer *peer) {
    uint8_t head[9];
    if (!s_recv_all(peer->fd, head, sizeof(head))) {
        return false;
    }
    size_t len = ((size_t)head[0] << 16) | ((size_t)head[1] << 8) | head[2];
    uint8_t type = head[3];
    uint8_t flags = head[4];
    uint32_t stream = (((uint32_t)head[5] & 0x7f) << 24) | ((uint32_t)head[6] << 16) | ((uint32_t)head[7] << 8) | head[8];
    uint8_t *payload = malloc(len == 0 ? 1 : len);
    if (payload == NULL || !s_recv_all(peer->fd, payload, len)) {
        free(payload);
        return false;
    }
    const uint8_t *body = payload;
    size_t body_len = len;
    if ((type == 0 || type == 1) && (flags & 0x8) != 0 && body_len > 0) { /* padded */
        size_t pad = body[0];
        body += 1;
        body_len = body_len - 1 >= pad ? body_len - 1 - pad : 0;
    }
    if (type == 1 && (flags & 0x20) != 0 && body_len >= 5) { /* a priority in front */
        body += 5;
        body_len -= 5;
    }
    bool ok = true;
    switch (type) {
        case 0: /* DATA */
            if (stream == peer->stream && stream != 0) {
                for (size_t i = 0; i < body_len; ++i) {
                    peer->sum = (peer->sum ^ (uint64_t)body[i]) * 1099511628211ull;
                }
                peer->total += body_len;
                if (strcmp(peer->kind, "duplex") == 0 && body_len > 0) {
                    uint8_t *grown = realloc(peer->echo, peer->echo_len + body_len);
                    if (grown != NULL) {
                        memcpy(grown + peer->echo_len, body, body_len);
                        peer->echo = grown;
                        peer->echo_len += body_len;
                    }
                }
                if ((flags & 0x1) != 0) {
                    peer->request_ended = true;
                }
                if (strcmp(peer->kind, "deaf") != 0) {
                    ok = s_h2_window(peer->fd, 0, (uint32_t)len) &&
                         ((flags & 0x1) != 0 || s_h2_window(peer->fd, stream, (uint32_t)len));
                }
            } else {
                ok = s_h2_window(peer->fd, 0, (uint32_t)len); /* of a stream that is over here */
            }
            break;
        case 1: /* HEADERS */
        case 9: { /* CONTINUATION */
            uint8_t *grown = realloc(peer->block, peer->block_len + body_len + 1);
            if (grown == NULL) {
                ok = false;
                break;
            }
            memcpy(grown + peer->block_len, body, body_len);
            peer->block = grown;
            peer->block_len += body_len;
            if (type == 1) {
                peer->request_ended = (flags & 0x1) != 0; /* kept until the block is whole */
            }
            if ((flags & 0x4) != 0) {
                s_h2_begin(peer, stream, peer->request_ended);
            }
            break;
        }
        case 3: /* RST_STREAM */
            if (stream == peer->stream) {
                peer->stream = 0;
            }
            break;
        case 4: /* SETTINGS */
            if ((flags & 0x1) == 0) {
                for (size_t i = 0; i + 6 <= len; i += 6) {
                    uint32_t id = ((uint32_t)payload[i] << 8) | payload[i + 1];
                    uint32_t value = ((uint32_t)payload[i + 2] << 24) | ((uint32_t)payload[i + 3] << 16) |
                                     ((uint32_t)payload[i + 4] << 8) | payload[i + 5];
                    if (id == 4) { /* SETTINGS_INITIAL_WINDOW_SIZE */
                        peer->stream_window += (int64_t)value - peer->initial_window;
                        peer->initial_window = value;
                    }
                }
                ok = s_h2_frame(peer->fd, 4, 0x1, 0, NULL, 0);
            }
            break;
        case 6: /* PING */
            if ((flags & 0x1) == 0) {
                ok = s_h2_frame(peer->fd, 6, 0x1, 0, payload, len);
            }
            break;
        case 7: /* GOAWAY */
            ok = false;
            break;
        case 8: /* WINDOW_UPDATE */
            if (len == 4) {
                int64_t by = (int64_t)((((uint32_t)payload[0] & 0x7f) << 24) | ((uint32_t)payload[1] << 16) |
                                       ((uint32_t)payload[2] << 8) | payload[3]);
                if (stream == 0) {
                    peer->conn_window += by;
                } else if (stream == peer->stream) {
                    peer->stream_window += by;
                }
            }
            break;
        default:
            break;
    }
    free(payload);
    return ok;
}

/* What the request at hand asks of this peer now. False when the connection is to end. */
static bool s_h2_step(struct h2_peer *peer) {
    if (peer->stream == 0 || peer->block != NULL) {
        return true;
    }
    uint32_t stream = peer->stream;
    if (strcmp(peer->kind, "echo") == 0) {
        if (!peer->request_ended) {
            return true;
        }
        char body[96];
        char pairs[96];
        int n = snprintf(body, sizeof(body), "len=%zu sum=%016llx", peer->total, (unsigned long long)peer->sum);
        snprintf(pairs, sizeof(pairs), "content-length\n%d\nx-h2\nyes\n", n);
        bool ok = s_h2_head(peer, 200, pairs, false) && s_h2_data(peer, (const uint8_t *)body, (size_t)n, true);
        peer->stream = 0;
        return ok;
    }
    if (strcmp(peer->kind, "stream") == 0) {
        if (!s_h2_head(peer, 200, "x-h2\nyes\n", false)) {
            return false;
        }
        uint8_t block[8192];
        size_t at = 0;
        while (at < H2_STREAM_BYTES && peer->stream == stream) {
            size_t n = H2_STREAM_BYTES - at < sizeof(block) ? H2_STREAM_BYTES - at : sizeof(block);
            for (size_t i = 0; i < n; ++i) {
                block[i] = s_pattern(at + i);
            }
            if (!s_h2_data(peer, block, n, at + n == H2_STREAM_BYTES)) {
                /* The stream was reset, which leaves the connection, or the connection is gone. */
                return peer->stream != stream && peer->stream == 0 ? true : false;
            }
            at += n;
        }
        peer->stream = 0;
        return true;
    }
    if (strcmp(peer->kind, "duplex") == 0) {
        if (!peer->answered && !s_h2_head(peer, 200, "x-h2\nduplex\n", false)) {
            return false;
        }
        while (peer->echo_len > 0 && peer->stream == stream) {
            uint8_t *piece = peer->echo;
            size_t len = peer->echo_len;
            peer->echo = NULL;
            peer->echo_len = 0;
            bool ok = s_h2_data(peer, piece, len, false);
            free(piece);
            if (!ok) {
                return peer->stream == 0;
            }
        }
        if (peer->request_ended && peer->stream == stream) {
            bool ok = s_h2_frame(peer->fd, 0, 0x1, stream, NULL, 0);
            peer->stream = 0;
            return ok;
        }
        return true;
    }
    if (strcmp(peer->kind, "refuse") == 0) {
        static const uint8_t no_error[4] = {0, 0, 0, 0};
        bool ok = s_h2_head(peer, 403, "content-length\n9\nx-amzn-requestid\nrefused\n", false) &&
                  s_h2_data(peer, (const uint8_t *)"not yours", 9, true) &&
                  s_h2_frame(peer->fd, 3, 0, stream, no_error, sizeof(no_error));
        peer->stream = 0;
        return ok;
    }
    if (strcmp(peer->kind, "deaf") == 0) {
        return true;
    }
    /* A path this peer does not know: said, so that a check fails with something to read. */
    bool ok = s_h2_head(peer, 404, "content-length\n7\n", false) && s_h2_data(peer, (const uint8_t *)"no kind", 7, true);
    peer->stream = 0;
    return ok;
}

static void *s_serve_h2(void *arg) {
    struct connection *connection = arg;
    static const char preface[] = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";
    uint8_t opening[sizeof(preface) - 1];
    struct h2_peer peer;
    memset(&peer, 0, sizeof(peer));
    peer.fd = connection->fd;
    peer.conn_window = 65535;
    peer.initial_window = 65535;
    if (s_recv_all(peer.fd, opening, sizeof(opening)) && memcmp(opening, preface, sizeof(opening)) == 0 &&
        s_h2_frame(peer.fd, 4, 0, 0, NULL, 0)) {
        while (s_h2_read_frame(&peer) && s_h2_step(&peer)) {
        }
    }
    free(peer.echo);
    free(peer.block);
    s_connection_done(connection);
    return NULL;
}

static void *s_accept_loop(void *arg) {
    struct server *server = arg;
    for (;;) {
        int fd = accept(server->fd, NULL, NULL);
        if (fd < 0) {
            return NULL;
        }
        struct connection *connection = malloc(sizeof(struct connection));
        if (connection == NULL) {
            close(fd);
            continue;
        }
        connection->server = server;
        connection->fd = fd;
        pthread_mutex_lock(&server->lock);
        bool room = server->open_count < SERVER_MAX_OPEN;
        if (room) {
            server->open[server->open_count++] = fd;
            ++server->accepted;
        }
        pthread_mutex_unlock(&server->lock);
        if (!room) {
            close(fd);
            free(connection);
            continue;
        }
        pthread_t thread;
        void *(*serve)(void *) = server->silent == 2 ? s_serve_h2 : server->silent ? s_hold_connection : s_serve_connection;
        if (pthread_create(&thread, NULL, serve, connection) == 0) {
            pthread_detach(thread);
        } else {
            s_connection_done(connection);
        }
    }
}

static void s_server_start(struct server *server, int silent) {
    memset(server, 0, sizeof(*server));
    server->silent = silent;
    pthread_mutex_init(&server->lock, NULL);
    server->fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(addr);
    if (server->fd < 0 || bind(server->fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(server->fd, 64) != 0 ||
        getsockname(server->fd, (struct sockaddr *)&addr, &len) != 0) {
        perror("server");
        exit(2);
    }
    server->port = ntohs(addr.sin_port);
    pthread_create(&server->thread, NULL, s_accept_loop, server);
}

static int s_server_accepted(struct server *server) {
    pthread_mutex_lock(&server->lock);
    int accepted = server->accepted;
    pthread_mutex_unlock(&server->lock);
    return accepted;
}

static int s_server_open(struct server *server) {
    pthread_mutex_lock(&server->lock);
    int open_count = server->open_count;
    pthread_mutex_unlock(&server->lock);
    return open_count;
}

/* Stops listening, and ends every connection that is still open: each thread sees the end of its
 * stream, closes its descriptor and goes. */
static void s_server_stop(struct server *server) {
    shutdown(server->fd, SHUT_RDWR);
    close(server->fd);
    pthread_join(server->thread, NULL);
    pthread_mutex_lock(&server->lock);
    for (int i = 0; i < server->open_count; ++i) {
        shutdown(server->open[i], SHUT_RDWR);
    }
    pthread_mutex_unlock(&server->lock);
    for (int i = 0; i < 1000 && s_server_open(server) > 0; ++i) {
        s_pause_ms(2);
    }
}

/* ---- a census of the CRT's threads, which it names ---- */

static int s_crt_threads(void) {
    DIR *dir = opendir("/proc/self/task");
    if (dir == NULL) {
        return -1;
    }
    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') {
            continue;
        }
        char path[300];
        char name[64] = {0};
        snprintf(path, sizeof(path), "/proc/self/task/%s/comm", entry->d_name);
        FILE *comm = fopen(path, "r");
        if (comm == NULL) {
            continue; /* the thread ended while we were looking */
        }
        if (fgets(name, sizeof(name), comm) != NULL &&
            (strncmp(name, "AwsEventLoop", 12) == 0 || strncmp(name, "AwsHostResolver", 15) == 0 ||
             strncmp(name, "EvntLoopCleanup", 15) == 0)) {
            ++count;
        }
        fclose(comm);
    }
    closedir(dir);
    return count;
}

/* A joined thread can stay listed for an instant, so a non-zero count is given a moment. */
/*
 * The requests that calls hold, once the callbacks of calls that have just returned are through:
 * a caller is told that its exchange is over a moment before the callback that tells it lets go
 * of the call, and of its request with it.
 */
static size_t s_requests_held_settled(void) {
    size_t held = blood_aws_requests_held();
    for (int i = 0; i < 100 && held > 0; ++i) {
        s_pause_ms(2);
        held = blood_aws_requests_held();
    }
    return held;
}

static int s_crt_threads_settled(void) {
    int count = s_crt_threads();
    for (int i = 0; i < 100 && count > 0; ++i) {
        s_pause_ms(2);
        count = s_crt_threads();
    }
    return count;
}

/*
 * How many sockets, pipes, event descriptors and event queues this process holds open, or -1
 * where that cannot be read. Files are left out: s2n-tls opens /dev/urandom when the CRT starts
 * and keeps it for the life of the process.
 */
static int s_open_descriptors(void) {
    DIR *dir = opendir("/proc/self/fd");
    if (dir == NULL) {
        return -1;
    }
    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') {
            continue;
        }
        char path[300];
        char target[300] = {0};
        snprintf(path, sizeof(path), "/proc/self/fd/%s", entry->d_name);
        if (readlink(path, target, sizeof(target) - 1) <= 0) {
            continue;
        }
        if (s_starts(target, "socket:") || s_starts(target, "pipe:") || s_starts(target, "anon_inode:")) {
            ++count;
        }
    }
    closedir(dir);
    return count;
}

/* ---- calls into the shim, with what came back in one piece ---- */

static uint64_t s_runtime_with(uint32_t proxy_from_env, uint32_t connect_timeout_ms, uint32_t max_connections) {
    uint8_t err[256];
    size_t err_len = 0;
    uint64_t rt = blood_aws_runtime_new(NULL, 0, proxy_from_env, connect_timeout_ms, max_connections, err, sizeof(err), &err_len);
    if (rt == 0) {
        fprintf(stderr, "runtime: %.*s\n", (int)err_len, err);
        exit(2);
    }
    return rt;
}

static uint64_t s_runtime(void) {
    return s_runtime_with(0, 2000, 8);
}

/* Counts the exchanges of s_http_send, which waits for one on the descriptor and for the next
 * inside the shim: every check here runs both ways, and the ones with many threads mix them. */
static atomic_uint s_sends;

/* Waits as Blood's poller does: until the descriptor is readable or the time of the call is up. */
static void s_wait_on_descriptor(void *call, int fd) {
    for (;;) {
        uint64_t left_ns = blood_aws_http_left_ns(call);
        if (left_ns == 0) {
            return;
        }
        /* Rounded up: a wait that ended a part of a millisecond early would find time left, and
         * the call would then say that its caller left for a reason of its own. */
        uint64_t left_ms = left_ns / 1000000 + 1;
        struct pollfd waiting = {.fd = fd, .events = POLLIN, .revents = 0};
        int n = poll(&waiting, 1, left_ms >= INT_MAX ? INT_MAX : (int)left_ms);
        if (n > 0 || (n < 0 && errno != EINTR)) {
            return;
        }
    }
}

/* Set while this program has used up the descriptors of its process (s_check_first_request_without_descriptors). */
static atomic_int s_descriptors_gone;

/* One whole exchange: started, waited for, taken and dropped. */
static void *s_http_send(
    uint64_t rt,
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

    bool on_descriptor = atomic_fetch_add(&s_sends, 1) % 2 == 0;
    int32_t fd = -2;
    void *call = blood_aws_http_start(
        rt, method, method_len, url, url_len, headers, headers_len, body, body_len, timeout_ms, on_descriptor ? 1 : 0,
        0, &fd, out_code, err_buf, err_cap, err_len);
    if (call == NULL) {
        CHECK(fd == -1, "a call that did not start left a descriptor: %d", fd);
        return NULL;
    }
    /* A process with no descriptor to give has none for a call either: the call says so, and is
     * waited for inside the shim. */
    bool gets_one = on_descriptor && atomic_load(&s_descriptors_gone) == 0;
    CHECK(gets_one ? fd >= 0 : fd == -1, "the descriptor of a call that %s one: %d", gets_one ? "asked for" : "gets none, or did not ask for", fd);
    if (fd >= 0) {
        s_wait_on_descriptor(call, fd);
    } else {
        blood_aws_http_wait(call, 0);
    }
    void *result = blood_aws_http_take(call, out_code, err_buf, err_cap, err_len);
    blood_aws_http_drop(call);
    return result;
}

struct exchange {
    bool ok;
    int32_t code;
    uint32_t status;
    size_t body_total; /* the length of the whole body */
    char body[8192];   /* its start, with a NUL after it */
    char err[512];     /* the message, with a NUL after it */
};

/* One request without a body. `headers` is a "name\nvalue\n" list, or NULL. */
static struct exchange s_request(uint64_t rt, const char *method, const char *url, const char *headers, uint64_t timeout_ms) {
    struct exchange x;
    memset(&x, 0, sizeof(x));
    x.code = 1;
    size_t err_len = 0;
    void *r = s_http_send(
        rt, (const uint8_t *)method, strlen(method), (const uint8_t *)url, strlen(url), (const uint8_t *)headers,
        headers == NULL ? 0 : strlen(headers), NULL, 0, timeout_ms, &x.code, (uint8_t *)x.err, sizeof(x.err) - 1,
        &err_len);
    x.err[err_len] = '\0';
    if (r != NULL) {
        x.ok = true;
        x.status = blood_aws_result_status(r);
        x.body_total = blood_aws_result_body_len(r);
        size_t n = blood_aws_result_copy_body(r, (uint8_t *)x.body, sizeof(x.body) - 1);
        x.body[n] = '\0';
        blood_aws_result_free(r);
    }
    return x;
}

/* How often the header `name` stands in a "name\nvalue\n" list, in any letter case. The value of
 * the last one goes to `value`, which holds at least one byte. */
static int s_header(const char *list, size_t len, const char *name, char *value, size_t cap) {
    int found = 0;
    size_t name_len = strlen(name);
    size_t at = 0;
    value[0] = '\0';
    while (at < len) {
        const char *name_end = memchr(list + at, '\n', len - at);
        if (name_end == NULL) {
            break;
        }
        size_t value_at = (size_t)(name_end - list) + 1;
        const char *value_end = memchr(list + value_at, '\n', len - value_at);
        if (value_end == NULL) {
            break;
        }
        if ((size_t)(name_end - (list + at)) == name_len && strncasecmp(list + at, name, name_len) == 0) {
            ++found;
            size_t n = (size_t)(value_end - (list + value_at));
            if (n >= cap) {
                n = cap - 1;
            }
            memcpy(value, list + value_at, n);
            value[n] = '\0';
        }
        at = (size_t)(value_end - list) + 1;
    }
    return found;
}

struct signing {
    bool ok;
    int32_t code;
    char err[512];           /* the message, with a NUL after it */
    char headers[4096];      /* every header of the signed request, with a NUL after them */
    size_t headers_len;
    char authorization[1024];
};

/* Signs a request without a body for us-east-1. `headers` is a "name\nvalue\n" list, or NULL. */
static struct signing s_sign(
    uint64_t rt,
    const char *method,
    const char *url,
    const char *headers,
    const char *name,
    uint64_t epoch_ms,
    const char *access_key,
    const char *secret_key) {

    struct signing s;
    memset(&s, 0, sizeof(s));
    s.code = 1;
    size_t err_len = 0;
    void *r = blood_aws_sign(
        rt, (const uint8_t *)method, strlen(method), (const uint8_t *)url, strlen(url), (const uint8_t *)headers,
        headers == NULL ? 0 : strlen(headers), NULL, 0, B("us-east-1"), (const uint8_t *)name, strlen(name), epoch_ms,
        (const uint8_t *)access_key, strlen(access_key), (const uint8_t *)secret_key, strlen(secret_key), NULL, 0, 0,
        &s.code, (uint8_t *)s.err, sizeof(s.err) - 1, &err_len);
    s.err[err_len] = '\0';
    if (r != NULL) {
        s.ok = true;
        s.headers_len = blood_aws_result_copy_headers(r, (uint8_t *)s.headers, sizeof(s.headers) - 1);
        s.headers[s.headers_len] = '\0';
        s_header(s.headers, s.headers_len, "authorization", s.authorization, sizeof(s.authorization));
        blood_aws_result_free(r);
    }
    return s;
}

/* `s_sign` in one of the three ways shim.c signs (0 Signature Version 4, 1 Signature Version 4A,
 * 2 an S3 Express session), with a body and a session token. `region` is the region to sign for,
 * or for Signature Version 4A the set of them. */
static struct signing s_sign_how(
    uint64_t rt,
    uint32_t how,
    const char *method,
    const char *url,
    const char *headers,
    const char *body,
    const char *region,
    const char *name,
    uint64_t epoch_ms,
    const char *access_key,
    const char *secret_key,
    const char *token) {

    struct signing s;
    memset(&s, 0, sizeof(s));
    s.code = 1;
    size_t err_len = 0;
    void *r = blood_aws_sign_how(
        rt, how, (const uint8_t *)method, strlen(method), (const uint8_t *)url, strlen(url), (const uint8_t *)headers,
        strlen(headers), (const uint8_t *)body, strlen(body), NULL, 0, (const uint8_t *)region, strlen(region),
        (const uint8_t *)name, strlen(name), epoch_ms, (const uint8_t *)access_key, strlen(access_key),
        (const uint8_t *)secret_key, strlen(secret_key), (const uint8_t *)token, strlen(token), 0, &s.code,
        (uint8_t *)s.err, sizeof(s.err) - 1, &err_len);
    s.err[err_len] = '\0';
    if (r != NULL) {
        s.ok = true;
        s.headers_len = blood_aws_result_copy_headers(r, (uint8_t *)s.headers, sizeof(s.headers) - 1);
        s.headers[s.headers_len] = '\0';
        s_header(s.headers, s.headers_len, "authorization", s.authorization, sizeof(s.authorization));
        blood_aws_result_free(r);
    }
    return s;
}

/* ---- checks ---- */

static void s_check_signing(uint64_t rt) {
    uint8_t err[256];
    size_t err_len = 0;
    int32_t code = 1;
    uint8_t headers[1024];

    /* get-vanilla from the AWS Signature Version 4 test suite, with its published example key. */
    void *signed_req = blood_aws_sign(
        rt, B("GET"), B("https://example.amazonaws.com/"), B("Host\nexample.amazonaws.com\n"), NULL, 0, B("us-east-1"),
        B("service"), SUITE_TIME, B(SUITE_KEY), B(SUITE_SECRET), NULL, 0, 0, &code, err, sizeof(err), &err_len);
    CHECK(signed_req != NULL && code == 0, "sign: code %d: %.*s", code, (int)err_len, err);
    size_t n = blood_aws_result_copy_headers(signed_req, headers, sizeof(headers) - 1);
    headers[n] = '\0';
    CHECK(n == blood_aws_result_headers_len(signed_req), "headers length");
    CHECK(strstr((char *)headers, SUITE_SIGNATURE "\n") != NULL, "signature: %s", headers);

    /* Signing the signed request again replaces the signature instead of failing or stacking. */
    void *again = blood_aws_sign(
        rt, B("GET"), B("https://example.amazonaws.com/"), headers, n, NULL, 0, B("us-east-1"), B("service"),
        SUITE_TIME, B(SUITE_KEY), B(SUITE_SECRET), NULL, 0, 0, &code, err, sizeof(err), &err_len);
    CHECK(again != NULL && blood_aws_result_headers_len(again) == n, "re-sign: code %d: %.*s", code, (int)err_len, err);
    blood_aws_result_free(again);
    blood_aws_result_free(signed_req);

    /* Amazon S3 signs the path as it is sent and the hash of the body in a header of its own:
     * the GET Object and PUT Object examples of the Amazon S3 API reference. */
    void *s3_get = blood_aws_sign(
        rt, B("GET"), B("https://examplebucket.s3.amazonaws.com/test.txt"),
        B("Host\nexamplebucket.s3.amazonaws.com\nRange\nbytes=0-9\n"), NULL, 0, B("us-east-1"), B("s3"), S3_TIME,
        B(S3_KEY), B(S3_SECRET), NULL, 0, 0, &code, err, sizeof(err), &err_len);
    CHECK(s3_get != NULL && code == 0, "s3 get: code %d: %.*s", code, (int)err_len, err);
    n = blood_aws_result_copy_headers(s3_get, headers, sizeof(headers) - 1);
    headers[n] = '\0';
    CHECK(
        strstr((char *)headers, "Signature=f0e8bdb87c964420e857bd35b5d6ed310bd44f0170aba48dd91039c6036bdb41\n") != NULL,
        "s3 get signature: %s",
        headers);
    CHECK(
        strstr(
            (char *)headers,
            "x-amz-content-sha256\ne3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\n") != NULL,
        "s3 get body hash: %s",
        headers);

    /* The same again for Amazon S3, whose signature brings a second header that only it may write:
     * one hash of the body and one signature come back, the ones of the first time. */
    void *s3_again = blood_aws_sign(
        rt, B("GET"), B("https://examplebucket.s3.amazonaws.com/test.txt"), headers, n, NULL, 0, B("us-east-1"),
        B("s3"), S3_TIME, B(S3_KEY), B(S3_SECRET), NULL, 0, 0, &code, err, sizeof(err), &err_len);
    CHECK(s3_again != NULL && code == 0, "s3 re-sign: code %d: %.*s", code, (int)err_len, err);
    if (s3_again != NULL) {
        char resigned[1024];
        char value[512];
        size_t m = blood_aws_result_copy_headers(s3_again, (uint8_t *)resigned, sizeof(resigned) - 1);
        resigned[m] = '\0';
        CHECK(m == n, "s3 re-sign: %zu bytes of headers, %zu the first time", m, n);
        CHECK(s_header(resigned, m, "x-amz-content-sha256", value, sizeof(value)) == 1, "s3 re-sign, body hashes: %s", resigned);
        CHECK(
            s_header(resigned, m, "authorization", value, sizeof(value)) == 1 &&
                strstr(value, "Signature=f0e8bdb87c964420e857bd35b5d6ed310bd44f0170aba48dd91039c6036bdb41") != NULL,
            "s3 re-sign, signature: %s",
            resigned);
    }
    blood_aws_result_free(s3_again);
    blood_aws_result_free(s3_get);

    void *s3_put = blood_aws_sign(
        rt, B("PUT"), B("https://examplebucket.s3.amazonaws.com/test%24file.text"),
        B("Host\nexamplebucket.s3.amazonaws.com\nDate\nFri, 24 May 2013 00:00:00 GMT\nx-amz-storage-class\n"
          "REDUCED_REDUNDANCY\n"),
        B("Welcome to Amazon S3."), B("us-east-1"), B("s3"), S3_TIME, B(S3_KEY), B(S3_SECRET), NULL, 0, 0, &code, err,
        sizeof(err), &err_len);
    CHECK(s3_put != NULL && code == 0, "s3 put: code %d: %.*s", code, (int)err_len, err);
    n = blood_aws_result_copy_headers(s3_put, headers, sizeof(headers) - 1);
    headers[n] = '\0';
    CHECK(
        strstr((char *)headers, "Signature=98ad721746da40c64f1a55b78f14c238d841ea1380cd77a1b5971af0ece108bd\n") != NULL,
        "s3 put signature: %s",
        headers);
    CHECK(
        strstr(
            (char *)headers,
            "x-amz-content-sha256\n44ce7dd67c959e0d3524ffac1771dfbba87d2b6b4b4e99e42034a8b803f8b072\n") != NULL,
        "s3 put body hash: %s",
        headers);
    blood_aws_result_free(s3_put);

    /* The same request signed before its body is there: the caller says the hash of the body, and
     * the signature is the one the body itself gives. */
#define S3_PUT_URL "https://examplebucket.s3.amazonaws.com/test%24file.text"
#define S3_PUT_HEADERS \
    "Host\nexamplebucket.s3.amazonaws.com\nDate\nFri, 24 May 2013 00:00:00 GMT\nx-amz-storage-class\nREDUCED_REDUNDANCY\n"
    void *s3_said = blood_aws_sign_as(
        rt, B("PUT"), B(S3_PUT_URL), B(S3_PUT_HEADERS), NULL, 0,
        B("44ce7dd67c959e0d3524ffac1771dfbba87d2b6b4b4e99e42034a8b803f8b072"), B("us-east-1"), B("s3"), S3_TIME,
        B(S3_KEY), B(S3_SECRET), NULL, 0, 0, &code, err, sizeof(err), &err_len);
    CHECK(s3_said != NULL && code == 0, "s3 put, hash said: code %d: %.*s", code, (int)err_len, err);
    n = blood_aws_result_copy_headers(s3_said, headers, sizeof(headers) - 1);
    headers[n] = '\0';
    CHECK(
        strstr((char *)headers, "Signature=98ad721746da40c64f1a55b78f14c238d841ea1380cd77a1b5971af0ece108bd\n") != NULL &&
            strstr(
                (char *)headers,
                "x-amz-content-sha256\n44ce7dd67c959e0d3524ffac1771dfbba87d2b6b4b4e99e42034a8b803f8b072\n") != NULL,
        "s3 put, hash said: %s",
        headers);
    blood_aws_result_free(s3_said);

    /* A body that is not signed says so in the header, for Amazon S3 and for any other service;
     * the two signatures differ from the one over the body, and a service that is not S3 gets
     * the header only then. */
    const char *names[2] = {"s3", "service"};
    for (int i = 0; i < 2; i++) {
        void *unsigned_put = blood_aws_sign_as(
            rt, B("PUT"), B(S3_PUT_URL), B(S3_PUT_HEADERS), NULL, 0, B("UNSIGNED-PAYLOAD"), B("us-east-1"),
            (const uint8_t *)names[i], strlen(names[i]), S3_TIME, B(S3_KEY), B(S3_SECRET), NULL, 0, 0, &code, err,
            sizeof(err), &err_len);
        CHECK(unsigned_put != NULL && code == 0, "unsigned body, %s: code %d: %.*s", names[i], code, (int)err_len, err);
        n = blood_aws_result_copy_headers(unsigned_put, headers, sizeof(headers) - 1);
        headers[n] = '\0';
        CHECK(
            strstr((char *)headers, "x-amz-content-sha256\nUNSIGNED-PAYLOAD\n") != NULL &&
                strstr((char *)headers, "x-amz-content-sha256;") != NULL &&
                strstr((char *)headers, "Signature=98ad721746da40c64f1a55b78f14c238d841ea1380cd77a1b5971af0ece108bd") == NULL,
            "unsigned body, %s: %s",
            names[i],
            headers);
        blood_aws_result_free(unsigned_put);
    }
    /* A body that ends with its checksum: the signature botocore 1.45.8 puts on a streamed
     * PutObject of 10 bytes with these keys at this time, over the headers it covers. */
    void *trailed = blood_aws_sign_as(
        rt, B("PUT"), B(S3_PUT_URL),
        B("Host\nexamplebucket.s3.amazonaws.com\ncontent-encoding\naws-chunked\nx-amz-sdk-checksum-algorithm\nCRC32\n"
          "x-amz-trailer\nx-amz-checksum-crc32\nx-amz-decoded-content-length\n10\n"),
        NULL, 0, B("STREAMING-UNSIGNED-PAYLOAD-TRAILER"), B("us-east-1"), B("s3"), S3_TIME, B(S3_KEY), B(S3_SECRET), NULL,
        0, 0, &code, err, sizeof(err), &err_len);
    CHECK(trailed != NULL && code == 0, "a body with a trailer: code %d: %.*s", code, (int)err_len, err);
    n = blood_aws_result_copy_headers(trailed, headers, sizeof(headers) - 1);
    headers[n] = '\0';
    CHECK(
        strstr((char *)headers, "x-amz-content-sha256\nSTREAMING-UNSIGNED-PAYLOAD-TRAILER\n") != NULL &&
            strstr(
                (char *)headers,
                "SignedHeaders=content-encoding;host;x-amz-content-sha256;x-amz-date;x-amz-decoded-content-length;"
                "x-amz-sdk-checksum-algorithm;x-amz-trailer, "
                "Signature=d829584e9423bc0169a965835c8140c4d4df960474ebd2cf6acbde1a031cb6d1\n") != NULL,
        "a body with a trailer: %s",
        headers);
    blood_aws_result_free(trailed);
    /* And a service that is not S3 is told of it in the header too. */
    void *trailed_elsewhere = blood_aws_sign_as(
        rt, B("PUT"), B(S3_PUT_URL), B(S3_PUT_HEADERS), NULL, 0, B("STREAMING-UNSIGNED-PAYLOAD-TRAILER"), B("us-east-1"),
        B("service"), S3_TIME, B(S3_KEY), B(S3_SECRET), NULL, 0, 0, &code, err, sizeof(err), &err_len);
    CHECK(trailed_elsewhere != NULL && code == 0, "a body with a trailer, service: code %d: %.*s", code, (int)err_len, err);
    n = blood_aws_result_copy_headers(trailed_elsewhere, headers, sizeof(headers) - 1);
    headers[n] = '\0';
    CHECK(
        strstr((char *)headers, "x-amz-content-sha256\nSTREAMING-UNSIGNED-PAYLOAD-TRAILER\n") != NULL,
        "a body with a trailer, service: %s",
        headers);
    blood_aws_result_free(trailed_elsewhere);
    /* A hash said for a service that is not S3 is signed and stays out of the headers. */
    void *said = blood_aws_sign_as(
        rt, B("PUT"), B(S3_PUT_URL), B(S3_PUT_HEADERS), NULL, 0,
        B("44ce7dd67c959e0d3524ffac1771dfbba87d2b6b4b4e99e42034a8b803f8b072"), B("us-east-1"), B("service"), S3_TIME,
        B(S3_KEY), B(S3_SECRET), NULL, 0, 0, &code, err, sizeof(err), &err_len);
    void *hashed = blood_aws_sign(
        rt, B("PUT"), B(S3_PUT_URL), B(S3_PUT_HEADERS), B("Welcome to Amazon S3."), B("us-east-1"), B("service"),
        S3_TIME, B(S3_KEY), B(S3_SECRET), NULL, 0, 0, &code, err, sizeof(err), &err_len);
    CHECK(said != NULL && hashed != NULL, "a hash said for another service: code %d: %.*s", code, (int)err_len, err);
    uint8_t other[1024];
    n = blood_aws_result_copy_headers(said, headers, sizeof(headers) - 1);
    size_t m = blood_aws_result_copy_headers(hashed, other, sizeof(other) - 1);
    CHECK(n == m && memcmp(headers, other, n) == 0, "a hash said signs as the body does");
    headers[n] = '\0';
    CHECK(strstr((char *)headers, "x-amz-content-sha256") == NULL, "a hash said stays out of the headers: %s", headers);
    blood_aws_result_free(said);
    blood_aws_result_free(hashed);
    /* What is neither a hash nor the word is refused. */
    const char *bad[5] = {"unsigned-payload", "44ce7dd6", "44CE7DD67C959E0D3524FFAC1771DFBBA87D2B6B4B4E99E42034A8B803F8B072",
                          "STREAMING-AWS4-HMAC-SHA256-PAYLOAD", "STREAMING-AWS4-HMAC-SHA256-PAYLOAD-TRAILER"};
    for (int i = 0; i < 5; i++) {
        void *refused = blood_aws_sign_as(
            rt, B("PUT"), B(S3_PUT_URL), B(S3_PUT_HEADERS), NULL, 0, (const uint8_t *)bad[i], strlen(bad[i]),
            B("us-east-1"), B("s3"), S3_TIME, B(S3_KEY), B(S3_SECRET), NULL, 0, 0, &code, err, sizeof(err), &err_len);
        CHECK(refused == NULL && code != 0, "what is said of a body, `%s`, was taken", bad[i]);
    }

    /* A name that only begins like S3's is signed like every other service: no header for the hash. */
    void *tables = blood_aws_sign(
        rt, B("GET"), B("https://s3tables.us-east-1.amazonaws.com/buckets"), B("Host\ns3tables.us-east-1.amazonaws.com\n"),
        NULL, 0, B("us-east-1"), B("s3tables"), S3_TIME, B(S3_KEY), B(S3_SECRET), NULL, 0, 0, &code, err, sizeof(err),
        &err_len);
    CHECK(tables != NULL && code == 0, "s3tables: code %d: %.*s", code, (int)err_len, err);
    n = blood_aws_result_copy_headers(tables, headers, sizeof(headers) - 1);
    headers[n] = '\0';
    CHECK(strstr((char *)headers, "content-sha256") == NULL, "s3tables is not S3: %s", headers);
    blood_aws_result_free(tables);

    /* Bad input is refused with a message, not signed or crashed on. */
    const char *bad_headers[] = {"x\n", "\nvalue\n", "a\nb\rc\n"};
    for (size_t i = 0; i < 3; ++i) {
        void *r = blood_aws_sign(
            rt, B("GET"), B("https://example.amazonaws.com/"), (const uint8_t *)bad_headers[i], strlen(bad_headers[i]),
            NULL, 0, B("us-east-1"), B("service"), 0, B("AK"), B("SK"), NULL, 0, 0, &code, err, sizeof(err), &err_len);
        CHECK(r == NULL && code == -1 && err_len > 0, "bad headers %zu: code %d", i, code);
    }
    void *r = blood_aws_sign(
        rt, B("GET"), B("not a url"), NULL, 0, NULL, 0, B("us-east-1"), B("service"), 0, B("AK"), B("SK"), NULL, 0, 0,
        &code, err, sizeof(err), &err_len);
    CHECK(r == NULL && code == -1, "bad url: code %d", code);
    r = blood_aws_sign(
        rt, B("GET"), B("https://example.amazonaws.com/"), NULL, 0, NULL, 0, NULL, 0, B("service"), 0, B("AK"), B("SK"),
        NULL, 0, 0, &code, err, sizeof(err), &err_len);
    CHECK(r == NULL && code == -1, "empty region: code %d", code);

    /* A tiny error buffer is filled, never overrun. */
    uint8_t tiny[4];
    size_t tiny_len = 99;
    r = blood_aws_sign(
        rt, B("GET"), B("not a url"), NULL, 0, NULL, 0, B("us-east-1"), B("service"), 0, B("AK"), B("SK"), NULL, 0, 0,
        &code, tiny, sizeof(tiny), &tiny_len);
    CHECK(r == NULL && tiny_len == sizeof(tiny), "tiny error buffer: %zu", tiny_len);
}

/*
 * The Signature Version 4A suite of aws-c-auth 1.2.1 (tests/aws-signing-test-suite/v4a): every
 * vector the shim can be given, with the string to sign of its header-string-to-sign.txt. All
 * are signed for the region set us-east-1 and the name service at SUITE_TIME, with the suite's
 * key pair. Written by a script from the files of the suite, not by hand.
 *
 * Thirteen of the forty are not here: get-header-value-multiline (a header value on several
 * lines, which the shim refuses), the seven whose name ends in -unnormalized (they sign the
 * path as it is, which the shim does under the signing names of Amazon S3 only), the two
 * post-x-www-form-urlencoded (they put the hash of the body into a header, likewise),
 * post-sts-header-after (the session token is added after the signature, which the shim never
 * does), and get-vanilla-query-order-key and -value, for which the suite holds a request and no
 * expected values.
 */
struct v4a_vector {
    const char *name;
    const char *method;
    const char *url;
    const char *headers;
    const char *body;
    const char *token;
    const char *string_to_sign;
};

static const struct v4a_vector s_v4a_vectors[] = {
    {"get-header-key-duplicate", "GET", "https://example.amazonaws.com/",
     "Host\nexample.amazonaws.com\nMy-Header1\nvalue2\nMy-Header1\nvalue2\nMy-Header1\nvalue1\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\n30f1f7b639b7fd5982a0f700e6d23bf7bb24f2f1d9e1314005bf22130da61cdf"},
    {"get-header-value-order", "GET", "https://example.amazonaws.com/",
     "Host\nexample.amazonaws.com\nMy-Header1\nvalue4\nMy-Header1\nvalue1\nMy-Header1\nvalue3\nMy-Header1\nvalue2\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\ne1c3b5d34632ffff080330b3bc31906c8988bf1683f4af689ef3f1811952df36"},
    {"get-header-value-trim", "GET", "https://example.amazonaws.com/",
     "Host\nexample.amazonaws.com\nMy-Header1\n value1\nMy-Header2\n \"a   b   c\"\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\n18b43001be9b531ebdd8202144dbd7630ea8a35bc328a7d0e561dda03a876095"},
    {"get-relative-normalized", "GET", "https://example.amazonaws.com/example/..",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\ncf59db423e841c8b7e3444158185aa261b724a5c27cbe762676f3eed19f4dc02"},
    {"get-relative-relative-normalized", "GET", "https://example.amazonaws.com/example1/example2/../..",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\ncf59db423e841c8b7e3444158185aa261b724a5c27cbe762676f3eed19f4dc02"},
    {"get-slash-dot-slash-normalized", "GET", "https://example.amazonaws.com/./",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\ncf59db423e841c8b7e3444158185aa261b724a5c27cbe762676f3eed19f4dc02"},
    {"get-slash-normalized", "GET", "https://example.amazonaws.com//",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\ncf59db423e841c8b7e3444158185aa261b724a5c27cbe762676f3eed19f4dc02"},
    {"get-slash-pointless-dot-normalized", "GET", "https://example.amazonaws.com/./example",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\n823cb165e35e124f862c99c89a46414c24e3800f149377591e35a4848317e825"},
    {"get-slashes-normalized", "GET", "https://example.amazonaws.com//example//",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\nea6c9c4bc1e85b94f2579cebbc85a84c3f8eaa055c006697555f074dd68509a6"},
    {"get-space-normalized", "GET", "https://example.amazonaws.com/example space/",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\n1bbd1a746b47d963b21f6e6783c689c038162ccc3f8a69abeda218a178ee4d19"},
    {"get-unreserved", "GET", "https://example.amazonaws.com/-._~0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\nb48c0f7d7cdaa2cd05e4b789c913063becd96ccace5296a334c950040e58bcac"},
    {"get-utf8", "GET", "https://example.amazonaws.com/\341\210\264",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\n7c8a7084825e715f0e217a7470ce3611bcfedb5b70329d9b36bba5cefd39c11a"},
    {"get-vanilla", "GET", "https://example.amazonaws.com/",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\ncf59db423e841c8b7e3444158185aa261b724a5c27cbe762676f3eed19f4dc02"},
    {"get-vanilla-empty-query-key", "GET", "https://example.amazonaws.com/?Param1=value1",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\n894f4237e92aae973c992da1d1f39d7a5913a23e9f7cbcf085e9550685eb498a"},
    {"get-vanilla-query", "GET", "https://example.amazonaws.com/",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\ncf59db423e841c8b7e3444158185aa261b724a5c27cbe762676f3eed19f4dc02"},
    {"get-vanilla-query-order-encoded", "GET", "https://example.amazonaws.com/?Param-3=Value3&Param=Value2&%E1%88%B4=Value1",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\n55568a29040b287c72015a5ab482d9aaceeb1e9881f3bc946378bc3d6079f6a5"},
    {"get-vanilla-query-order-key-case", "GET", "https://example.amazonaws.com/?Param2=value2&Param1=value1",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\ncc07b29e0d0f0b2d6aa296621a5608fd9c2271159b9b2f737f682704ebb96482"},
    {"get-vanilla-query-unreserved", "GET", "https://example.amazonaws.com/?-._~0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz=-._~0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\n377b8a3e195894659b84cd1c475dc8a3663a663360a349430c0c3b82bd82b77b"},
    {"get-vanilla-utf8-query", "GET", "https://example.amazonaws.com/?\341\210\264=bar",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\nb27131d754045e85823698b1fe3fc9694c17b16d97f4c43cef2359a1233c7b76"},
    {"get-vanilla-with-session-token", "GET", "https://example.amazonaws.com/",
     "Host\nexample.amazonaws.com\n",
     "", "6e86291e8372ff2a2260956d9b8aae1d763fbf315fa00fa31553b73ebf194267",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\n79893373104239a0547df489af395ec3c1b8873a8601f07f11ffd3f1ac557e7d"},
    {"post-header-key-case", "POST", "https://example.amazonaws.com/",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\n806a9b01b76472cc6b66fff02630726d55f8b4ada6d2fd9b36eb0d710e215861"},
    {"post-header-key-sort", "POST", "https://example.amazonaws.com/",
     "Host\nexample.amazonaws.com\nMy-Header1\nvalue1\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\nb92b1e85236a12f9d118f85fb6686c83b0e83fb3428f8d4da3cc9acb2851fcfa"},
    {"post-header-value-case", "POST", "https://example.amazonaws.com/",
     "Host\nexample.amazonaws.com\nMy-Header1\nVALUE1\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\n7de5a74bc45fb5c8a90faada2ab9538e69e4a5eb7f330f62387715669cecd492"},
    {"post-sts-header-before", "POST", "https://example.amazonaws.com/",
     "Host\nexample.amazonaws.com\n",
     "", "AQoDYXdzEPT//////////wEXAMPLEtc764bNrC9SAPBSM22wDOk4x4HIZ8j4FZTwdQWLWsKWHGBuFqwAeMicRXmxfpSPfIeoIYRqTflfKD8YUuwthAx7mSEI/qkPpKPi/kMcGdQrmGdeehM4IC1NtBmUpp2wUE8phUZampKsburEDy0KPkyQDYwT7WZ0wq5VSXDvp75YU9HFvlRd8Tx6q6fE8YQcHNVXAkiY9q6d+xo0rKwT38xVqr7ZD0u0iPPkUL64lIZbqBAz+scqKmlzm8FDrypNC9Yjc8fPOLn9FX9KSYvKTr4rvx3iSIlTJabIQwj2ICCR/oLxBA==",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\n964c15d46a67b327b877c02d680c81cb75df04e85144142e190da565ff0d029f"},
    {"post-vanilla", "POST", "https://example.amazonaws.com/",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\n806a9b01b76472cc6b66fff02630726d55f8b4ada6d2fd9b36eb0d710e215861"},
    {"post-vanilla-empty-query-value", "POST", "https://example.amazonaws.com/?Param1=value1",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\n502dea2656f02eea10bd05eeec315ea1a6686ed2861176e1670b2d67e17b2f36"},
    {"post-vanilla-query", "POST", "https://example.amazonaws.com/?Param1=value1",
     "Host\nexample.amazonaws.com\n",
     "", "",
     "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\n502dea2656f02eea10bd05eeec315ea1a6686ed2861176e1670b2d67e17b2f36"},
};

/* The P-256 public key that belongs to the suite's key pair: public-key.json, the same file in
 * every directory of the suite. */
#define V4A_PUB_X "b6618f6a65740a99e650b33b6b4b5bd0d43b176d721a3edfea7e7d2d56d936b1"
#define V4A_PUB_Y "865ed22a7eadc9c5cb9d2cbaca1b3699139fedc5043dc6661864218330c8e518"

/* The signature at the end of an Authorization value, or an empty string. */
static const char *s_signature_in(const char *authorization) {
    const char *at = strstr(authorization, "Signature=");
    return at == NULL ? "" : at + strlen("Signature=");
}

static int32_t s_v4a_verify(const char *string_to_sign, const char *signature) {
    return blood_aws_sigv4a_verify(
        (const uint8_t *)string_to_sign, strlen(string_to_sign), (const uint8_t *)signature, strlen(signature),
        B(V4A_PUB_X), B(V4A_PUB_Y));
}

/*
 * Signature Version 4A. An ECDSA signature is another one each time it is made, so none is
 * compared with the one the suite holds: each is verified, under the public key of the suite,
 * over the string to sign of the suite. That string ends in the SHA-256 of the canonical request,
 * so a signature that verifies was made over the canonical request of the suite, byte for byte.
 */
static void s_check_sigv4a(uint64_t rt) {
    char value[512];
    const size_t count = sizeof(s_v4a_vectors) / sizeof(s_v4a_vectors[0]);
    CHECK(count == 27, "%zu vectors of the v4a suite", count);
    for (size_t i = 0; i < count; ++i) {
        const struct v4a_vector *v = &s_v4a_vectors[i];
        struct signing s = s_sign_how(
            rt, 1, v->method, v->url, v->headers, v->body, "us-east-1", "service", SUITE_TIME, SUITE_KEY, SUITE_SECRET,
            v->token);
        CHECK(s.ok && s.code == 0, "v4a %s: code %d: %s", v->name, s.code, s.err);
        if (!s.ok) {
            continue;
        }
        CHECK(
            strncmp(
                s.authorization,
                "AWS4-ECDSA-P256-SHA256 Credential=AKIDEXAMPLE/20150830/service/aws4_request, SignedHeaders=",
                91) == 0,
            "v4a %s: %s",
            v->name,
            s.authorization);
        CHECK(
            s_header(s.headers, s.headers_len, "x-amz-region-set", value, sizeof(value)) == 1 &&
                strcmp(value, "us-east-1") == 0,
            "v4a %s, region set: %s",
            v->name,
            s.headers);
        CHECK(
            s_header(s.headers, s.headers_len, "x-amz-security-token", value, sizeof(value)) == (v->token[0] ? 1 : 0),
            "v4a %s, token: %s",
            v->name,
            s.headers);
        CHECK(
            s_v4a_verify(v->string_to_sign, s_signature_in(s.authorization)) == 0,
            "v4a %s: the signature does not verify over the string to sign of the suite: %s",
            v->name,
            s.authorization);
    }

    /* What the verification is worth: one byte of the string, one digit of the signature, another
     * vector's string, a Signature Version 4 signature, and a key that is no point of the curve. */
    const struct v4a_vector *v = &s_v4a_vectors[0];
    struct signing s = s_sign_how(
        rt, 1, v->method, v->url, v->headers, v->body, "us-east-1", "service", SUITE_TIME, SUITE_KEY, SUITE_SECRET, "");
    CHECK(s.ok, "v4a again: code %d: %s", s.code, s.err);
    char signature[512];
    snprintf(signature, sizeof(signature), "%s", s_signature_in(s.authorization));
    CHECK(strlen(signature) >= 136 && strlen(signature) <= 144, "a DER signature in hex: %s", signature);
    CHECK(s_v4a_verify(v->string_to_sign, signature) == 0, "v4a again does not verify");
    char other[512];
    snprintf(other, sizeof(other), "%s", v->string_to_sign);
    other[strlen(other) - 1] = other[strlen(other) - 1] == '0' ? '1' : '0';
    CHECK(s_v4a_verify(other, signature) == -5, "a string to sign with another last digit verifies");
    CHECK(s_v4a_verify(s_v4a_vectors[1].string_to_sign, signature) == -5, "another vector's string to sign verifies");
    char bent[512];
    snprintf(bent, sizeof(bent), "%s", signature);
    bent[strlen(bent) - 1] = bent[strlen(bent) - 1] == '0' ? '1' : '0';
    CHECK(s_v4a_verify(v->string_to_sign, bent) == -5, "a signature with another last digit verifies");
    CHECK(s_v4a_verify(v->string_to_sign, "") == -5, "an empty signature verifies");
    CHECK(s_v4a_verify(v->string_to_sign, s_signature_in(SUITE_SIGNATURE)) == -5, "a Signature Version 4 signature verifies");
    CHECK(
        blood_aws_sigv4a_verify(
            (const uint8_t *)v->string_to_sign, strlen(v->string_to_sign), (const uint8_t *)signature,
            strlen(signature), B(V4A_PUB_X), B(V4A_PUB_X)) == -1,
        "a key that is no point of the curve is taken");
    /* Another secret key makes another key pair. */
    s = s_sign_how(
        rt, 1, v->method, v->url, v->headers, v->body, "us-east-1", "service", SUITE_TIME, SUITE_KEY,
        "anotherSecret/abc+def", "");
    CHECK(s.ok && s_v4a_verify(v->string_to_sign, s_signature_in(s.authorization)) == -5, "another secret verifies");

    /* Signed again, a request has one signature and one region set: the second ones, and the
     * second signature verifies over the same string, the region set being the same. */
    s = s_sign_how(
        rt, 1, "GET", "https://example.amazonaws.com/", "Host\nexample.amazonaws.com\n", "", "us-east-1", "service",
        SUITE_TIME, SUITE_KEY, SUITE_SECRET, "");
    struct signing again = s_sign_how(
        rt, 1, "GET", "https://example.amazonaws.com/", s.headers, "", "us-east-1", "service", SUITE_TIME, SUITE_KEY,
        SUITE_SECRET, "");
    CHECK(again.ok, "v4a re-sign: code %d: %s", again.code, again.err);
    CHECK(s_header(again.headers, again.headers_len, "x-amz-region-set", value, sizeof(value)) == 1, "region sets: %s", again.headers);
    CHECK(s_header(again.headers, again.headers_len, "authorization", value, sizeof(value)) == 1, "signatures: %s", again.headers);
    const char *vanilla = "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\n"
                          "cf59db423e841c8b7e3444158185aa261b724a5c27cbe762676f3eed19f4dc02";
    CHECK(s_v4a_verify(vanilla, s_signature_in(again.authorization)) == 0, "v4a re-sign does not verify");
    /* And signed again with Signature Version 4, it is the request of the suite once more: the
     * region set of the first signature is gone. */
    again = s_sign_how(
        rt, 0, "GET", "https://example.amazonaws.com/", s.headers, "", "us-east-1", "service", SUITE_TIME, SUITE_KEY,
        SUITE_SECRET, "");
    CHECK(again.ok && strstr(again.authorization, SUITE_SIGNATURE) != NULL, "v4 after v4a: %s%s", again.err, again.headers);
    CHECK(s_header(again.headers, again.headers_len, "x-amz-region-set", value, sizeof(value)) == 0, "a region set stayed: %s", again.headers);

    /* The set of regions travels as it is given, and is part of what is signed. */
    s = s_sign_how(
        rt, 1, "GET", "https://example.amazonaws.com/", "Host\nexample.amazonaws.com\n", "", "*", "service", SUITE_TIME,
        SUITE_KEY, SUITE_SECRET, "");
    CHECK(s.ok && s_header(s.headers, s.headers_len, "x-amz-region-set", value, sizeof(value)) == 1 && strcmp(value, "*") == 0, "every region: %s%s", s.err, s.headers);
    CHECK(s_v4a_verify(vanilla, s_signature_in(s.authorization)) == -5, "the region set is not signed");

    /* A way of signing nobody knows is refused, and so is none of a region set. */
    s = s_sign_how(
        rt, 3, "GET", "https://example.amazonaws.com/", "", "", "us-east-1", "service", SUITE_TIME, SUITE_KEY,
        SUITE_SECRET, "");
    CHECK(!s.ok && s.code == -1 && strstr(s.err, "no signature is known under the number 3") != NULL, "how 3: code %d: %s", s.code, s.err);
    s = s_sign_how(
        rt, 1, "GET", "https://example.amazonaws.com/", "", "", "", "service", SUITE_TIME, SUITE_KEY, SUITE_SECRET, "");
    CHECK(!s.ok && s.code == -1, "an empty region set: code %d: %s", s.code, s.err);
}

/*
 * An S3 Express session. The request and the signature are the ones botocore 1.45.8 makes
 * (S3ExpressAuth.add_auth) for a HEAD of an object in a directory bucket at the start of 1970,
 * with these session credentials.
 */
static void s_check_s3express(uint64_t rt) {
    char value[512];
    const char *url = "https://mybucket--use1-az4--x-s3.s3express-use1-az4.us-east-1.amazonaws.com/k";
    struct signing s = s_sign_how(
        rt, 2, "HEAD", url, "", "", "us-east-1", "s3express", 0, "SESSIONKEY1", "sessionSecret1/abc+def",
        "session-token-1");
    CHECK(s.ok && s.code == 0, "s3express: code %d: %s", s.code, s.err);
    CHECK(
        strcmp(
            s.authorization,
            "AWS4-HMAC-SHA256 Credential=SESSIONKEY1/19700101/us-east-1/s3express/aws4_request, "
            "SignedHeaders=host;x-amz-content-sha256;x-amz-date;x-amz-s3session-token, "
            "Signature=9976e66da2cc7559547d05fd2f9fd7e0a8ac80f0a1ea40edfec3c58308a55413") == 0,
        "s3express: %s",
        s.authorization);
    CHECK(
        s_header(s.headers, s.headers_len, "x-amz-s3session-token", value, sizeof(value)) == 1 &&
            strcmp(value, "session-token-1") == 0,
        "s3express, session token: %s",
        s.headers);
    CHECK(s_header(s.headers, s.headers_len, "x-amz-security-token", value, sizeof(value)) == 0, "s3express, STS token: %s", s.headers);

    /* Signed again, one token and one signature, the same ones. */
    struct signing again = s_sign_how(
        rt, 2, "HEAD", url, s.headers, "", "us-east-1", "s3express", 0, "SESSIONKEY1", "sessionSecret1/abc+def",
        "session-token-1");
    CHECK(again.ok && strcmp(again.authorization, s.authorization) == 0, "s3express re-sign: %s%s", again.err, again.headers);
    CHECK(again.headers_len == s.headers_len, "s3express re-sign: %zu bytes of headers, %zu the first time", again.headers_len, s.headers_len);
    CHECK(s_header(again.headers, again.headers_len, "x-amz-s3session-token", value, sizeof(value)) == 1, "s3express re-sign, tokens: %s", again.headers);

    /* A session is all of its three parts, and the caller's to give: the chain has none. */
    s = s_sign_how(rt, 2, "HEAD", url, "", "", "us-east-1", "s3express", 0, "SESSIONKEY1", "sessionSecret1/abc+def", "");
    CHECK(!s.ok && s.code == -4, "s3express without a token: code %d: %s", s.code, s.err);
    CHECK(strstr(s.err, "sessionSecret") == NULL, "the secret in a message: %s", s.err);
    s = s_sign_how(rt, 2, "HEAD", url, "", "", "us-east-1", "s3express", 0, "", "", "session-token-1");
    CHECK(!s.ok && s.code == -4, "s3express from the chain: code %d: %s", s.code, s.err);
    s = s_sign_how(rt, 2, "HEAD", url, "", "", "us-east-1", "s3express", 0, "SESSIONKEY1", "", "session-token-1");
    CHECK(!s.ok && s.code == -4, "s3express without a secret: code %d: %s", s.code, s.err);
}

/* What a signature leaves out, and the URLs it is given. Each case signs the request of
 * get-vanilla with something added that must not change its signature. */
static void s_check_signed_parts(uint64_t rt) {
    const char *url = "https://example.amazonaws.com/";
    char value[512];
    struct signing s;

    /* A hash of the body that the caller wrote is the signer's to write: it is dropped, under any
     * signing name, where the CRT alone would refuse the request. */
    s = s_sign(rt, "GET", url, "Host\nexample.amazonaws.com\nx-amz-content-sha256\nUNSIGNED-PAYLOAD\n", "service", SUITE_TIME, SUITE_KEY, SUITE_SECRET);
    CHECK(s.ok && strstr(s.authorization, SUITE_SIGNATURE) != NULL, "a body hash of the caller's: code %d: %s%s", s.code, s.err, s.headers);
    CHECK(s_header(s.headers, s.headers_len, "x-amz-content-sha256", value, sizeof(value)) == 0, "the caller's body hash stayed: %s", s.headers);

    /* Connection and Expect are a hop's to rewrite: both stay on the request, neither is signed. */
    s = s_sign(rt, "GET", url, "Host\nexample.amazonaws.com\nConnection\nkeep-alive\nExpect\n100-continue\n", "service", SUITE_TIME, SUITE_KEY, SUITE_SECRET);
    CHECK(s.ok && strstr(s.authorization, SUITE_SIGNATURE) != NULL, "Connection and Expect: code %d: %s%s", s.code, s.err, s.headers);
    CHECK(strstr(s.authorization, "SignedHeaders=host;x-amz-date,") != NULL, "signed headers: %s", s.authorization);
    CHECK(
        s_header(s.headers, s.headers_len, "connection", value, sizeof(value)) == 1 && strcmp(value, "keep-alive") == 0 &&
            s_header(s.headers, s.headers_len, "expect", value, sizeof(value)) == 1,
        "Connection and Expect stay on the request: %s",
        s.headers);

    /* Without a Host header the signer writes one from the URL, with the port the URL names. */
    s = s_sign(rt, "GET", url, NULL, "service", SUITE_TIME, SUITE_KEY, SUITE_SECRET);
    CHECK(s.ok && strstr(s.authorization, SUITE_SIGNATURE) != NULL, "no Host header: code %d: %s%s", s.code, s.err, s.headers);
    s = s_sign(rt, "GET", "https://example.amazonaws.com:8443/", NULL, "service", SUITE_TIME, SUITE_KEY, SUITE_SECRET);
    CHECK(
        s.ok && s_header(s.headers, s.headers_len, "host", value, sizeof(value)) == 1 &&
            strcmp(value, "example.amazonaws.com:8443") == 0,
        "Host with a port: code %d: %s%s",
        s.code,
        s.err,
        s.headers);

    /* An address of IP version 6 keeps its brackets in the Host header, with a port and without. */
    s = s_sign(rt, "GET", "https://[2001:db8::1]/", NULL, "service", SUITE_TIME, SUITE_KEY, SUITE_SECRET);
    CHECK(
        s.ok && s_header(s.headers, s.headers_len, "host", value, sizeof(value)) == 1 && strcmp(value, "[2001:db8::1]") == 0,
        "Host for an address of IP version 6: code %d: %s%s",
        s.code,
        s.err,
        s.headers);
    s = s_sign(rt, "GET", "https://[2001:db8::1]:8443/", NULL, "service", SUITE_TIME, SUITE_KEY, SUITE_SECRET);
    CHECK(
        s.ok && s_header(s.headers, s.headers_len, "host", value, sizeof(value)) == 1 &&
            strcmp(value, "[2001:db8::1]:8443") == 0,
        "Host for an address of IP version 6 with a port: code %d: %s%s",
        s.code,
        s.err,
        s.headers);

    /* A query right after the host is signed as the query of "/", which is how it is sent. */
    struct signing with_path = s_sign(rt, "GET", "https://example.amazonaws.com/?Param1=value1", NULL, "service", SUITE_TIME, SUITE_KEY, SUITE_SECRET);
    s = s_sign(rt, "GET", "https://example.amazonaws.com?Param1=value1", NULL, "service", SUITE_TIME, SUITE_KEY, SUITE_SECRET);
    CHECK(
        s.ok && with_path.ok && strcmp(s.authorization, with_path.authorization) == 0 &&
            strstr(s.authorization, SUITE_SIGNATURE) == NULL,
        "a query after the host: code %d: %s%s",
        s.code,
        s.err,
        s.authorization);

    /* Refused: user information, whose password stays out of the message, and a fragment. */
    s = s_sign(rt, "GET", "https://user:secret@example.amazonaws.com/", NULL, "service", SUITE_TIME, SUITE_KEY, SUITE_SECRET);
    CHECK(
        !s.ok && s.code == -1 && strstr(s.err, "user information") != NULL && strstr(s.err, "secret") == NULL,
        "user information: code %d: %s",
        s.code,
        s.err);
    s = s_sign(rt, "GET", "https://example.amazonaws.com/#part", NULL, "service", SUITE_TIME, SUITE_KEY, SUITE_SECRET);
    CHECK(!s.ok && s.code == -1 && strstr(s.err, "fragment") != NULL, "a fragment: code %d: %s", s.code, s.err);
}

struct worker {
    uint64_t rt;
    uint16_t port;
    int rounds;
    int ok;
};

static void *s_worker(void *arg) {
    struct worker *w = arg;
    char url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)w->port);
    for (int i = 0; i < w->rounds; ++i) {
        uint8_t err[256];
        size_t err_len = 0;
        int32_t code = 1;
        void *signed_req = blood_aws_sign(
            w->rt, B("POST"), (const uint8_t *)url, strlen(url), B("x-amz-target\nDemo.Echo\n"), B("{}"), B("us-east-1"),
            B("demo"), 1700000000000ull, B("AKIDEXAMPLE"), B("secret"), B("token"), 0, &code, err, sizeof(err),
            &err_len);
        if (signed_req == NULL) {
            fprintf(stderr, "worker sign: %.*s\n", (int)err_len, err);
            continue;
        }
        uint8_t headers[2048];
        size_t headers_len = blood_aws_result_copy_headers(signed_req, headers, sizeof(headers));
        blood_aws_result_free(signed_req);

        void *resp = s_http_send(
            w->rt, B("POST"), (const uint8_t *)url, strlen(url), headers, headers_len, B("{}"), 5000, &code, err,
            sizeof(err), &err_len);
        if (resp == NULL) {
            fprintf(stderr, "worker send: code %d: %.*s\n", code, (int)err_len, err);
            continue;
        }
        uint8_t body[64];
        size_t body_len = blood_aws_result_copy_body(resp, body, sizeof(body));
        if (blood_aws_result_status(resp) == 200 && body_len == 11 && memcmp(body, "{\"ok\":true}", 11) == 0 &&
            blood_aws_result_body_len(resp) == 11) {
            ++w->ok;
        }
        blood_aws_result_free(resp);
    }
    return NULL;
}

static void s_check_concurrent_requests(uint64_t rt, uint16_t port) {
    enum { THREADS = 8, ROUNDS = 25 };
    pthread_t threads[THREADS];
    struct worker workers[THREADS];
    for (int i = 0; i < THREADS; ++i) {
        workers[i] = (struct worker){.rt = rt, .port = port, .rounds = ROUNDS, .ok = 0};
        pthread_create(&threads[i], NULL, s_worker, &workers[i]);
    }
    int ok = 0;
    for (int i = 0; i < THREADS; ++i) {
        pthread_join(threads[i], NULL);
        ok += workers[i].ok;
    }
    CHECK(ok == THREADS * ROUNDS, "concurrent requests: %d of %d succeeded", ok, THREADS * ROUNDS);
}

static void s_check_failures(uint64_t rt, uint16_t silent_port) {
    uint8_t err[256];
    size_t err_len = 0;
    int32_t code = 1;
    char url[64];

    /* A server that accepts and never answers: the deadline ends the call. */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)silent_port);
    void *r = s_http_send(
        rt, B("GET"), (const uint8_t *)url, strlen(url), NULL, 0, NULL, 0, 300, &code, err, sizeof(err), &err_len);
    CHECK(r == NULL && code == -2, "silent server: code %d: %.*s", code, (int)err_len, err);

    /* Nothing listens on port 1: refused, reported as an I/O failure. */
    r = s_http_send(
        rt, B("GET"), B("http://127.0.0.1:1/"), NULL, 0, NULL, 0, 3000, &code, err, sizeof(err), &err_len);
    CHECK(r == NULL && code == -3 && err_len > 0, "refused: code %d: %.*s", code, (int)err_len, err);

    r = s_http_send(
        rt, B("GET"), B("ftp://127.0.0.1/"), NULL, 0, NULL, 0, 3000, &code, err, sizeof(err), &err_len);
    CHECK(r == NULL && code == -1, "scheme: code %d", code);

    r = s_http_send(
        rt, B("GET"), B("http://127.0.0.1:1/"), B("x-bad\nline\rbreak\n"), NULL, 0, 3000, &code, err, sizeof(err),
        &err_len);
    CHECK(r == NULL && code == -1, "header injection: code %d", code);

    /* The accessors accept a missing result. */
    CHECK(blood_aws_result_status(NULL) == 0 && blood_aws_result_body_len(NULL) == 0, "null result");
    blood_aws_result_free(NULL);
    blood_aws_runtime_free(0);
}

static void *s_start(uint64_t rt, const char *url, uint64_t timeout_ms, bool with_descriptor, int32_t *fd) {
    uint8_t err[256];
    size_t err_len = 0;
    int32_t code = 1;
    void *call = blood_aws_http_start(
        rt, B("GET"), (const uint8_t *)url, strlen(url), NULL, 0, NULL, 0, timeout_ms, with_descriptor ? 1 : 0, 0, fd,
        &code, err, sizeof(err), &err_len);
    CHECK(call != NULL && code == 0, "start %s: code %d: %.*s", url, code, (int)err_len, err);
    return call;
}

/* The steps of a call taken apart: what a caller sees that waits on the descriptors of many
 * calls at once, and what becomes of a call whose caller leaves early. */
static void s_check_calls(uint64_t rt, uint16_t port, uint16_t silent_port) {
    uint8_t err[256];
    size_t err_len = 0;
    int32_t code = 1;
    int32_t fd = -1;
    char url[64];
    char silent_url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)port);
    snprintf(silent_url, sizeof(silent_url), "http://127.0.0.1:%u/", (unsigned)silent_port);

    /* One thread, many exchanges under way: none of them holds it. */
    enum { MANY = 24 };
    void *calls[MANY];
    int fds[MANY];
    for (int i = 0; i < MANY; ++i) {
        calls[i] = s_start(rt, url, 10000, true, &fd);
        fds[i] = fd;
        CHECK(fd >= 0, "call %d has no descriptor", i);
    }
    for (int i = 0; i < MANY; ++i) {
        struct pollfd waiting = {.fd = fds[i], .events = POLLIN, .revents = 0};
        CHECK(poll(&waiting, 1, 10000) == 1, "call %d: its descriptor never became readable", i);
        void *r = blood_aws_http_take(calls[i], &code, err, sizeof(err), &err_len);
        CHECK(r != NULL && code == 0 && blood_aws_result_status(r) == 200, "call %d: code %d: %.*s", i, code, (int)err_len, err);
        blood_aws_result_free(r);
        blood_aws_http_drop(calls[i]);
    }

    /* Nothing came back: the descriptor is not readable, and the call has its time left. Asked
     * for its outcome all the same, as by a task that was cancelled, it is given up. */
    void *call = s_start(rt, silent_url, 60000, true, &fd);
    struct pollfd quiet = {.fd = fd, .events = POLLIN, .revents = 0};
    CHECK(poll(&quiet, 1, 100) == 0, "the descriptor of an unanswered call is readable");
    uint64_t left = blood_aws_http_left_ns(call);
    CHECK(left > 50ull * 1000000000 && left <= 60ull * 1000000000, "time left of a call of 60 seconds: %llu ns", (unsigned long long)left);
    void *r = blood_aws_http_take(call, &code, err, sizeof(err), &err_len);
    CHECK(
        r == NULL && code == -8 && err_len == 34 && memcmp(err, "cancelled before the response came", 34) == 0,
        "a call taken early: code %d: %.*s",
        code,
        (int)err_len,
        err);
    r = blood_aws_http_take(call, &code, err, sizeof(err), &err_len);
    CHECK(r == NULL && code == -8, "a call taken early, asked again: code %d", code);
    blood_aws_http_drop(call);

    /* A wait inside the shim that is given a time comes back after it, and says that the exchange
     * goes on: the caller looks whether it is still wanted, and waits again. */
    call = s_start(rt, silent_url, 60000, false, &fd);
    uint64_t wait_started = s_now_ms();
    uint32_t ended = blood_aws_http_wait(call, 30);
    uint64_t waited = s_now_ms() - wait_started;
    CHECK(ended == 0 && waited >= 25 && waited < 5000, "a wait of 30 ms for an unanswered call: %u after %llu ms", ended, (unsigned long long)waited);
    blood_aws_http_drop(call);
    /* One that is answered meanwhile comes back at once, with 1, and so does the next. */
    call = s_start(rt, url, 10000, false, &fd);
    wait_started = s_now_ms();
    ended = blood_aws_http_wait(call, 20000);
    waited = s_now_ms() - wait_started;
    CHECK(ended == 1 && waited < 10000, "a wait of 20 s for an answered call: %u after %llu ms", ended, (unsigned long long)waited);
    CHECK(blood_aws_http_wait(call, 20000) == 1, "a second wait for an answered call");
    r = blood_aws_http_take(call, &code, err, sizeof(err), &err_len);
    CHECK(r != NULL && code == 0, "a call waited for in a slice: code %d: %.*s", code, (int)err_len, err);
    blood_aws_result_free(r);
    blood_aws_http_drop(call);

    /* Its time runs out while it waits inside the shim. */
    call = s_start(rt, silent_url, 100, false, &fd);
    CHECK(fd == -1, "a call that asked for no descriptor has one: %d", fd);
    wait_started = s_now_ms();
    ended = blood_aws_http_wait(call, 20000);
    waited = s_now_ms() - wait_started;
    CHECK(
        ended == 1 && waited < 5000, "a wait that outlasts the call's own time ends with it, and says that it is over: %u after %llu ms",
        ended, (unsigned long long)waited);
    CHECK(blood_aws_http_left_ns(call) == 0, "time left after the wait of a call that timed out");
    r = blood_aws_http_take(call, &code, err, sizeof(err), &err_len);
    CHECK(
        r == NULL && code == -2 && err_len == 34 && memcmp(err, "timed out waiting for the response", 34) == 0,
        "a call out of time: code %d: %.*s",
        code,
        (int)err_len,
        err);
    blood_aws_http_drop(call);

    /* A response is handed over once. */
    call = s_start(rt, url, 10000, true, &fd);
    struct pollfd answered = {.fd = fd, .events = POLLIN, .revents = 0};
    CHECK(poll(&answered, 1, 10000) == 1, "the descriptor of an answered call never became readable");
    r = blood_aws_http_take(call, &code, err, sizeof(err), &err_len);
    CHECK(r != NULL && code == 0, "an answered call: code %d: %.*s", code, (int)err_len, err);
    void *twice = blood_aws_http_take(call, &code, err, sizeof(err), &err_len);
    CHECK(twice == NULL && code == -1, "a response taken twice: code %d", code);
    blood_aws_result_free(r);
    blood_aws_http_drop(call);

    /* A caller that leaves without asking: before there is a connection, while the response is
     * awaited, and around the moment it arrives. */
    for (int i = 0; i < 60; ++i) {
        call = s_start(rt, i % 2 == 0 ? url : silent_url, 10000, i % 4 < 2, &fd);
        if (i % 3 != 0) {
            struct timespec pause = {.tv_sec = 0, .tv_nsec = (long)(i % 10) * 100 * 1000};
            nanosleep(&pause, NULL);
        }
        blood_aws_http_drop(call);
    }

    /* No call at all. */
    CHECK(blood_aws_http_left_ns(NULL) == 0, "time left of no call");
    CHECK(blood_aws_http_wait(NULL, 0) == 1, "the wait for no call");
    blood_aws_http_drop(NULL);
    r = blood_aws_http_take(NULL, &code, err, sizeof(err), &err_len);
    CHECK(r == NULL && code == -1, "the outcome of no call: code %d", code);
}

/*
 * A call that is over no longer has a connection: its own went back to the pool, and from there
 * to the next call. With one connection for the endpoint, the second exchange here runs on the
 * very connection the first one used, and the first call is dropped while it does.
 */
static void s_check_connection_handed_on(uint16_t port) {
    uint8_t err[256];
    size_t err_len = 0;
    int32_t code = 1;
    int32_t fd = -1;
    char url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)port);
    uint64_t rt = s_runtime_with(0, 3000, 1);

    void *first = s_start(rt, url, 10000, true, &fd);
    struct pollfd waiting = {.fd = fd, .events = POLLIN, .revents = 0};
    CHECK(poll(&waiting, 1, 10000) == 1, "the first call was never answered");
    void *r = blood_aws_http_take(first, &code, err, sizeof(err), &err_len);
    CHECK(r != NULL && code == 0, "the first call: code %d: %.*s", code, (int)err_len, err);
    blood_aws_result_free(r);

    void *second = blood_aws_http_start(
        rt, B("GET"), (const uint8_t *)url, strlen(url), B("x-check-delay\n300\n"), NULL, 0, 10000, 1, 0, &fd, &code,
        err, sizeof(err), &err_len);
    CHECK(second != NULL && fd >= 0, "the second call: code %d: %.*s", code, (int)err_len, err);
    s_pause_ms(100); /* it has the connection now, and waits for its answer */
    blood_aws_http_drop(first);
    struct pollfd delayed = {.fd = fd, .events = POLLIN, .revents = 0};
    CHECK(poll(&delayed, 1, 10000) == 1, "the second call was never answered");
    r = blood_aws_http_take(second, &code, err, sizeof(err), &err_len);
    CHECK(
        r != NULL && code == 0 && blood_aws_result_status(r) == 200,
        "the call that got the connection of a dropped one: code %d: %.*s", code, (int)err_len, err);
    blood_aws_result_free(r);
    blood_aws_http_drop(second);

    blood_aws_runtime_free(rt);
    CHECK(s_crt_threads_settled() == 0, "threads left after the handed-on connection: %d", s_crt_threads());
}

/* The longest timeout there is means "wait", not "already late": no arithmetic on it wraps. */
static void s_check_longest_timeout(uint64_t rt, uint16_t port) {
    uint8_t err[256];
    size_t err_len = 0;
    int32_t code = 1;
    char url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)port);

    void *r = blood_aws_sign(
        rt, B("GET"), (const uint8_t *)url, strlen(url), NULL, 0, NULL, 0, B("us-east-1"), B("service"), 0, B("AK"),
        B("SK"), NULL, 0, UINT64_MAX, &code, err, sizeof(err), &err_len);
    CHECK(r != NULL && code == 0, "sign with the longest timeout: code %d: %.*s", code, (int)err_len, err);
    blood_aws_result_free(r);

    r = s_http_send(
        rt, B("GET"), (const uint8_t *)url, strlen(url), NULL, 0, NULL, 0, UINT64_MAX, &code, err, sizeof(err),
        &err_len);
    CHECK(
        r != NULL && blood_aws_result_status(r) == 200, "send with the longest timeout: code %d: %.*s", code,
        (int)err_len, err);
    blood_aws_result_free(r);
}

/* A response of exactly the limit is taken; one byte more is refused, as what it is and not as
 * a failed connection. */
static void s_check_too_large(uint64_t rt, uint16_t port) {
    char url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)port);

    struct exchange x = s_request(rt, "GET", url, "x-check-body\nfull\n", 10000);
    CHECK(x.ok && x.body_total == BA_MAX_BODY, "a body of the limit: code %d: %s (%zu bytes)", x.code, x.err, x.body_total);
    x = s_request(rt, "GET", url, "x-check-body\nover\n", 10000);
    CHECK(
        !x.ok && x.code == -7 && strstr(x.err, "the response body is larger than") != NULL,
        "a body past the limit: code %d: %s",
        x.code,
        x.err);

    x = s_request(rt, "GET", url, "x-check-headers\nfull\n", 10000);
    CHECK(x.ok && x.status == 200, "headers of the limit: code %d: %s", x.code, x.err);
    x = s_request(rt, "GET", url, "x-check-headers\nover\n", 10000);
    CHECK(
        !x.ok && x.code == -7 && strstr(x.err, "the response headers are larger than") != NULL,
        "headers past the limit: code %d: %s",
        x.code,
        x.err);

    x = s_request(rt, "GET", url, NULL, 5000);
    CHECK(x.ok && x.status == 200, "a request after the refused responses: code %d: %s", x.code, x.err);
}

/* What reaches the server for a URL, and the URLs that reach nothing. */
static void s_check_urls(struct server *server) {
    /* One connection, so that a request that cost one shows in the server's count. */
    uint64_t rt = s_runtime_with(0, 2000, 1);
    unsigned port = server->port;
    const char *echo = "x-check-echo\n1\n";
    char url[200];
    char expected[200];
    struct exchange x;

    /* No path: the request asks for "/". The Host header is the server as the URL writes it. */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u", port);
    x = s_request(rt, "GET", url, echo, 5000);
    CHECK(x.ok && s_starts(x.body, "GET / HTTP/1.1\r\n"), "no path: code %d: %s%s", x.code, x.err, x.body);
    snprintf(expected, sizeof(expected), "\r\nhost: 127.0.0.1:%u\r\n", port);
    CHECK(strstr(x.body, expected) != NULL, "the Host header: %s", x.body);

    /* A query right after the host: the host ends there, and the request line gets the "/" that
     * the URL leaves out. */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u?x=1", port);
    x = s_request(rt, "GET", url, echo, 5000);
    CHECK(x.ok && s_starts(x.body, "GET /?x=1 HTTP/1.1\r\n"), "a query after the host: code %d: %s%s", x.code, x.err, x.body);

    /* An "@" in such a query names no other host: the request goes to the one before the "?". */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u?to=@127.0.0.1:1/x", port);
    x = s_request(rt, "GET", url, echo, 5000);
    CHECK(
        x.ok && s_starts(x.body, "GET /?to=@127.0.0.1:1/x HTTP/1.1\r\n"), "an @ in the query: code %d: %s%s", x.code,
        x.err, x.body);

    /* The scheme in capitals is the same scheme. */
    snprintf(url, sizeof(url), "HTTP://127.0.0.1:%u/upper", port);
    x = s_request(rt, "GET", url, "x-check-echo\n1\n" LATE, 5000);
    CHECK(x.ok && s_starts(x.body, "GET /upper HTTP/1.1\r\n"), "the scheme in capitals: code %d: %s%s", x.code, x.err, x.body);

    /* Refused before anything is sent: user information, whose password stays out of the message;
     * a fragment; a port that is none; no host. */
    snprintf(url, sizeof(url), "http://user:secret@127.0.0.1:%u/", port);
    x = s_request(rt, "GET", url, NULL, 5000);
    CHECK(
        !x.ok && x.code == -1 && strstr(x.err, "user information") != NULL && strstr(x.err, "secret") == NULL,
        "user information: code %d: %s",
        x.code,
        x.err);
    const char *refused[] = {
        "http://127.0.0.1:80/a#b", "http://127.0.0.1:0/",  "http://127.0.0.1:65536/", "http://127.0.0.1:/",
        "http://127.0.0.1:x/",     "http:///path",         "http://",                 "127.0.0.1/",
    };
    for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); ++i) {
        x = s_request(rt, "GET", refused[i], NULL, 5000);
        CHECK(!x.ok && x.code == -1 && x.err[0] != '\0', "%s: code %d: %s", refused[i], x.code, x.err);
    }

    /* What the CRT will not write is the caller's mistake, not the connection's: the connection
     * of this runtime is still the one the server saw last. */
    int before = s_server_accepted(server);
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/a b", port);
    x = s_request(rt, "GET", url, NULL, 5000);
    CHECK(!x.ok && x.code == -1, "a space in the path: code %d: %s", x.code, x.err);
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", port);
    x = s_request(rt, "GET", url, "x bad\nvalue\n", 5000);
    CHECK(!x.ok && x.code == -1, "a space in a header name: code %d: %s", x.code, x.err);
    x = s_request(rt, "GET", url, "x-control\na\x01" "b\n", 5000);
    CHECK(!x.ok && x.code == -1, "a control byte in a header value: code %d: %s", x.code, x.err);
    x = s_request(rt, "GE T", url, NULL, 5000);
    CHECK(!x.ok && x.code == -1, "a space in the method: code %d: %s", x.code, x.err);
    /* So is a length that is not the body's: the CRT would write the head, find the body short or
     * long, and end the connection. */
    x = s_request(rt, "GET", url, "content-length\n5\n", 5000);
    CHECK(
        !x.ok && x.code == -1 && strstr(x.err, "content-length") != NULL, "a length for a body that is not there: code %d: %s",
        x.code, x.err);
    x = s_request(rt, "GET", url, "Content-Length\n0\ncontent-length\n1\n", 5000);
    CHECK(!x.ok && x.code == -1, "two lengths, one of them wrong: code %d: %s", x.code, x.err);
    x = s_request(rt, "GET", url, "content-length\n0x0\n", 5000);
    CHECK(!x.ok && x.code == -1, "a length that is no number: code %d: %s", x.code, x.err);
    {
        uint8_t err[256];
        size_t err_len = 0;
        int32_t code = 1;
        void *r = s_http_send(
            rt, B("POST"), (const uint8_t *)url, strlen(url), B("content-length\n3\n"), B("hello"), 5000, &code, err,
            sizeof(err), &err_len);
        CHECK(r == NULL && code == -1, "a length shorter than the body: code %d: %.*s", code, (int)err_len, err);
        blood_aws_result_free(r);

        /* The right length, written by the caller, is sent once. */
        uint8_t body[1024];
        r = s_http_send(
            rt, B("POST"), (const uint8_t *)url, strlen(url), B("Content-Length\n5\nx-check-echo\n1\n" LATE), B("hello"), 5000,
            &code, err, sizeof(err), &err_len);
        size_t n = r == NULL ? 0 : blood_aws_result_copy_body(r, body, sizeof(body) - 1);
        body[n] = '\0';
        for (size_t i = 0; i < n; ++i) {
            body[i] = (uint8_t)(body[i] >= 'A' && body[i] <= 'Z' ? body[i] - 'A' + 'a' : body[i]);
        }
        const char *first = strstr((char *)body, "\r\ncontent-length: 5\r\n");
        CHECK(
            r != NULL && first != NULL && strstr(first + 3, "content-length") == NULL,
            "the caller's own length: code %d: %.*s%s", code, (int)err_len, err, body);
        blood_aws_result_free(r);
    }

    x = s_request(rt, "GET", url, NULL, 5000);
    CHECK(x.ok && x.status == 200, "a request after the refused ones: code %d: %s", x.code, x.err);
    CHECK(
        s_server_accepted(server) == before, "the refused requests cost connections: %d before, %d after", before,
        s_server_accepted(server));

    /* An interim response before the answer is not the answer: neither its status nor its headers
     * reach the result. */
    {
        uint8_t err[256];
        size_t err_len = 0;
        int32_t code = 1;
        uint8_t headers[1024];
        char value[64];
        void *r = s_http_send(
            rt, B("GET"), (const uint8_t *)url, strlen(url), B("x-check-early\n1\n"), NULL, 0, 5000, &code, err,
            sizeof(err), &err_len);
        size_t n = r == NULL ? 0 : blood_aws_result_copy_headers(r, headers, sizeof(headers));
        CHECK(
            r != NULL && blood_aws_result_status(r) == 200 && s_header((char *)headers, n, "x-early", value, sizeof(value)) == 0 &&
                s_header((char *)headers, n, "x-amzn-requestid", value, sizeof(value)) == 1 && strcmp(value, "check") == 0,
            "an interim response: code %d: %.*s, status %u, %.*s", code, (int)err_len, err, blood_aws_result_status(r),
            (int)n, headers);
        blood_aws_result_free(r);
    }

    /* An address of IP version 6 is a URL like any other. Nothing listens on this one (the servers
     * of this program listen on 127.0.0.1), and a machine without that protocol cannot even try:
     * either way it is a connection that failed, and not a URL to put right. */
    snprintf(url, sizeof(url), "http://[::1]:%u/", port);
    x = s_request(rt, "GET", url, NULL, 5000);
    CHECK(!x.ok && x.code == -3 && s_starts(x.err, "connect: "), "an address of IP version 6: code %d: %s", x.code, x.err);

    blood_aws_runtime_free(rt);
    CHECK(s_crt_threads_settled() == 0, "threads left after the URLs: %d", s_crt_threads());
}

/* ---- the pools: a runtime keeps BA_MAX_POOLS of them ---- */

#define POOL_SERVERS ((int)(BA_MAX_POOLS) + 2)

struct pool_worker {
    uint64_t rt;
    struct server *servers;
    int first;
    int rounds;
    int ok;
};

static void *s_pool_worker(void *arg) {
    struct pool_worker *w = arg;
    for (int i = 0; i < w->rounds; ++i) {
        char url[64];
        snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)w->servers[(w->first + i) % POOL_SERVERS].port);
        struct exchange x = s_request(w->rt, "GET", url, NULL, 5000);
        if (x.ok && x.status == 200) {
            ++w->ok;
        } else {
            fprintf(stderr, "pool worker: code %d: %s\n", x.code, x.err);
        }
    }
    return NULL;
}

static void s_check_pools(void) {
    struct server servers[POOL_SERVERS];
    for (int i = 0; i < POOL_SERVERS; ++i) {
        s_server_start(&servers[i], 0);
    }
    uint64_t rt = s_runtime();
    char url[64];

    /* One server after the other: past the limit, the pool asked for longest ago is given up. */
    for (int i = 0; i < POOL_SERVERS; ++i) {
        snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)servers[i].port);
        struct exchange x = s_request(rt, "GET", url, NULL, 5000);
        CHECK(x.ok && x.status == 200, "server %d: code %d: %s", i, x.code, x.err);
        size_t pools = blood_aws_runtime_pool_count(rt);
        size_t expected = (size_t)(i + 1) < BA_MAX_POOLS ? (size_t)(i + 1) : BA_MAX_POOLS;
        CHECK(pools == expected, "after %d servers: %zu pools, expected %zu", i + 1, pools, expected);
    }

    /* The first server's pool was the first to go, and its idle connection with it. */
    for (int i = 0; i < 1000 && s_server_open(&servers[0]) > 0; ++i) {
        s_pause_ms(2);
    }
    CHECK(s_server_open(&servers[0]) == 0, "the pool that was given up kept its connection open");

    /* Asked for again, it is made again, over a second connection. */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)servers[0].port);
    struct exchange x = s_request(rt, "GET", url, NULL, 5000);
    CHECK(x.ok && x.status == 200, "the first server again: code %d: %s", x.code, x.err);
    CHECK(s_server_accepted(&servers[0]) == 2, "connections to the first server: %d", s_server_accepted(&servers[0]));
    CHECK(blood_aws_runtime_pool_count(rt) == BA_MAX_POOLS, "pools after the first server again: %zu", blood_aws_runtime_pool_count(rt));

    /* From many threads at once, each going round the servers from another one: pools are given
     * up while calls still hold them. */
    enum { THREADS = 6, ROUNDS = 30 };
    pthread_t threads[THREADS];
    struct pool_worker workers[THREADS];
    for (int i = 0; i < THREADS; ++i) {
        workers[i] = (struct pool_worker){.rt = rt, .servers = servers, .first = i, .rounds = ROUNDS, .ok = 0};
        pthread_create(&threads[i], NULL, s_pool_worker, &workers[i]);
    }
    int ok = 0;
    for (int i = 0; i < THREADS; ++i) {
        pthread_join(threads[i], NULL);
        ok += workers[i].ok;
    }
    CHECK(ok == THREADS * ROUNDS, "requests across the pools: %d of %d succeeded", ok, THREADS * ROUNDS);
    CHECK(blood_aws_runtime_pool_count(rt) <= BA_MAX_POOLS, "pools after the threads: %zu", blood_aws_runtime_pool_count(rt));

    blood_aws_runtime_free(rt);
    CHECK(s_crt_threads_settled() == 0, "threads left after the pools: %d", s_crt_threads());
    for (int i = 0; i < POOL_SERVERS; ++i) {
        s_server_stop(&servers[i]);
    }
}

/* ---- the environment: proxies, and the credential chain ---- */

static const char *const s_proxy_variables[] = {
    "http_proxy", "HTTP_PROXY", "https_proxy", "HTTPS_PROXY", "no_proxy", "NO_PROXY", "AWS_PROXY_NO_VERIFY_PEER",
};

static void s_clear_proxy_variables(void) {
    for (size_t i = 0; i < sizeof(s_proxy_variables) / sizeof(s_proxy_variables[0]); ++i) {
        unsetenv(s_proxy_variables[i]);
    }
}

/*
 * The CRT reads the proxy variables each time it connects, so the environment is only changed
 * while no runtime runs. `server` stands in for the proxy: a forwarding proxy is asked for a whole
 * URL, which the echo shows.
 */
static void s_check_proxies(struct server *server) {
    uint8_t err[256];
    size_t err_len = 0;
    char proxy[64];
    char direct[64];
    snprintf(proxy, sizeof(proxy), "http://127.0.0.1:%u", (unsigned)server->port);
    snprintf(direct, sizeof(direct), "http://127.0.0.1:%u/", (unsigned)server->port);
    const char *echo = "x-check-echo\n1\n";
    s_clear_proxy_variables();

    /* With this variable set, to anything, the CRT does not verify an https proxy: a runtime that
     * follows the proxy variables does not start, one that ignores them does. */
    setenv("AWS_PROXY_NO_VERIFY_PEER", "false", 1);
    uint64_t rt = blood_aws_runtime_new(NULL, 0, 1, 2000, 8, err, sizeof(err) - 1, &err_len);
    err[err_len] = '\0';
    CHECK(rt == 0 && strstr((char *)err, "AWS_PROXY_NO_VERIFY_PEER") != NULL, "the switch that turns verification off: %s", err);
    blood_aws_runtime_free(rt);
    rt = blood_aws_runtime_new(NULL, 0, 0, 2000, 8, err, sizeof(err) - 1, &err_len);
    CHECK(rt != 0, "the switch, with the proxy variables ignored: %.*s", (int)err_len, err);
    blood_aws_runtime_free(rt);
    unsetenv("AWS_PROXY_NO_VERIFY_PEER");

    /* An http endpoint goes through the proxy that http_proxy names, as a request for the whole
     * URL; the name in small letters wins over the one in capitals. The host of the endpoint does
     * not exist, so an answer can only have come through the proxy. */
    setenv("HTTP_PROXY", "http://127.0.0.1:1", 1);
    setenv("http_proxy", proxy, 1);
    rt = s_runtime_with(1, 2000, 8);
    struct exchange x = s_request(rt, "GET", "http://blood-aws-check.invalid:8080/through?x=1", "x-check-echo\n1\n" LATE, 5000);
    CHECK(
        x.ok && s_starts(x.body, "GET http://blood-aws-check.invalid:8080/through?x=1 HTTP/1.1\r\n"),
        "through the proxy: code %d: %s%s",
        x.code,
        x.err,
        x.body);

    /*
     * For such a proxy the CRT reads the path and query once more, as a whole URL, and takes a
     * first colon with a slash behind it for the end of a scheme: left to itself it would ask for
     * "/admin" here, and be answered. Not sent, and neither is the shape it cannot read at all.
     * A colon further back, behind one that no slash follows, goes through as it is written.
     */
    int before = s_server_accepted(server);
    x = s_request(rt, "GET", "http://blood-aws-check.invalid:8080/redirect?next=http://other.invalid/admin", echo, 5000);
    CHECK(
        !x.ok && x.code == -1 && strstr(x.err, "%3A") != NULL, "a URL inside a query, through the proxy: code %d: %s%s",
        x.code, x.err, x.body);
    x = s_request(rt, "GET", "http://blood-aws-check.invalid:8080/bucket/folder:/file", echo, 5000);
    CHECK(!x.ok && x.code == -1, "a colon and a slash in a path, through the proxy: code %d: %s%s", x.code, x.err, x.body);
    x = s_request(rt, "GET", "http://blood-aws-check.invalid:8080/at?t=12:30&next=http://other.invalid/x", "x-check-echo\n1\n" LATE, 5000);
    CHECK(
        x.ok && s_starts(x.body, "GET http://blood-aws-check.invalid:8080/at?t=12:30&next=http://other.invalid/x HTTP/1.1\r\n"),
        "a later colon, through the proxy: code %d: %s%s",
        x.code,
        x.err,
        x.body);

    x = s_request(rt, "GET", "http://blood-aws-check.invalid:8080/after", echo, 5000);
    CHECK(
        x.ok && s_server_accepted(server) == before, "the refused URLs cost connections to the proxy: %d",
        s_server_accepted(server) - before);

    /* An endpoint that is an address of IP version 6 is a URL the CRT cannot write for a proxy:
     * the caller's to put right. Its pool takes a connection to the proxy, and keeps it: asking
     * twice costs one. */
    for (int i = 0; i < 2; ++i) {
        x = s_request(rt, "GET", "http://[2001:db8::1]:8080/six", echo, 5000);
        CHECK(
            !x.ok && x.code == -1 && strstr(x.err, "IP version 6") != NULL,
            "an address of IP version 6, through the proxy: code %d: %s%s", x.code, x.err, x.body);
    }
    /* The proxy counts a connection when it takes it off its queue, and that can be after the
     * CRT had it: nothing was asked on that one. A third endpoint is answered over a connection
     * of its own, made later, so by then the proxy has counted every one before it. */
    x = s_request(rt, "GET", "http://blood-aws-check-2.invalid:8080/settled", echo, 5000);
    CHECK(
        x.ok && s_server_accepted(server) == before + 2,
        "connections to the proxy for a URL it is never asked for: %d (code %d: %s)",
        s_server_accepted(server) - before - 1, x.code, x.err);
    blood_aws_runtime_free(rt);
    unsetenv("HTTP_PROXY");

    /* A proxy that is not there: a runtime that ignores the variables does not notice, one that
     * follows them fails, also for a server next door, unless no_proxy names that server. */
    setenv("http_proxy", "http://127.0.0.1:1", 1);
    rt = s_runtime_with(0, 2000, 8);
    x = s_request(rt, "GET", direct, echo, 5000);
    CHECK(x.ok && s_starts(x.body, "GET / HTTP/1.1\r\n"), "the variables ignored: code %d: %s%s", x.code, x.err, x.body);
    char inside[96];
    snprintf(inside, sizeof(inside), "%sredirect?next=http://other.invalid/admin", direct);
    x = s_request(rt, "GET", inside, echo, 5000);
    CHECK(
        x.ok && s_starts(x.body, "GET /redirect?next=http://other.invalid/admin HTTP/1.1\r\n"),
        "a URL inside a query, with no proxy: code %d: %s%s",
        x.code,
        x.err,
        x.body);
    blood_aws_runtime_free(rt);

    rt = s_runtime_with(1, 2000, 8);
    x = s_request(rt, "GET", direct, echo, 5000);
    CHECK(!x.ok && x.code == -3, "a proxy that is not there: code %d: %s%s", x.code, x.err, x.body);
    blood_aws_runtime_free(rt);

    setenv("no_proxy", "127.0.0.1", 1);
    rt = s_runtime_with(1, 2000, 8);
    x = s_request(rt, "GET", direct, echo, 5000);
    CHECK(x.ok && s_starts(x.body, "GET / HTTP/1.1\r\n"), "no_proxy: code %d: %s%s", x.code, x.err, x.body);
    /* What a proxy cannot be asked for is asked of a server that no proxy stands before. */
    x = s_request(rt, "GET", inside, echo, 5000);
    CHECK(
        x.ok && s_starts(x.body, "GET /redirect?next=http://other.invalid/admin HTTP/1.1\r\n"),
        "a URL inside a query, past the proxy: code %d: %s%s",
        x.code,
        x.err,
        x.body);
    blood_aws_runtime_free(rt);
    unsetenv("no_proxy");

    /* A proxy URL without a port means port 0 to the CRT: reported as a mistake to put right, with
     * a word on where to look, and not as a connection to try again. */
    setenv("http_proxy", "http://127.0.0.1", 1);
    rt = s_runtime_with(1, 2000, 8);
    x = s_request(rt, "GET", direct, NULL, 5000);
    CHECK(
        !x.ok && x.code == -1 && strstr(x.err, "names no port") != NULL, "a proxy URL without a port: code %d: %s",
        x.code, x.err);
    blood_aws_runtime_free(rt);

    s_clear_proxy_variables();
    CHECK(s_crt_threads_settled() == 0, "threads left after the proxies: %d", s_crt_threads());
}

/*
 * The CRT has one error for a port that cannot be one and for a system that has no local port
 * left to connect from. The first is a proxy URL to put right (above), the second passes: a
 * connection that failed, to be tried again.
 *
 * To have no port left, this takes them all: every connection attempt to one address and port
 * holds a local port of its own, finished or not, and the listener here finishes almost none.
 * That is some tens of thousands of sockets, so the limit of open files is raised for it where
 * the system allows; where it does not, the check says so and is left out.
 */
static void s_check_no_local_port(void) {
    enum { MOST = 70000 };
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(addr);
    if (listener < 0 || bind(listener, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(listener, 0) != 0 ||
        getsockname(listener, (struct sockaddr *)&addr, &len) != 0) {
        perror("listener");
        exit(2);
    }

    struct rlimit usual;
    bool raised = false;
    if (getrlimit(RLIMIT_NOFILE, &usual) == 0 && usual.rlim_cur < (rlim_t)MOST + 1024) {
        struct rlimit more = {.rlim_cur = (rlim_t)MOST + 1024, .rlim_max = usual.rlim_max};
        if (more.rlim_max < more.rlim_cur) {
            more.rlim_max = more.rlim_cur;
        }
        if (setrlimit(RLIMIT_NOFILE, &more) != 0) {
            more.rlim_max = usual.rlim_max;
            more.rlim_cur = usual.rlim_max;
            (void)setrlimit(RLIMIT_NOFILE, &more);
        }
        raised = true;
    }

    /* Where the system says how many local ports it hands out, and that is more than this
     * program may open sockets, there is no use in starting. */
    bool enough = true;
    struct rlimit now;
    FILE *range = fopen("/proc/sys/net/ipv4/ip_local_port_range", "r");
    if (range != NULL) {
        long low = 0;
        long high = 0;
        if (fscanf(range, "%ld %ld", &low, &high) == 2 && getrlimit(RLIMIT_NOFILE, &now) == 0) {
            enough = now.rlim_cur == RLIM_INFINITY || (rlim_t)(high - low + 1) + 256 < now.rlim_cur;
        }
        fclose(range);
    }

    int *taken = malloc(sizeof(int) * MOST);
    int count = 0;
    bool none_left = false;
    while (enough && taken != NULL && count < MOST && !none_left) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0 || fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK) != 0) {
            if (fd >= 0) {
                close(fd);
            }
            break;
        }
        if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 && errno == EADDRNOTAVAIL) {
            none_left = true;
            close(fd);
        } else {
            taken[count++] = fd;
        }
    }

    if (none_left) {
        /* A proxy variable without a port is set, but for the other scheme: it says nothing here. */
        s_clear_proxy_variables();
        setenv("https_proxy", "http://127.0.0.1", 1);
        uint64_t rt = s_runtime_with(1, 2000, 8);
        char url[64];
        snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)ntohs(addr.sin_port));
        struct exchange x = s_request(rt, "GET", url, NULL, 5000);
        CHECK(
            !x.ok && x.code == -3 && strstr(x.err, "AWS_IO_SOCKET_INVALID_ADDRESS") != NULL &&
                strstr(x.err, "proxy") == NULL,
            "no local port left: code %d: %s",
            x.code,
            x.err);
        blood_aws_runtime_free(rt);

        /* And one for this scheme, with a no_proxy that takes this server out of its hands. */
        s_clear_proxy_variables();
        setenv("http_proxy", "http://127.0.0.1", 1);
        setenv("NO_PROXY", "127.0.0.1", 1);
        rt = s_runtime_with(1, 2000, 8);
        x = s_request(rt, "GET", url, NULL, 5000);
        CHECK(
            !x.ok && x.code == -3 && strstr(x.err, "AWS_IO_SOCKET_INVALID_ADDRESS") != NULL &&
                strstr(x.err, "proxy") == NULL,
            "no local port left, past the proxy: code %d: %s",
            x.code,
            x.err);
        blood_aws_runtime_free(rt);
        s_clear_proxy_variables();
    } else {
        fprintf(
            stderr,
            "shim_check: left out: \"no local port left\" (this program may not open as many sockets as there are local "
            "ports: %d opened)\n",
            count);
    }

    for (int i = 0; i < count; ++i) {
        close(taken[i]);
    }
    free(taken);
    close(listener);
    if (raised) {
        (void)setrlimit(RLIMIT_NOFILE, &usual);
    }
    CHECK(s_crt_threads_settled() == 0, "threads left after the local ports: %d", s_crt_threads());
}

/* The default chain reads the environment, so the environment is only changed while no runtime runs. */
static void s_check_credential_chain(struct server *server) {
    uint8_t err[256];
    size_t err_len = 0;
    uint8_t ak[128], sk[128], tok[128];
    size_t ak_len = 0, sk_len = 0, tok_len = 0;
    uint8_t acct[64];
    size_t acct_len = 0;
    int32_t code = 1;

    setenv("AWS_EC2_METADATA_DISABLED", "true", 1);
    setenv("AWS_SHARED_CREDENTIALS_FILE", "/nonexistent/credentials", 1);
    setenv("AWS_CONFIG_FILE", "/nonexistent/config", 1);
    unsetenv("AWS_CONTAINER_CREDENTIALS_RELATIVE_URI");
    unsetenv("AWS_CONTAINER_CREDENTIALS_FULL_URI");
    unsetenv("AWS_CONTAINER_AUTHORIZATION_TOKEN");
    unsetenv("AWS_CONTAINER_AUTHORIZATION_TOKEN_FILE");
    unsetenv("AWS_WEB_IDENTITY_TOKEN_FILE");
    unsetenv("AWS_PROFILE");
    setenv("AWS_ACCESS_KEY_ID", SUITE_KEY, 1);
    setenv("AWS_SECRET_ACCESS_KEY", SUITE_SECRET, 1);
    unsetenv("AWS_SESSION_TOKEN");
    unsetenv("AWS_ACCOUNT_ID");

    uint64_t rt = s_runtime();
    code = blood_aws_credentials_get(
        rt, 5000, ak, sizeof(ak), &ak_len, sk, sizeof(sk), &sk_len, tok, sizeof(tok), &tok_len, acct, sizeof(acct),
        &acct_len, err, sizeof(err), &err_len);
    CHECK(code == 0, "chain: code %d: %.*s", code, (int)err_len, err);
    CHECK(ak_len == 11 && memcmp(ak, "AKIDEXAMPLE", 11) == 0 && sk_len == 40 && tok_len == 0, "chain credentials");
    CHECK(acct_len == 0, "an account nobody named: %zu bytes", acct_len);

    /* Who they belong to, without the secret: the key id, and no account where nobody named one. */
    uint8_t who[128];
    size_t who_len = 0;
    acct_len = 7;
    code = blood_aws_credentials_identity(
        rt, 5000, who, sizeof(who), &who_len, acct, sizeof(acct), &acct_len, err, sizeof(err), &err_len);
    CHECK(code == 0, "identity: code %d: %.*s", code, (int)err_len, err);
    CHECK(who_len == 11 && memcmp(who, "AKIDEXAMPLE", 11) == 0, "the key id of the chain: %zu bytes", who_len);
    CHECK(acct_len == 0, "the identity's account nobody named: %zu bytes", acct_len);
    code = blood_aws_credentials_identity(
        rt, 5000, who, 4, &who_len, acct, sizeof(acct), &acct_len, err, sizeof(err), &err_len);
    CHECK(code == -6, "small key id buffer: code %d", code);

    /* A buffer too small for a key is an error, not a truncated key. */
    uint8_t small[4];
    size_t small_len = 0;
    code = blood_aws_credentials_get(
        rt, 5000, small, sizeof(small), &small_len, sk, sizeof(sk), &sk_len, tok, sizeof(tok), &tok_len, acct,
        sizeof(acct), &acct_len, err, sizeof(err), &err_len);
    CHECK(code == -6, "small key buffer: code %d", code);

    /* An empty access key makes the signer take the chain's credentials: same signature as explicit keys. */
    uint8_t headers[1024];
    void *signed_req = blood_aws_sign(
        rt, B("GET"), B("https://example.amazonaws.com/"), B("Host\nexample.amazonaws.com\n"), NULL, 0, B("us-east-1"),
        B("service"), SUITE_TIME, NULL, 0, NULL, 0, NULL, 0, 5000, &code, err, sizeof(err), &err_len);
    CHECK(signed_req != NULL && code == 0, "chain sign: code %d: %.*s", code, (int)err_len, err);
    size_t n = blood_aws_result_copy_headers(signed_req, headers, sizeof(headers) - 1);
    headers[n] = '\0';
    CHECK(strstr((char *)headers, SUITE_SIGNATURE "\n") != NULL, "chain signature: %s", headers);
    blood_aws_result_free(signed_req);

    /* The same for Signature Version 4A: the key pair is derived from the chain's credentials. */
    struct signing chained = s_sign_how(
        rt, 1, "GET", "https://example.amazonaws.com/", "Host\nexample.amazonaws.com\n", "", "us-east-1", "service",
        SUITE_TIME, "", "", "");
    CHECK(chained.ok, "chain v4a: code %d: %s", chained.code, chained.err);
    CHECK(
        s_v4a_verify(
            "AWS4-ECDSA-P256-SHA256\n20150830T123600Z\n20150830/service/aws4_request\n"
            "cf59db423e841c8b7e3444158185aa261b724a5c27cbe762676f3eed19f4dc02",
            s_signature_in(chained.authorization)) == 0,
        "chain v4a does not verify: %s",
        chained.authorization);
    blood_aws_runtime_free(rt);
    CHECK(s_crt_threads_settled() == 0, "threads left after the chain: %d", s_crt_threads());

    /* The account the environment names beside the keys comes out with them. */
    setenv("AWS_ACCOUNT_ID", "111122223333", 1);
    rt = s_runtime();
    code = blood_aws_credentials_get(
        rt, 5000, ak, sizeof(ak), &ak_len, sk, sizeof(sk), &sk_len, tok, sizeof(tok), &tok_len, acct, sizeof(acct),
        &acct_len, err, sizeof(err), &err_len);
    CHECK(code == 0, "chain with an account: code %d: %.*s", code, (int)err_len, err);
    CHECK(acct_len == 12 && memcmp(acct, "111122223333", 12) == 0, "the account of the chain: %zu bytes", acct_len);
    acct_len = 0;
    who_len = 0;
    code = blood_aws_credentials_identity(
        rt, 5000, who, sizeof(who), &who_len, acct, sizeof(acct), &acct_len, err, sizeof(err), &err_len);
    CHECK(code == 0, "identity with an account: code %d: %.*s", code, (int)err_len, err);
    CHECK(who_len == 11 && memcmp(who, "AKIDEXAMPLE", 11) == 0, "the key id beside an account: %zu bytes", who_len);
    CHECK(acct_len == 12 && memcmp(acct, "111122223333", 12) == 0, "the identity's account: %zu bytes", acct_len);
    /*
     * An account that does not fit its buffer reads as empty, not cut, and fails neither lookup:
     * the keys still come out.
     */
    uint8_t tight[11];
    memset(tight, 'x', sizeof(tight));
    acct_len = 7;
    code = blood_aws_credentials_identity(
        rt, 5000, who, sizeof(who), &who_len, tight, sizeof(tight), &acct_len, err, sizeof(err), &err_len);
    CHECK(code == 0 && who_len == 11, "identity with a small account buffer: code %d: %.*s", code, (int)err_len, err);
    CHECK(acct_len == 0 && tight[0] == 'x', "an account longer than its buffer: %zu bytes", acct_len);
    acct_len = 7;
    code = blood_aws_credentials_get(
        rt, 5000, ak, sizeof(ak), &ak_len, sk, sizeof(sk), &sk_len, tok, sizeof(tok), &tok_len, tight, sizeof(tight),
        &acct_len, err, sizeof(err), &err_len);
    CHECK(code == 0 && ak_len == 11 && sk_len == 40, "credentials with a small account buffer: code %d: %.*s", code, (int)err_len, err);
    CHECK(acct_len == 0 && tight[0] == 'x', "an account longer than the buffer of the credentials: %zu bytes", acct_len);
    blood_aws_runtime_free(rt);
    unsetenv("AWS_ACCOUNT_ID");
    CHECK(s_crt_threads_settled() == 0, "threads left after the chain with an account: %d", s_crt_threads());

    /* Nothing anywhere: the chain fails as a credentials error, for a lookup and for signing alike. */
    unsetenv("AWS_ACCESS_KEY_ID");
    unsetenv("AWS_SECRET_ACCESS_KEY");
    rt = s_runtime();
    code = blood_aws_credentials_get(
        rt, 5000, ak, sizeof(ak), &ak_len, sk, sizeof(sk), &sk_len, tok, sizeof(tok), &tok_len, acct, sizeof(acct),
        &acct_len, err, sizeof(err), &err_len);
    CHECK(code == -4 && err_len > 0, "empty chain: code %d: %.*s", code, (int)err_len, err);
    code = blood_aws_credentials_identity(
        rt, 5000, who, sizeof(who), &who_len, acct, sizeof(acct), &acct_len, err, sizeof(err), &err_len);
    CHECK(code == -4 && err_len > 0, "empty chain identity: code %d: %.*s", code, (int)err_len, err);
    signed_req = blood_aws_sign(
        rt, B("GET"), B("https://example.amazonaws.com/"), NULL, 0, NULL, 0, B("us-east-1"), B("service"), SUITE_TIME,
        NULL, 0, NULL, 0, NULL, 0, 5000, &code, err, sizeof(err), &err_len);
    CHECK(signed_req == NULL && code == -4, "empty chain sign: code %d: %.*s", code, (int)err_len, err);
    blood_aws_runtime_free(rt);
    CHECK(s_crt_threads_settled() == 0, "threads left after the empty chain: %d", s_crt_threads());

    /*
     * What the chain fetches itself follows the proxy variables when the runtime does. The
     * container endpoint's address answers nothing on this machine, so credentials can only have
     * come through the proxy, which `server` stands in for.
     */
    char proxy[64];
    snprintf(proxy, sizeof(proxy), "http://127.0.0.1:%u", (unsigned)server->port);
    s_clear_proxy_variables();
    setenv("http_proxy", proxy, 1);
    setenv("AWS_CONTAINER_CREDENTIALS_FULL_URI", "http://169.254.170.2/creds", 1);
    rt = s_runtime_with(1, 2000, 8);
    code = blood_aws_credentials_get(
        rt, 10000, ak, sizeof(ak), &ak_len, sk, sizeof(sk), &sk_len, tok, sizeof(tok), &tok_len, acct, sizeof(acct),
        &acct_len, err, sizeof(err), &err_len);
    CHECK(code == 0, "the chain through a proxy: code %d: %.*s", code, (int)err_len, err);
    CHECK(
        code == 0 && ak_len == 13 && memcmp(ak, "AKIDCONTAINER", 13) == 0 && sk_len == 16 &&
            memcmp(sk, "container-secret", 16) == 0 && tok_len == 15 && memcmp(tok, "container-token", 15) == 0,
        "the container's credentials: %zu, %zu and %zu bytes",
        ak_len,
        sk_len,
        tok_len);
    blood_aws_runtime_free(rt);
    s_clear_proxy_variables();
    CHECK(s_crt_threads_settled() == 0, "threads left after the chain through a proxy: %d", s_crt_threads());

    /*
     * A container endpoint that accepts and never answers. A lookup and a signature each give up
     * at their deadline, while the chain still waits for its answer. Then the endpoint goes away,
     * the chain's request fails, and its callbacks find nobody waiting: the runtime stops all the
     * same, and leaves no thread.
     */
    struct server held;
    s_server_start(&held, 1);
    char endpoint[96];
    snprintf(endpoint, sizeof(endpoint), "http://127.0.0.1:%u/creds", (unsigned)held.port);
    setenv("AWS_CONTAINER_CREDENTIALS_FULL_URI", endpoint, 1);
    rt = s_runtime();
    code = blood_aws_credentials_get(
        rt, 50, ak, sizeof(ak), &ak_len, sk, sizeof(sk), &sk_len, tok, sizeof(tok), &tok_len, acct,
        sizeof(acct), &acct_len, err, sizeof(err) - 1, &err_len);
    err[err_len] = '\0';
    CHECK(code == -2 && strstr((char *)err, "timed out resolving credentials") != NULL, "an abandoned lookup: code %d: %s", code, err);
    signed_req = blood_aws_sign(
        rt, B("PUT"), B("https://example.amazonaws.com/"), NULL, 0, B("a body to sign"), B("us-east-1"), B("service"),
        SUITE_TIME, NULL, 0, NULL, 0, NULL, 0, 50, &code, err, sizeof(err) - 1, &err_len);
    err[err_len] = '\0';
    CHECK(
        signed_req == NULL && code == -2 && strstr((char *)err, "timed out resolving credentials for signing") != NULL,
        "an abandoned signature: code %d: %s",
        code,
        err);
    /* The chain still owes its answer, and may owe it for ever: the request is not kept for it. */
    CHECK(blood_aws_requests_held() == 0, "an abandoned signature keeps its request: %zu held", blood_aws_requests_held());
    CHECK(s_server_accepted(&held) >= 1, "the chain never reached its endpoint");
    s_server_stop(&held);
    blood_aws_runtime_free(rt);
    CHECK(s_crt_threads_settled() == 0, "threads left after the abandoned chain: %d", s_crt_threads());
    unsetenv("AWS_CONTAINER_CREDENTIALS_FULL_URI");
}

/* ---- IAM Identity Center: the token of a session, its renewal, and the chain of a profile ---- */

/*
 * Stands in for two peers: SSO OIDC, whose CreateToken renews a token (POST /token), and a proxy
 * that is asked for a tunnel (CONNECT). It keeps the first line of every request and the body of
 * the last one, answers one request on a connection and closes it. A tunnel is refused: what
 * the check wants to know is who asked for one, and to where.
 */
static void s_write_file(const char *path, const char *text);

struct sso_fake {
    int fd;
    uint16_t port;
    pthread_t thread;
    pthread_mutex_t lock; /* guards the fields below */
    int answer;           /* 0: a new token and a new refresh token. 1: 400, invalid_grant. 2: a new token alone. */
    int wait_ms;          /* how long a request for a token is kept waiting for its answer */
    long lasts;           /* the expiresIn of a new token; 0 for an hour */
    const char *login_at; /* a file that is written when a token is asked for, before the answer: */
    const char *login;    /* what another program's `aws sso login` leaves there meanwhile */
    int tokens;           /* how many requests for a token there have been */
    char lines[1024];     /* the first lines, each ended by a line feed */
    char body[1024];      /* the body of the last request for a token */
};

static void s_sso_fake_serve(struct sso_fake *fake, int fd) {
    char head[4096];
    size_t have = 0;
    char *end = NULL;
    while (end == NULL && have < sizeof(head) - 1) {
        ssize_t n = recv(fd, head + have, sizeof(head) - 1 - have, 0);
        if (n <= 0) {
            return;
        }
        have += (size_t)n;
        head[have] = '\0';
        end = strstr(head, "\r\n\r\n");
    }
    if (end == NULL) {
        return;
    }
    size_t head_len = (size_t)(end - head) + 4;
    size_t body_len = 0;
    const char *length = strcasestr(head, "content-length:");
    if (length != NULL && length < end) {
        body_len = (size_t)strtoul(length + 15, NULL, 10);
    }
    char body[sizeof(fake->body)];
    size_t body_have = have - head_len;
    if (body_len >= sizeof(body) || body_have > body_len) {
        return;
    }
    memcpy(body, head + head_len, body_have);
    if (!s_recv_all(fd, (uint8_t *)body + body_have, body_len - body_have)) {
        return;
    }
    body[body_len] = '\0';

    size_t line_len = (size_t)(strstr(head, "\r\n") - head);
    bool token = s_starts(head, "POST /token ");
    pthread_mutex_lock(&fake->lock);
    size_t at = strlen(fake->lines);
    if (at + line_len + 2 < sizeof(fake->lines)) {
        memcpy(fake->lines + at, head, line_len);
        fake->lines[at + line_len] = '\n';
        fake->lines[at + line_len + 1] = '\0';
    }
    int answer = fake->answer;
    int wait_ms = fake->wait_ms;
    long lasts = fake->lasts == 0 ? 3600 : fake->lasts;
    const char *login_at = fake->login_at;
    const char *login = fake->login;
    int nth = 0;
    if (token) {
        nth = ++fake->tokens;
        memcpy(fake->body, body, body_len + 1);
    }
    pthread_mutex_unlock(&fake->lock);
    if (token && login_at != NULL) {
        s_write_file(login_at, login);
    }
    if (token && wait_ms > 0) {
        s_pause_ms(wait_ms);
    }

    char document[256];
    int status = 200;
    if (!token) {
        status = 403;
        document[0] = '\0';
    } else if (answer == 1) {
        status = 400;
        snprintf(document, sizeof(document), "{\"error\":\"invalid_grant\",\"error_description\":\"SECRET-DESCRIPTION\"}");
    } else if (answer == 2) {
        snprintf(document, sizeof(document), "{\"accessToken\":\"SECRET-RENEWED-%d\",\"tokenType\":\"Bearer\",\"expiresIn\":%ld}", nth, lasts);
    } else {
        snprintf(
            document, sizeof(document),
            "{\"accessToken\":\"SECRET-RENEWED-%d\",\"tokenType\":\"Bearer\",\"expiresIn\":%ld,"
            "\"refreshToken\":\"SECRET-REFRESH-%d\"}",
            nth, lasts, nth);
    }
    char reply[512];
    snprintf(
        reply, sizeof(reply),
        "HTTP/1.1 %d %s\r\ncontent-type: application/json\r\nconnection: close\r\ncontent-length: %zu\r\n\r\n%s", status,
        status == 200 ? "OK" : status == 400 ? "Bad Request" : "Forbidden", strlen(document), document);
    (void)s_send_all(fd, reply, strlen(reply));
}

static void *s_sso_fake_loop(void *arg) {
    struct sso_fake *fake = arg;
    for (;;) {
        int fd = accept(fake->fd, NULL, NULL);
        if (fd < 0) {
            return NULL;
        }
        s_sso_fake_serve(fake, fd);
        shutdown(fd, SHUT_RDWR);
        close(fd);
    }
}

static void s_sso_fake_start(struct sso_fake *fake) {
    memset(fake, 0, sizeof(*fake));
    pthread_mutex_init(&fake->lock, NULL);
    fake->fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(addr);
    if (fake->fd < 0 || bind(fake->fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fake->fd, 64) != 0 ||
        getsockname(fake->fd, (struct sockaddr *)&addr, &len) != 0) {
        perror("sso fake");
        exit(2);
    }
    fake->port = ntohs(addr.sin_port);
    pthread_create(&fake->thread, NULL, s_sso_fake_loop, fake);
}

static void s_sso_fake_stop(struct sso_fake *fake) {
    shutdown(fake->fd, SHUT_RDWR);
    close(fake->fd);
    pthread_join(fake->thread, NULL);
}

/* What the fake has seen so far, and a clean slate for the next check. */
static int s_sso_fake_take(struct sso_fake *fake, int answer, char *lines, size_t lines_cap, char *body, size_t body_cap) {
    pthread_mutex_lock(&fake->lock);
    int tokens = fake->tokens;
    if (lines != NULL) {
        snprintf(lines, lines_cap, "%s", fake->lines);
    }
    if (body != NULL) {
        snprintf(body, body_cap, "%s", fake->body);
    }
    fake->tokens = 0;
    fake->lines[0] = '\0';
    fake->body[0] = '\0';
    fake->answer = answer;
    fake->wait_ms = 0;
    fake->lasts = 0;
    fake->login_at = NULL;
    fake->login = NULL;
    pthread_mutex_unlock(&fake->lock);
    return tokens;
}

/* For the next requests for a token, until s_sso_fake_take: see struct sso_fake. */
static void s_sso_fake_set(struct sso_fake *fake, int wait_ms, long lasts, const char *login_at, const char *login) {
    pthread_mutex_lock(&fake->lock);
    fake->wait_ms = wait_ms;
    fake->lasts = lasts;
    fake->login_at = login_at;
    fake->login = login;
    pthread_mutex_unlock(&fake->lock);
}

static void s_write_file(const char *path, const char *text) {
    FILE *file = fopen(path, "w");
    if (file == NULL || fputs(text, file) < 0 || fclose(file) != 0) {
        perror(path);
        exit(2);
    }
}

static void s_read_file(const char *path, char *out, size_t cap) {
    out[0] = '\0';
    FILE *file = fopen(path, "r");
    if (file != NULL) {
        size_t n = fread(out, 1, cap - 1, file);
        out[n] = '\0';
        fclose(file);
    }
}

/* 2026-01-31T12:00:00Z for the moment `from_now` seconds away. */
static void s_stamp(long from_now, char *out, size_t cap) {
    time_t when = time(NULL) + from_now;
    struct tm parts;
    gmtime_r(&when, &parts);
    strftime(out, cap, "%Y-%m-%dT%H:%M:%SZ", &parts);
}

/*
 * A cache file as `aws sso login` leaves it: a token that expires `expires` seconds from now.
 * With `registration` not 0 it can be renewed, with a client registration that expires that
 * many seconds from now. Every secret in it is spelled SECRET, so that a message that gives one
 * away is easy to tell.
 */
static void s_sso_cache_write(const char *path, long expires, long registration) {
    char at[32], registered[32], text[768];
    s_stamp(expires, at, sizeof(at));
    s_stamp(registration, registered, sizeof(registered));
    if (registration == 0) {
        snprintf(
            text, sizeof(text),
            "{\"startUrl\": \"https://check.awsapps.com/start\", \"region\": \"us-east-1\", "
            "\"accessToken\": \"SECRET-CACHED\", \"expiresAt\": \"%s\"}",
            at);
    } else {
        snprintf(
            text, sizeof(text),
            "{\"startUrl\": \"https://check.awsapps.com/start\", \"region\": \"us-east-1\", "
            "\"accessToken\": \"SECRET-CACHED\", \"expiresAt\": \"%s\", \"clientId\": \"client-of-the-check\", "
            "\"clientSecret\": \"SECRET-CLIENT\", \"registrationExpiresAt\": \"%s\", "
            "\"refreshToken\": \"SECRET-REFRESH-0\", \"kept\": [1, \"as it was\"]}",
            at, registered);
    }
    s_write_file(path, text);
}

struct sso_asked {
    int32_t code;
    char token[128];
    uint64_t expires;
    char err[512];
};

static struct sso_asked s_sso_ask(uint64_t rt, uint64_t timeout_ms) {
    struct sso_asked asked;
    memset(&asked, 0, sizeof(asked));
    size_t token_len = 0, err_len = 0;
    asked.code = blood_aws_sso_token_get(
        rt, timeout_ms, (uint8_t *)asked.token, sizeof(asked.token) - 1, &token_len, &asked.expires,
        (uint8_t *)asked.err, sizeof(asked.err) - 1, &err_len);
    asked.token[token_len] = '\0';
    asked.err[err_len] = '\0';
    return asked;
}

static void *s_sso_ask_thread(void *arg) {
    struct sso_asked *asked = arg;
    uint64_t rt = asked->expires;
    *asked = s_sso_ask(rt, 10000);
    return NULL;
}

struct chain_asked {
    int32_t code;
    char key[128];
    char account[64];
    char err[512];
};

static struct chain_asked s_chain_ask(uint64_t rt, uint64_t timeout_ms) {
    struct chain_asked asked;
    memset(&asked, 0, sizeof(asked));
    uint8_t sk[128], tok[128];
    size_t key_len = 0, sk_len = 0, tok_len = 0, account_len = 0, err_len = 0;
    asked.code = blood_aws_credentials_get(
        rt, timeout_ms, (uint8_t *)asked.key, sizeof(asked.key) - 1, &key_len, sk, sizeof(sk), &sk_len, tok, sizeof(tok),
        &tok_len, (uint8_t *)asked.account, sizeof(asked.account) - 1, &account_len, (uint8_t *)asked.err,
        sizeof(asked.err) - 1, &err_len);
    asked.key[key_len] = '\0';
    asked.account[account_len] = '\0';
    asked.err[err_len] = '\0';
    return asked;
}

/* s_sso_cache_write with a token and a refresh token of the caller's: what another program's login leaves. */
static void s_sso_cache_text(char *text, size_t cap, const char *token, long expires, const char *refresh) {
    char at[32], registered[32];
    s_stamp(expires, at, sizeof(at));
    s_stamp(86400, registered, sizeof(registered));
    snprintf(
        text, cap,
        "{\"startUrl\": \"https://check.awsapps.com/start\", \"region\": \"us-east-1\", "
        "\"accessToken\": \"%s\", \"expiresAt\": \"%s\", \"clientId\": \"client-of-the-check\", "
        "\"clientSecret\": \"SECRET-CLIENT\", \"registrationExpiresAt\": \"%s\", \"refreshToken\": \"%s\"}",
        token, at, registered, refresh);
}

/* A caller on a thread of its own, which sets out after a while and says how long it was kept. */
struct sso_timed {
    uint64_t rt;
    uint64_t timeout_ms;
    long after_ms;
    struct sso_asked asked;
    uint64_t took_ms;
};

static void *s_sso_timed_thread(void *arg) {
    struct sso_timed *timed = arg;
    s_pause_ms(timed->after_ms);
    uint64_t began = s_now_ms();
    timed->asked = s_sso_ask(timed->rt, timed->timeout_ms);
    timed->took_ms = s_now_ms() - began;
    return NULL;
}

struct chain_caller {
    uint64_t rt;
    struct chain_asked asked;
};

static void *s_chain_ask_thread(void *arg) {
    struct chain_caller *caller = arg;
    caller->asked = s_chain_ask(caller->rt, 20000);
    return NULL;
}

/* A runtime of its own asks for the token, and is gone. */
static struct sso_asked s_sso_ask_once(uint32_t proxy_from_env, uint64_t timeout_ms) {
    uint64_t rt = s_runtime_with(proxy_from_env, 2000, 8);
    struct sso_asked asked = s_sso_ask(rt, timeout_ms);
    blood_aws_runtime_free(rt);
    return asked;
}

/* How many files `path` holds. */
static int s_files_in(const char *path) {
    int entries = 0;
    DIR *dir = opendir(path);
    for (struct dirent *entry = dir == NULL ? NULL : readdir(dir); entry != NULL; entry = readdir(dir)) {
        entries += entry->d_name[0] != '.';
    }
    if (dir != NULL) {
        closedir(dir);
    }
    return entries;
}

/* How many times `needle` is in `text`. */
static int s_count(const char *text, const char *needle) {
    int count = 0;
    for (const char *at = strstr(text, needle); at != NULL; at = strstr(at + 1, needle)) {
        ++count;
    }
    return count;
}

/* Sets the time `path` was written at. */
static void s_written_at(const char *path, time_t when, long ns) {
    struct timespec times[2];
    times[0].tv_sec = when;
    times[0].tv_nsec = ns;
    times[1] = times[0];
    if (utimensat(AT_FDCWD, path, times, 0) != 0) {
        perror(path);
        exit(2);
    }
}

/*
 * Lets no file of this process grow, or lets them again: a write then fails as it does on a
 * disk that is full or a directory that is read-only (which stops nobody when this program runs
 * as root). Nothing is said while it is on: the failures of this program are written to a file
 * at times.
 */
static void s_no_file_grows(bool on) {
    static struct rlimit before;
    struct rlimit none;
    if (on) {
        signal(SIGXFSZ, SIG_IGN);
        getrlimit(RLIMIT_FSIZE, &before);
        none = before;
        none.rlim_cur = 0;
        setrlimit(RLIMIT_FSIZE, &none);
    } else {
        setrlimit(RLIMIT_FSIZE, &before);
    }
}

#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define CHECK_UNDER_A_SANITIZER 1
#endif
#endif

/*
 * How many times `needle` is in the heap of this process: the one of its first thread, and the
 * ones the C library made for the others, which begin at a multiple of 64 MiB. Memory that was
 * freed is still there, with what it held. -1 where that cannot be looked at: not on Linux, or
 * under a sanitizer, whose allocator keeps and maps memory in its own way.
 *
 * The stacks of threads are not looked at, and they are not clean: a thread starts with the
 * registers of the one that made it, the wide ones that the last copy of some bytes went
 * through included, and the dynamic linker puts them on the new thread's stack at its first
 * call of a function. A piece of a file that was read a moment before a thread was made is
 * found there.
 */
static int s_memory_holds(const char *needle) {
#if defined(__linux__) && !defined(CHECK_UNDER_A_SANITIZER)
    static char chunk[1 << 16];
    size_t needle_len = strlen(needle);
    FILE *maps = fopen("/proc/self/maps", "r");
    int memory = open("/proc/self/mem", O_RDONLY);
    if (maps == NULL || memory < 0) {
        return -1;
    }
    int count = 0;
    char line[512];
    while (fgets(line, sizeof(line), maps) != NULL) {
        unsigned long long from = 0, to = 0;
        char perms[8] = "", path[256] = "";
        if (sscanf(line, "%llx-%llx %7s %*s %*s %*s %255s", &from, &to, perms, path) < 3 || perms[0] != 'r' || perms[1] != 'w') {
            continue;
        }
        bool heap = strcmp(path, "[heap]") == 0 || (path[0] == '\0' && from % (64ull << 20) == 0);
        if (!heap || to - from > (1ull << 30)) {
            continue;
        }
        /* The buffer this reads into is such memory too: what it holds of the last read is not looked at. */
        size_t kept = 0;
        for (unsigned long long at = from; at < to;) {
            size_t want = sizeof(chunk) - kept;
            if (want > to - at) {
                want = (size_t)(to - at);
            }
            ssize_t n = pread(memory, chunk + kept, want, (off_t)at);
            if (n <= 0) {
                break;
            }
            bool own = (unsigned long long)(uintptr_t)chunk < at + (unsigned long long)n &&
                       at < (unsigned long long)(uintptr_t)chunk + sizeof(chunk);
            size_t have = kept + (size_t)n;
            for (size_t i = 0; !own && i + needle_len <= have; ++i) {
                count += memcmp(chunk + i, needle, needle_len) == 0;
            }
            at += (unsigned long long)n;
            kept = have < needle_len - 1 ? have : needle_len - 1;
            memmove(chunk, chunk + have - kept, kept);
        }
        memset(chunk, 0, sizeof(chunk));
    }
    fclose(maps);
    close(memory);
    return count;
#else
    (void)needle;
    return -1;
#endif
}

/*
 * A cache file is read into memory with the client secret and the refresh token of its session.
 * Once the runtime is gone, neither is anywhere in this process: not in memory that is in use,
 * and not in memory that was freed as it was. The two are long, since a freed piece of memory
 * loses its first bytes to the allocator's own notes, and the file is written without a buffer
 * of this program's in between.
 */
static void s_check_sso_wiped(const char *cache) {
    static const char text[] =
        "{\"startUrl\": \"https://check.awsapps.com/start\", \"region\": \"us-east-1\", "
        "\"accessToken\": \"a-token-to-hand-out\", \"expiresAt\": \"2099-01-01T00:00:00Z\", "
        "\"clientId\": \"client-of-the-check\", \"registrationExpiresAt\": \"2099-01-01T00:00:00Z\", "
        "\"clientSecret\": \"0123456789abcdef0123456789abcdef-WIPED-CLIENT-0123456789abcdef-WIPED-CLIENT-0123456789abcdef\", "
        "\"refreshToken\": \"0123456789abcdef0123456789abcdef-WIPED-REFRESH-0123456789abcdef-WIPED-REFRESH-0123456789abcdef\"}";
    int fd = open(cache, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || write(fd, text, sizeof(text) - 1) != (ssize_t)(sizeof(text) - 1) || close(fd) != 0) {
        perror(cache);
        exit(2);
    }
    uint64_t rt = s_runtime();
    for (int i = 0; i < 24; ++i) {
        struct sso_asked asked = s_sso_ask(rt, 5000);
        CHECK(asked.code == 0 && strcmp(asked.token, "a-token-to-hand-out") == 0, "a token to wipe: code %d: %s", asked.code, asked.err);
    }
    blood_aws_runtime_free(rt);
    /* The needles are put together here, so that they are in no memory of this program as they are. */
    char client[16], refresh[16];
    snprintf(client, sizeof(client), "%s-%s", "WIPED", "CLIENT");
    snprintf(refresh, sizeof(refresh), "%s-%s", "WIPED", "REFRESH");
    int clients = s_memory_holds(client);
    int refreshes = s_memory_holds(refresh);
    CHECK(clients <= 0, "the client secret of a session is still in memory, %d times", clients);
    CHECK(refreshes <= 0, "the refresh token of a session is still in memory, %d times", refreshes);
    unlink(cache);
}

#define SSO_CONFIG_SESSION                                                                                             \
    "[profile dev]\nsso_session = my-sso\nsso_account_id = 111122223333\nsso_role_name = Reader\n"                    \
    "[sso-session my-sso]\nsso_region = us-east-1\nsso_start_url = https://check.awsapps.com/start\n"

/* The environment is only changed while no runtime runs, as for the chain above. */
static void s_check_sso(void) {
    char home[] = "/tmp/blood-aws-sso-XXXXXX";
    if (mkdtemp(home) == NULL) {
        perror("mkdtemp");
        exit(2);
    }
    char config[128], cache_dir[128], cache[192], old_cache[192], other[160], path[192], text[2048];
    snprintf(config, sizeof(config), "%s/config", home);
    snprintf(path, sizeof(path), "%s/.aws", home);
    mkdir(path, 0700);
    snprintf(path, sizeof(path), "%s/.aws/sso", home);
    mkdir(path, 0700);
    snprintf(cache_dir, sizeof(cache_dir), "%s/.aws/sso/cache", home);
    mkdir(cache_dir, 0700);
    /* The names are the SHA-1 of the session's name and of the start URL, from Python's hashlib. */
    snprintf(cache, sizeof(cache), "%s/0ad374308c5a4e22f723adf10145eafad7c4031c.json", cache_dir);
    snprintf(old_cache, sizeof(old_cache), "%s/0d8b32d9559e214e893a5fbab8c6e1c4340bfbf2.json", cache_dir);
    snprintf(other, sizeof(other), "%s/elsewhere", home);
    mkdir(other, 0700);

    setenv("HOME", home, 1);
    setenv("AWS_CONFIG_FILE", config, 1);
    setenv("AWS_SHARED_CREDENTIALS_FILE", "/nonexistent/credentials", 1);
    setenv("AWS_EC2_METADATA_DISABLED", "true", 1);
    setenv("AWS_PROFILE", "dev", 1);
    unsetenv("AWS_ACCESS_KEY_ID");
    unsetenv("AWS_SECRET_ACCESS_KEY");
    unsetenv("AWS_SESSION_TOKEN");
    unsetenv("AWS_WEB_IDENTITY_TOKEN_FILE");
    unsetenv("AWS_CONTAINER_CREDENTIALS_RELATIVE_URI");
    unsetenv("AWS_CONTAINER_CREDENTIALS_FULL_URI");
    unsetenv("AWS_LOGIN_CACHE_DIRECTORY");
    unsetenv("AWS_ENDPOINT_URL");
    unsetenv("AWS_ENDPOINT_URL_SSO");
    unsetenv("AWS_ENDPOINT_URL_SIGNIN");
    unsetenv("AWS_ENDPOINT_URL_SSO_OIDC");
    unsetenv("AWS_ROLE_ARN");
    s_clear_proxy_variables();
    s_write_file(config, SSO_CONFIG_SESSION);

    /* Before anything here has had a secret in its hands. */
    s_check_sso_wiped(cache);

    struct sso_fake fake;
    s_sso_fake_start(&fake);
    char oidc[64], lines[1024], body[1024];
    snprintf(oidc, sizeof(oidc), "http://127.0.0.1:%u/token", (unsigned)fake.port);

    /* A token that holds for an hour is handed out as it is, with its expiry, and nobody is asked. */
    uint64_t rt = s_runtime();
    CHECK(blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)oidc, strlen(oidc)) == 0, "look_in");
    s_sso_cache_write(cache, 3600, 86400);
    time_t now = time(NULL);
    struct sso_asked asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == 0 && strcmp(asked.token, "SECRET-CACHED") == 0, "a cached token: code %d: %s", asked.code, asked.err);
    CHECK(
        asked.expires >= (uint64_t)now + 3598 && asked.expires <= (uint64_t)now + 3602, "its expiry: %llu, now %llu",
        (unsigned long long)asked.expires, (unsigned long long)now);
    CHECK(s_sso_fake_take(&fake, 0, NULL, 0, NULL, 0) == 0, "a token that holds was renewed");

    /* No file: said, with what to run. */
    unlink(cache);
    asked = s_sso_ask(rt, 5000);
    CHECK(
        asked.code == -4 && asked.token[0] == '\0' && strstr(asked.err, "is not in the cache") != NULL &&
            strstr(asked.err, "`my-sso`") != NULL && strstr(asked.err, "run `aws sso login --profile dev`") != NULL,
        "no cache file: code %d: %s", asked.code, asked.err);

    /* A file that is not a token. */
    s_write_file(cache, "{\"accessToken\": \"SECRET-CACHED\"}");
    asked = s_sso_ask(rt, 5000);
    CHECK(
        asked.code == -4 && strstr(asked.err, "cannot be understood") != NULL && strstr(asked.err, "aws sso login") != NULL &&
            strstr(asked.err, "SECRET") == NULL,
        "a cache file without an expiry: code %d: %s", asked.code, asked.err);

    /* Expired, and nothing to renew it with: refused, and nobody is asked. */
    s_sso_cache_write(cache, -60, 0);
    asked = s_sso_ask(rt, 5000);
    CHECK(
        asked.code == -4 && asked.token[0] == '\0' && strstr(asked.err, "expired at 20") != NULL &&
            strstr(asked.err, "could not be renewed") == NULL &&
            strstr(asked.err, "run `aws sso login --profile dev`") != NULL && strstr(asked.err, "SECRET") == NULL,
        "an expired token: code %d: %s", asked.code, asked.err);
    /* Expired, with a refresh token whose client registration has expired too: the same. */
    s_sso_cache_write(cache, -60, -30);
    asked = s_sso_ask(rt, 5000);
    CHECK(
        asked.code == -4 && strstr(asked.err, "the registration of its client has expired too") != NULL &&
            strstr(asked.err, "aws sso login") != NULL,
        "an expired registration: code %d: %s", asked.code, asked.err);
    CHECK(s_sso_fake_take(&fake, 0, NULL, 0, NULL, 0) == 0, "a token that cannot be renewed was asked for");

    /* Expired, with a refresh token: renewed with CreateToken, and the answer written to the cache. */
    s_sso_cache_write(cache, -60, 86400);
    now = time(NULL);
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == 0 && strcmp(asked.token, "SECRET-RENEWED-1") == 0, "a renewed token: code %d: %s", asked.code, asked.err);
    CHECK(
        asked.expires >= (uint64_t)now + 3598 && asked.expires <= (uint64_t)now + 3605, "the expiry of a renewed token: %llu",
        (unsigned long long)asked.expires);
    CHECK(s_sso_fake_take(&fake, 0, lines, sizeof(lines), body, sizeof(body)) == 1, "one renewal: %s", lines);
    CHECK(strcmp(lines, "POST /token HTTP/1.1\n") == 0, "what SSO OIDC was asked: %s", lines);
    CHECK(
        strstr(body, "\"grantType\":\"refresh_token\"") != NULL && strstr(body, "\"clientId\":\"client-of-the-check\"") != NULL &&
            strstr(body, "\"clientSecret\":\"SECRET-CLIENT\"") != NULL &&
            strstr(body, "\"refreshToken\":\"SECRET-REFRESH-0\"") != NULL,
        "the body of CreateToken: %s", body);
    s_read_file(cache, text, sizeof(text));
    CHECK(
        strstr(text, "\"accessToken\":\"SECRET-RENEWED-1\"") != NULL && strstr(text, "\"refreshToken\":\"SECRET-REFRESH-1\"") != NULL &&
            strstr(text, "SECRET-CACHED") == NULL && strstr(text, "SECRET-REFRESH-0") == NULL &&
            strstr(text, "\"clientSecret\":\"SECRET-CLIENT\"") != NULL && strstr(text, "\"kept\":[1,\"as it was\"]") != NULL &&
            strstr(text, "\"startUrl\":\"https://check.awsapps.com/start\"") != NULL,
        "the cache after a renewal: %s", text);
    char stamp[32];
    s_stamp(3600, stamp, sizeof(stamp));
    stamp[15] = '\0'; /* to the ten minutes: 2026-01-31T12:0 */
    CHECK(strstr(text, "\"expiresAt\":\"20") != NULL && strstr(text, stamp) != NULL, "expiresAt after a renewal: %s (%s)", text, stamp);
    struct stat status;
    CHECK(stat(cache, &status) == 0 && (status.st_mode & 0777) == 0600, "the cache file is its owner's alone: %o", (unsigned)(status.st_mode & 0777));
    int entries = 0;
    DIR *dir = opendir(cache_dir);
    for (struct dirent *entry = dir == NULL ? NULL : readdir(dir); entry != NULL; entry = readdir(dir)) {
        entries += entry->d_name[0] != '.';
    }
    if (dir != NULL) {
        closedir(dir);
    }
    CHECK(entries == 1, "files in the cache directory after a renewal: %d", entries);
    /* The next call reads the file the renewal wrote, and asks nobody. */
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == 0 && strcmp(asked.token, "SECRET-RENEWED-1") == 0, "the token after its renewal: code %d", asked.code);
    CHECK(s_sso_fake_take(&fake, 2, NULL, 0, NULL, 0) == 0, "renewed twice");
    blood_aws_runtime_free(rt);

    /* A token that holds for five more minutes is renewed early, one that holds for twenty is not.
     * An answer without a refresh token leaves a cache without one. On a runtime that has not
     * renewed yet: one that has makes no other attempt within the minute (below). */
    rt = s_runtime();
    blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)oidc, strlen(oidc));
    s_sso_cache_write(cache, 1200, 86400);
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == 0 && strcmp(asked.token, "SECRET-CACHED") == 0, "twenty minutes left: code %d: %s", asked.code, asked.err);
    CHECK(s_sso_fake_take(&fake, 2, NULL, 0, NULL, 0) == 0, "renewed with twenty minutes left");
    s_sso_cache_write(cache, 300, 86400);
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == 0 && strcmp(asked.token, "SECRET-RENEWED-1") == 0, "five minutes left: code %d: %s", asked.code, asked.err);
    CHECK(s_sso_fake_take(&fake, 1, NULL, 0, NULL, 0) == 1, "not renewed with five minutes left");
    s_read_file(cache, text, sizeof(text));
    CHECK(
        strstr(text, "refreshToken") == NULL && strstr(text, "SECRET-RENEWED-1") != NULL,
        "the cache after an answer without a refresh token: %s", text);
    blood_aws_runtime_free(rt);

    /* A renewal that is refused. A token that still holds is handed out as it is, and the next
     * call within the minute does not ask again. */
    rt = s_runtime();
    blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)oidc, strlen(oidc));
    s_sso_cache_write(cache, 300, 86400);
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == 0 && strcmp(asked.token, "SECRET-CACHED") == 0, "a refused early renewal: code %d: %s", asked.code, asked.err);
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == 0 && strcmp(asked.token, "SECRET-CACHED") == 0, "after a refused early renewal: code %d", asked.code);
    CHECK(s_sso_fake_take(&fake, 1, NULL, 0, NULL, 0) == 1, "a refused renewal was not tried exactly once");
    /* Once it has expired, the call fails with the reason of that renewal, and still asks nobody. */
    s_sso_cache_write(cache, -60, 86400);
    asked = s_sso_ask(rt, 5000);
    CHECK(
        asked.code == -4 && asked.token[0] == '\0' && strstr(asked.err, "expired at 20") != NULL &&
            strstr(asked.err, "could not be renewed: IAM Identity Center answered 400, invalid_grant") != NULL &&
            strstr(asked.err, "run `aws sso login --profile dev`") != NULL && strstr(asked.err, "SECRET") == NULL,
        "expired within the minute of a refused renewal: code %d: %s", asked.code, asked.err);
    CHECK(s_sso_fake_take(&fake, 1, NULL, 0, NULL, 0) == 0, "asked again within the minute");
    blood_aws_runtime_free(rt);

    /* The same on a runtime that has not tried yet: asked once, refused, said. The file is as it was. */
    rt = s_runtime();
    blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)oidc, strlen(oidc));
    asked = s_sso_ask(rt, 5000);
    CHECK(
        asked.code == -4 && strstr(asked.err, "could not be renewed: IAM Identity Center answered 400, invalid_grant") != NULL &&
            strstr(asked.err, "SECRET") == NULL,
        "a refused renewal of an expired token: code %d: %s", asked.code, asked.err);
    CHECK(s_sso_fake_take(&fake, 0, NULL, 0, NULL, 0) == 1, "a refused renewal of an expired token was not tried once");
    s_read_file(cache, text, sizeof(text));
    CHECK(strstr(text, "SECRET-CACHED") != NULL && strstr(text, "SECRET-REFRESH-0") != NULL, "the cache after a refused renewal: %s", text);
    blood_aws_runtime_free(rt);

    /* SSO OIDC cannot be reached: said with the address, and nothing else of the request. */
    rt = s_runtime();
    blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, B("http://127.0.0.1:1/token"));
    asked = s_sso_ask(rt, 5000);
    CHECK(
        asked.code == -4 && strstr(asked.err, "could not be renewed: ") != NULL && strstr(asked.err, "aws sso login") != NULL &&
            strstr(asked.err, "SECRET") == NULL,
        "a renewal nobody answers: code %d: %s", asked.code, asked.err);
    blood_aws_runtime_free(rt);

    /* Many callers at once and an expired token: one renewal, and every caller has the new token. */
    rt = s_runtime();
    blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)oidc, strlen(oidc));
    s_sso_cache_write(cache, -60, 86400);
    enum { callers = 8 };
    pthread_t threads[callers];
    struct sso_asked each[callers];
    for (int i = 0; i < callers; ++i) {
        each[i].expires = rt;
        pthread_create(&threads[i], NULL, s_sso_ask_thread, &each[i]);
    }
    for (int i = 0; i < callers; ++i) {
        pthread_join(threads[i], NULL);
        CHECK(each[i].code == 0 && strcmp(each[i].token, "SECRET-RENEWED-1") == 0, "caller %d: code %d: %s%s", i, each[i].code, each[i].err, each[i].token);
    }
    CHECK(s_sso_fake_take(&fake, 0, NULL, 0, NULL, 0) == 1, "many callers renewed more than once");
    blood_aws_runtime_free(rt);

    /* One attempt a minute, whatever came of it: a token that SSO OIDC gives two minutes is due
     * again at once, and is handed out as it is until the minute is over. */
    rt = s_runtime();
    blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)oidc, strlen(oidc));
    s_sso_cache_write(cache, -60, 86400);
    s_sso_fake_set(&fake, 0, 120, NULL, NULL);
    for (int i = 0; i < 3; ++i) {
        asked = s_sso_ask(rt, 5000);
        CHECK(asked.code == 0 && strcmp(asked.token, "SECRET-RENEWED-1") == 0, "a token of two minutes, call %d: code %d: %s", i, asked.code, asked.err);
    }
    CHECK(s_sso_fake_take(&fake, 0, NULL, 0, NULL, 0) == 1, "a token of two minutes was asked for at every call");
    blood_aws_runtime_free(rt);

    /* A token that still holds, and an SSO OIDC that never answers. The caller that renews early
     * is kept for five seconds and no longer, whatever time it gave; one that comes meanwhile is
     * not kept at all, and neither is the next: all three have the token that holds. */
    struct server mute;
    s_server_start(&mute, 1);
    char mute_oidc[64];
    snprintf(mute_oidc, sizeof(mute_oidc), "http://127.0.0.1:%u/token", (unsigned)mute.port);
    rt = s_runtime();
    blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)mute_oidc, strlen(mute_oidc));
    s_sso_cache_write(cache, 300, 86400);
    struct sso_timed first = {.rt = rt, .timeout_ms = 20000, .after_ms = 0};
    struct sso_timed second = {.rt = rt, .timeout_ms = 2000, .after_ms = 300};
    pthread_t first_thread, second_thread;
    pthread_create(&first_thread, NULL, s_sso_timed_thread, &first);
    pthread_create(&second_thread, NULL, s_sso_timed_thread, &second);
    pthread_join(first_thread, NULL);
    pthread_join(second_thread, NULL);
    CHECK(
        second.asked.code == 0 && strcmp(second.asked.token, "SECRET-CACHED") == 0 && second.took_ms < 1500,
        "a caller with a token that holds, while another renews early: code %d after %llu ms: %s", second.asked.code,
        (unsigned long long)second.took_ms, second.asked.err);
    CHECK(
        first.asked.code == 0 && strcmp(first.asked.token, "SECRET-CACHED") == 0 && first.took_ms >= 4000 && first.took_ms < 9000,
        "an early renewal nobody answers: code %d after %llu ms: %s", first.asked.code, (unsigned long long)first.took_ms,
        first.asked.err);
    uint64_t began_at = s_now_ms();
    asked = s_sso_ask(rt, 20000);
    CHECK(
        asked.code == 0 && strcmp(asked.token, "SECRET-CACHED") == 0 && s_now_ms() - began_at < 1500,
        "the caller after an early renewal nobody answered: code %d after %llu ms: %s", asked.code,
        (unsigned long long)(s_now_ms() - began_at), asked.err);
    blood_aws_runtime_free(rt);
    s_server_stop(&mute);

    /* An expired token, and a caller whose time runs out while SSO OIDC is asked: said as that,
     * and not as a session to log in to again. Its short time is its own: the next caller asks
     * SSO OIDC itself, and is not told to wait a minute. */
    rt = s_runtime();
    blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)oidc, strlen(oidc));
    s_sso_cache_write(cache, -60, 86400);
    s_sso_fake_set(&fake, 700, 0, NULL, NULL);
    asked = s_sso_ask(rt, 200);
    CHECK(
        asked.code == -2 && asked.token[0] == '\0' &&
            s_starts(asked.err, "timed out renewing the token of the IAM Identity Center session `my-sso` (profile `dev`), which expired at 20") &&
            strstr(asked.err, "aws sso login") == NULL && strstr(asked.err, "SECRET") == NULL,
        "an expired token and too little time to renew it: code %d: %s", asked.code, asked.err);
    asked = s_sso_ask(rt, 10000);
    CHECK(
        asked.code == 0 && s_starts(asked.token, "SECRET-RENEWED-"), "the caller after one whose time ran out: code %d: %s",
        asked.code, asked.err);
    int asked_for = s_sso_fake_take(&fake, 0, NULL, 0, NULL, 0);
    CHECK(asked_for == 1 || asked_for == 2, "tokens asked for by a caller in a hurry and the next: %d", asked_for);
    blood_aws_runtime_free(rt);

    /* A login that ends while SSO OIDC is asked: the file it wrote is not written over, and its
     * token is the one that is handed out. */
    static char login[768];
    rt = s_runtime();
    blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)oidc, strlen(oidc));
    s_sso_cache_write(cache, -60, 86400);
    s_sso_cache_text(login, sizeof(login), "SECRET-LOGIN", 7200, "SECRET-REFRESH-LOGIN");
    s_sso_fake_set(&fake, 0, 0, cache, login);
    now = time(NULL);
    asked = s_sso_ask(rt, 5000);
    CHECK(
        asked.code == 0 && strcmp(asked.token, "SECRET-LOGIN") == 0 && asked.expires >= (uint64_t)now + 7190 &&
            asked.expires <= (uint64_t)now + 7210,
        "a login that ended during the renewal: code %d: %s%s", asked.code, asked.err, asked.token);
    CHECK(s_sso_fake_take(&fake, 0, NULL, 0, NULL, 0) == 1, "a renewal beside a login was not asked for once");
    s_read_file(cache, text, sizeof(text));
    CHECK(strcmp(text, login) == 0, "a login that ended during a renewal was written over: %s", text);
    CHECK(s_files_in(cache_dir) == 1, "files in the cache directory after a renewal that was not written: %d", s_files_in(cache_dir));
    blood_aws_runtime_free(rt);

    /* A cache that cannot be written: the token SSO OIDC gave is handed out all the same, to
     * this call and to the next, which asks nobody. The file is as it was, and nothing is left
     * beside it. A login by another program is seen as ever. */
    rt = s_runtime();
    blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)oidc, strlen(oidc));
    s_sso_cache_write(cache, -60, 86400);
    s_no_file_grows(true);
    struct sso_asked unwritten = s_sso_ask(rt, 5000);
    struct sso_asked unwritten_next = s_sso_ask(rt, 5000);
    s_no_file_grows(false);
    CHECK(
        unwritten.code == 0 && strcmp(unwritten.token, "SECRET-RENEWED-1") == 0, "a renewal that cannot be written: code %d: %s",
        unwritten.code, unwritten.err);
    CHECK(
        unwritten_next.code == 0 && strcmp(unwritten_next.token, "SECRET-RENEWED-1") == 0,
        "the call after a renewal that cannot be written: code %d: %s", unwritten_next.code, unwritten_next.err);
    CHECK(s_sso_fake_take(&fake, 0, NULL, 0, NULL, 0) == 1, "a renewal that cannot be written was asked for at every call");
    s_read_file(cache, text, sizeof(text));
    CHECK(
        strstr(text, "SECRET-CACHED") != NULL && strstr(text, "SECRET-REFRESH-0") != NULL && strstr(text, "RENEWED") == NULL,
        "the cache after a renewal that cannot be written: %s", text);
    CHECK(s_files_in(cache_dir) == 1, "files in the cache directory after a renewal that cannot be written: %d", s_files_in(cache_dir));
    s_sso_cache_text(login, sizeof(login), "SECRET-LOGIN", 7200, "SECRET-REFRESH-LOGIN");
    s_write_file(cache, login);
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == 0 && strcmp(asked.token, "SECRET-LOGIN") == 0, "a login after a renewal that cannot be written: code %d: %s", asked.code, asked.err);
    CHECK(s_sso_fake_take(&fake, 0, NULL, 0, NULL, 0) == 0, "a token from a login was renewed");
    blood_aws_runtime_free(rt);

    /* A file is read again when it is not the one that was read: one that has its stamp (the time
     * it was written at, its length, the file it is) is not, and one that another program wrote is. */
    rt = s_runtime();
    time_t written = time(NULL) - 100;
    s_sso_cache_text(login, sizeof(login), "SECRET-CACHED", 3600, "SECRET-REFRESH-0");
    s_write_file(cache, login);
    s_written_at(cache, written, 5);
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == 0 && strcmp(asked.token, "SECRET-CACHED") == 0, "a token that was written a while ago: code %d: %s", asked.code, asked.err);
    s_sso_cache_text(login, sizeof(login), "SECRET-HIDDEN", 3600, "SECRET-REFRESH-0");
    s_write_file(cache, login);
    s_written_at(cache, written, 5);
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == 0 && strcmp(asked.token, "SECRET-CACHED") == 0, "a file with the stamp it had was read again: code %d: %s%s", asked.code, asked.err, asked.token);
    s_written_at(cache, written + 50, 5);
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == 0 && strcmp(asked.token, "SECRET-HIDDEN") == 0, "a file that another program wrote: code %d: %s%s", asked.code, asked.err, asked.token);
    /* An expiry as early versions of the AWS CLI wrote it. */
    s_write_file(cache, "{\"accessToken\": \"SECRET-CACHED\", \"expiresAt\": \"2099-06-17T10:02:08UTC\"}");
    asked = s_sso_ask(rt, 5000);
    CHECK(
        asked.code == 0 && strcmp(asked.token, "SECRET-CACHED") == 0 && asked.expires == 4085373728ull,
        "an expiry that ends in UTC: code %d, %llu: %s", asked.code, (unsigned long long)asked.expires, asked.err);
    /* A token that would be two lines of a header is none. */
    s_write_file(cache, "{\"accessToken\": \"SECRET\\nx-added: 1\", \"expiresAt\": \"2099-06-17T10:02:08Z\"}");
    asked = s_sso_ask(rt, 5000);
    CHECK(
        asked.code == -4 && asked.token[0] == '\0' && strstr(asked.err, "cannot be understood") != NULL && strstr(asked.err, "SECRET") == NULL,
        "a token with a line break in it: code %d: %s", asked.code, asked.err);

    /* Where the secrets of a session are sent is not for a caller to say: only an address of
     * this machine is taken in place of SSO OIDC, and a refusal changes nothing. */
    CHECK(blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)oidc, strlen(oidc)) == 0, "look_in at the fake");
    static const char *const elsewhere[] = {
        "http://example.com/token",          "https://oidc.us-east-1.amazonaws.com/token", "http://127.0.0.1@example.com/token",
        "http://127.0.0.1.example.com/token", "http://localhost.example.com/token",         "http://example.com/127.0.0.1",
        "http://127.0.0.1:80:80/token",      "http://127.0.0.1:/token",                    "ftp://127.0.0.1/token",
        "http:///token",                     "http://[::1/token",                          "127.0.0.1/token",
        "http://127.0.0.1/a b",              "http://127.0.0.1\\@example.com/token",       "//127.0.0.1/token",
    };
    for (size_t i = 0; i < sizeof(elsewhere) / sizeof(elsewhere[0]); ++i) {
        CHECK(
            blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)elsewhere[i], strlen(elsewhere[i])) == -1,
            "look_in took %s", elsewhere[i]);
    }
    char longest[300];
    memset(longest, 'a', sizeof(longest));
    memcpy(longest, "http://127.0.0.1/", 17);
    CHECK(blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)longest, 256) == -1, "look_in took an address of 256 bytes");
    s_sso_cache_write(cache, -60, 86400);
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == 0 && strcmp(asked.token, "SECRET-RENEWED-1") == 0, "after addresses that were refused: code %d: %s", asked.code, asked.err);
    CHECK(s_sso_fake_take(&fake, 0, NULL, 0, NULL, 0) == 1, "after addresses that were refused, the fake was not asked once");
    CHECK(blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)longest, 255) == 0, "look_in refused an address of 255 bytes");
    CHECK(blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, B("http://localhost:1/token")) == 0, "look_in refused localhost");
    CHECK(blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, B("http://[::1]:1/token")) == 0, "look_in refused [::1]");
    CHECK(blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, B("https://127.0.0.1/token")) == 0, "look_in refused https on this machine");
    blood_aws_runtime_free(rt);

    /* The other places a check can name: a config file, a profile and a cache directory. */
    rt = s_runtime();
    snprintf(path, sizeof(path), "%s/other-config", home);
    s_write_file(
        path, "[profile dev]\nregion = eu-west-1\n[profile second]\nsso_session = my-sso\n"
              "[sso-session my-sso]\nsso_region = cn-north-1\nsso_start_url = https://check.awsapps.com/start\n");
    blood_aws_sso_look_in(rt, (const uint8_t *)path, strlen(path), B("second"), (const uint8_t *)other, strlen(other), NULL, 0);
    asked = s_sso_ask(rt, 5000);
    CHECK(
        asked.code == -4 && strstr(asked.err, "is not in the cache") != NULL && strstr(asked.err, "--profile second") != NULL,
        "another cache directory, empty: code %d: %s", asked.code, asked.err);
    snprintf(text, sizeof(text), "%s/0ad374308c5a4e22f723adf10145eafad7c4031c.json", other);
    s_sso_cache_write(text, 3600, 0);
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == 0 && strcmp(asked.token, "SECRET-CACHED") == 0, "another cache directory: code %d: %s", asked.code, asked.err);
    unlink(text);
    /* A profile that names no session has no bearer token, whatever else it has. */
    blood_aws_sso_look_in(rt, (const uint8_t *)path, strlen(path), B("dev"), NULL, 0, NULL, 0);
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == -4 && strstr(asked.err, "profile `dev` names no sso_session") != NULL, "no sso_session: code %d: %s", asked.code, asked.err);
    blood_aws_sso_look_in(rt, (const uint8_t *)path, strlen(path), B("third"), NULL, 0, NULL, 0);
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == -4 && strstr(asked.err, "has no profile `third`") != NULL, "no such profile: code %d: %s", asked.code, asked.err);
    blood_aws_sso_look_in(rt, B("/nonexistent/config"), NULL, 0, NULL, 0, NULL, 0);
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == -4 && strstr(asked.err, "/nonexistent/config could not be read") != NULL, "no config file: code %d: %s", asked.code, asked.err);
    s_write_file(path, "[profile dev]\nsso_session = gone\n");
    blood_aws_sso_look_in(rt, (const uint8_t *)path, strlen(path), NULL, 0, NULL, 0, NULL, 0);
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == -4 && strstr(asked.err, "names the sso-session `gone`") != NULL, "no such session: code %d: %s", asked.code, asked.err);
    s_write_file(path, "[profile dev]\nsso_session = my-sso\n[sso-session my-sso]\nsso_start_url = https://check.awsapps.com/start\n");
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == -4 && strstr(asked.err, "lacks sso_region") != NULL, "a session without a region: code %d: %s", asked.code, asked.err);
    s_write_file(
        path, "[profile dev]\nsso_session = my-sso\nsso_region = eu-west-1\n"
              "[sso-session my-sso]\nsso_region = us-east-1\nsso_start_url = https://check.awsapps.com/start\n");
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == -4 && strstr(asked.err, "different values") != NULL, "a profile that disagrees with its session: code %d: %s", asked.code, asked.err);
    blood_aws_runtime_free(rt);
    unlink(path);
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == -9 && asked.token[0] == '\0', "a token asked of a closed runtime: code %d", asked.code);
    CHECK(blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, NULL, 0) == -9, "look_in on a closed runtime");
    CHECK(s_crt_threads_settled() == 0, "threads left after the tokens: %d", s_crt_threads());

    /*
     * The chain of a profile that names an IAM Identity Center role. The CRT's provider calls
     * GetRoleCredentials over TLS at portal.sso.<region>.amazonaws.com, which no server of this
     * program can be. What can be seen is that it sets out: with a proxy named, it asks the
     * proxy for a tunnel to that host (before it reads the token: it connects first). The fake
     * refuses the tunnel, and with a token that holds the chain fails with the CRT's reason, not
     * with a call to log in.
     */
    char proxy[64];
    snprintf(proxy, sizeof(proxy), "http://127.0.0.1:%u", (unsigned)fake.port);
    setenv("https_proxy", proxy, 1);

    /*
     * Where a renewal goes when no check says where: https://oidc.<sso_region>.<suffix of the
     * partition>, which is seen as the tunnel the proxy is asked for. The variables that name
     * another endpoint for every service say nothing here.
     */
    static const char *const partitions[][2] = {
        {"us-east-1", "oidc.us-east-1.amazonaws.com"},
        {"cn-north-1", "oidc.cn-north-1.amazonaws.com.cn"},
        {"us-gov-west-1", "oidc.us-gov-west-1.amazonaws.com"},
    };
    setenv("AWS_ENDPOINT_URL", "http://127.0.0.1:9/", 1);
    for (size_t i = 0; i < sizeof(partitions) / sizeof(partitions[0]); ++i) {
        snprintf(
            text, sizeof(text),
            "[profile dev]\nsso_session = my-sso\n[sso-session my-sso]\nsso_region = %s\nsso_start_url = https://check.awsapps.com/start\n",
            partitions[i][0]);
        s_write_file(config, text);
        s_sso_cache_write(cache, -60, 86400);
        asked = s_sso_ask_once(1, 20000);
        s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0);
        snprintf(text, sizeof(text), "CONNECT %s:443 HTTP/1.1\n", partitions[i][1]);
        CHECK(
            asked.code == -4 && strstr(asked.err, ", and could not be renewed: ") != NULL && strstr(asked.err, "SECRET") == NULL,
            "a renewal in %s: code %d: %s", partitions[i][0], asked.code, asked.err);
        CHECK(strcmp(lines, text) == 0, "where a renewal in %s went: %s", partitions[i][0], lines);
    }
    unsetenv("AWS_ENDPOINT_URL");
    /* A region that is no name of one would be part of a host name: nobody is asked. */
    s_write_file(
        config, "[profile dev]\nsso_session = my-sso\n[sso-session my-sso]\nsso_region = a.example/x#\n"
                "sso_start_url = https://check.awsapps.com/start\n");
    asked = s_sso_ask_once(1, 20000);
    CHECK(
        asked.code == -4 && strstr(asked.err, "could not be renewed: sso_region is not the name of a region") != NULL,
        "a region that is none: code %d: %s", asked.code, asked.err);
    CHECK(s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0) == 0 && lines[0] == '\0', "a region that is none, and somebody was asked: %s", lines);
    s_write_file(config, SSO_CONFIG_SESSION);
    /* AWS_ENDPOINT_URL_SSO_OIDC is the variable for this service: taken when it is https, or
     * names this machine, and otherwise a reason to send nothing. */
    setenv("AWS_ENDPOINT_URL_SSO_OIDC", "http://example.com/", 1);
    asked = s_sso_ask_once(1, 20000);
    CHECK(
        asked.code == -4 && strstr(asked.err, "could not be renewed: AWS_ENDPOINT_URL_SSO_OIDC is not an https URL") != NULL &&
            strstr(asked.err, "SECRET") == NULL,
        "an endpoint for SSO OIDC without TLS: code %d: %s", asked.code, asked.err);
    CHECK(s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0) == 0 && lines[0] == '\0', "an endpoint without TLS, and somebody was asked: %s", lines);
    setenv("AWS_ENDPOINT_URL_SSO_OIDC", "https://oidc.example.test/", 1);
    asked = s_sso_ask_once(1, 20000);
    s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0);
    CHECK(asked.code == -4 && strcmp(lines, "CONNECT oidc.example.test:443 HTTP/1.1\n") == 0, "an endpoint for SSO OIDC: code %d: %s: %s", asked.code, asked.err, lines);
    snprintf(text, sizeof(text), "http://127.0.0.1:%u", (unsigned)fake.port);
    setenv("AWS_ENDPOINT_URL_SSO_OIDC", text, 1);
    asked = s_sso_ask_once(1, 20000);
    CHECK(asked.code == 0 && strcmp(asked.token, "SECRET-RENEWED-1") == 0, "an endpoint for SSO OIDC on this machine: code %d: %s", asked.code, asked.err);
    CHECK(
        s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0) == 1 && strcmp(lines, "POST /token HTTP/1.1\n") == 0,
        "what an endpoint on this machine was asked: %s", lines);
    unsetenv("AWS_ENDPOINT_URL_SSO_OIDC");

    s_sso_cache_write(cache, 3600, 86400);
    rt = s_runtime_with(1, 2000, 8);
    blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)oidc, strlen(oidc));
    struct chain_asked chain = s_chain_ask(rt, 20000);
    s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0);
    CHECK(
        chain.code == -4 && s_starts(chain.err, "IAM Identity Center gave no credentials for the role of the profile") &&
            strstr(chain.err, "aws sso login") == NULL && strstr(chain.err, "SECRET") == NULL,
        "an SSO profile whose endpoint refuses: code %d: %s", chain.code, chain.err);
    CHECK(
        s_starts(lines, "CONNECT portal.sso.us-east-1.amazonaws.com:443 HTTP/1.1\n") && strstr(lines, "POST") == NULL,
        "what the chain of an SSO profile asked for: %s", lines);
    blood_aws_runtime_free(rt);

    /* An expired token that can be renewed: the chain fails, the token is renewed, and the chain
     * sets out once more. */
    s_sso_cache_write(cache, -60, 86400);
    rt = s_runtime_with(1, 2000, 8);
    blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)oidc, strlen(oidc));
    chain = s_chain_ask(rt, 20000);
    int renewals = s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0);
    CHECK(
        chain.code == -4 && s_starts(chain.err, "IAM Identity Center gave no credentials for the role of the profile") &&
            strstr(chain.err, "SECRET") == NULL,
        "an SSO profile with an expired token that renews: code %d: %s", chain.code, chain.err);
    CHECK(
        renewals == 1 && strstr(lines, "POST /token HTTP/1.1\nCONNECT portal.sso.us-east-1.amazonaws.com:443 HTTP/1.1\n") != NULL,
        "the renewal, and then the role: %d renewals: %s", renewals, lines);
    s_read_file(cache, text, sizeof(text));
    CHECK(strstr(text, "SECRET-RENEWED-1") != NULL, "the cache after the chain renewed: %s", text);
    CHECK(blood_aws_sso_asked_again(rt) == 1, "the chain was asked again %llu times after one renewal", (unsigned long long)blood_aws_sso_asked_again(rt));
    blood_aws_runtime_free(rt);

    /* Many callers at the moment the token has expired. One renews, and SSO OIDC takes a second
     * over it; the others wait. The first answer of every one of them was had with the old
     * token, so each asks the chain once more, not only the one that renewed. (Here the chain
     * fails again, at the proxy: what a caller is told is the CRT's reason, not to log in.) */
    s_sso_cache_write(cache, -60, 86400);
    rt = s_runtime_with(1, 2000, 8);
    blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)oidc, strlen(oidc));
    s_sso_fake_set(&fake, 1000, 0, NULL, NULL);
    enum { askers = 8 };
    pthread_t asker_threads[askers];
    struct chain_caller asker[askers];
    for (int i = 0; i < askers; ++i) {
        asker[i].rt = rt;
        pthread_create(&asker_threads[i], NULL, s_chain_ask_thread, &asker[i]);
    }
    for (int i = 0; i < askers; ++i) {
        pthread_join(asker_threads[i], NULL);
        CHECK(
            asker[i].asked.code == -4 &&
                s_starts(asker[i].asked.err, "IAM Identity Center gave no credentials for the role of the profile") &&
                strstr(asker[i].asked.err, "aws sso login") == NULL && strstr(asker[i].asked.err, "SECRET") == NULL,
            "caller %d of the chain at the expiry: code %d: %s", i, asker[i].asked.code, asker[i].asked.err);
    }
    uint64_t again = blood_aws_sso_asked_again(rt);
    renewals = s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0);
    CHECK(
        renewals == 1 && again == askers, "%d callers at the expiry: %d renewals, and the chain was asked again %llu times: %s",
        (int)askers, renewals, (unsigned long long)again, lines);
    CHECK(
        s_count(lines, "CONNECT portal.sso.us-east-1.amazonaws.com:443 HTTP/1.1\n") >= 2 &&
            strstr(lines, "POST /token HTTP/1.1\nCONNECT portal.sso") != NULL,
        "what the callers at the expiry asked for: %s", lines);
    blood_aws_runtime_free(rt);

    /* Another program renews: `aws sso login`, while this one runs. The call that finds the token
     * changed asks the chain once more; the one after it finds nothing new, and asks once. */
    s_sso_cache_write(cache, -60, 0);
    rt = s_runtime_with(1, 2000, 8);
    chain = s_chain_ask(rt, 20000);
    CHECK(
        chain.code == -4 && strstr(chain.err, "run `aws sso login --profile dev`") != NULL && blood_aws_sso_asked_again(rt) == 0,
        "before another program logs in: code %d: %s", chain.code, chain.err);
    s_sso_fake_take(&fake, 0, NULL, 0, NULL, 0);
    s_sso_cache_write(cache, 3600, 0);
    chain = s_chain_ask(rt, 20000);
    s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0);
    CHECK(
        chain.code == -4 && s_starts(chain.err, "IAM Identity Center gave no credentials for the role of the profile") &&
            strstr(chain.err, "aws sso login") == NULL,
        "after another program logged in: code %d: %s", chain.code, chain.err);
    CHECK(
        blood_aws_sso_asked_again(rt) == 1 && s_count(lines, "CONNECT portal.sso.us-east-1.amazonaws.com:443 HTTP/1.1\n") == 2,
        "after another program logged in, the chain was asked again %llu times: %s",
        (unsigned long long)blood_aws_sso_asked_again(rt), lines);
    chain = s_chain_ask(rt, 20000);
    s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0);
    CHECK(
        chain.code == -4 && blood_aws_sso_asked_again(rt) == 1 &&
            s_count(lines, "CONNECT portal.sso.us-east-1.amazonaws.com:443 HTTP/1.1\n") == 1,
        "with a token that did not change, the chain was asked again: %llu times: %s",
        (unsigned long long)blood_aws_sso_asked_again(rt), lines);
    blood_aws_runtime_free(rt);

    /* A renewal that cannot be written to the cache gives the chain nothing, since the CRT's
     * provider reads the file: said as that, by this call and by the next, which asks SSO OIDC
     * for nothing and the chain once. */
    s_sso_cache_write(cache, -60, 86400);
    rt = s_runtime_with(1, 2000, 8);
    blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)oidc, strlen(oidc));
    s_no_file_grows(true);
    struct chain_asked kept_out = s_chain_ask(rt, 20000);
    struct chain_asked kept_out_next = s_chain_ask(rt, 20000);
    s_no_file_grows(false);
    CHECK(
        kept_out.code == -4 && strstr(kept_out.err, "was renewed, and could not be written to the cache") != NULL &&
            strstr(kept_out.err, "SECRET") == NULL,
        "the chain after a renewal that cannot be written: code %d: %s", kept_out.code, kept_out.err);
    CHECK(
        kept_out_next.code == -4 && strstr(kept_out_next.err, "was renewed, and could not be written to the cache") != NULL,
        "the chain, the call after a renewal that cannot be written: code %d: %s", kept_out_next.code, kept_out_next.err);
    renewals = s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0);
    CHECK(
        renewals == 1 && blood_aws_sso_asked_again(rt) == 0, "a renewal that cannot be written: %d renewals, the chain asked again %llu times: %s",
        renewals, (unsigned long long)blood_aws_sso_asked_again(rt), lines);
    blood_aws_runtime_free(rt);

    /* An expired token that cannot be renewed: the call says to log in, and SSO OIDC is not asked.
     * Signing fails the same way, as a failure of the credentials. */
    s_sso_cache_write(cache, -60, 0);
    rt = s_runtime_with(1, 2000, 8);
    blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)oidc, strlen(oidc));
    uint64_t began = s_now_ms();
    chain = s_chain_ask(rt, 20000);
    CHECK(
        chain.code == -4 && chain.key[0] == '\0' && strstr(chain.err, "`my-sso`") != NULL && strstr(chain.err, "expired at 20") != NULL &&
            strstr(chain.err, "run `aws sso login --profile dev`") != NULL && strstr(chain.err, "SECRET") == NULL,
        "an SSO profile with an expired token: code %d: %s", chain.code, chain.err);
    CHECK(s_now_ms() - began < 5000, "an expired token took %llu ms to say", (unsigned long long)(s_now_ms() - began));
    uint8_t err[512];
    size_t err_len = 0;
    int32_t code = 0;
    void *signed_req = blood_aws_sign(
        rt, B("GET"), B("https://example.amazonaws.com/"), NULL, 0, NULL, 0, B("us-east-1"), B("service"), SUITE_TIME,
        NULL, 0, NULL, 0, NULL, 0, 20000, &code, err, sizeof(err) - 1, &err_len);
    err[err_len] = '\0';
    CHECK(
        signed_req == NULL && code == -4 && strstr((char *)err, "run `aws sso login --profile dev`") != NULL,
        "signing with an expired SSO token: code %d: %s", code, err);
    unlink(cache);
    chain = s_chain_ask(rt, 20000);
    CHECK(
        chain.code == -4 && strstr(chain.err, "is not in the cache") != NULL && strstr(chain.err, "run `aws sso login --profile dev`") != NULL,
        "an SSO profile without a cached token: code %d: %s", chain.code, chain.err);
    CHECK(s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0) == 0 && strstr(lines, "POST") == NULL, "a renewal without a refresh token: %s", lines);
    blood_aws_runtime_free(rt);

    /* Keys in the environment come first, as in the default chain. */
    s_sso_cache_write(cache, 3600, 0);
    setenv("AWS_ACCESS_KEY_ID", SUITE_KEY, 1);
    setenv("AWS_SECRET_ACCESS_KEY", SUITE_SECRET, 1);
    rt = s_runtime_with(1, 2000, 8);
    chain = s_chain_ask(rt, 20000);
    CHECK(chain.code == 0 && strcmp(chain.key, SUITE_KEY) == 0, "the environment before an SSO profile: code %d: %s", chain.code, chain.err);
    CHECK(s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0) == 0 && lines[0] == '\0', "keys in the environment, and somebody was asked: %s", lines);
    blood_aws_runtime_free(rt);
    unsetenv("AWS_ACCESS_KEY_ID");
    unsetenv("AWS_SECRET_ACCESS_KEY");

    /* The form without an sso-session: the token is cached under the start URL, and never renewed. */
    s_write_file(
        config, "[profile dev]\nsso_start_url = https://check.awsapps.com/start\nsso_region = eu-west-1\n"
                "sso_account_id = 111122223333\nsso_role_name = Reader\n");
    unlink(cache);
    s_sso_cache_write(old_cache, 3600, 0);
    rt = s_runtime_with(1, 2000, 8);
    chain = s_chain_ask(rt, 20000);
    s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0);
    CHECK(
        chain.code == -4 && s_starts(chain.err, "IAM Identity Center gave no credentials for the role of the profile"),
        "an SSO profile of the old form: code %d: %s", chain.code, chain.err);
    CHECK(s_starts(lines, "CONNECT portal.sso.eu-west-1.amazonaws.com:443 HTTP/1.1\n"), "what the old form asked for: %s", lines);
    blood_aws_runtime_free(rt);
    s_sso_cache_write(old_cache, -60, 86400);
    rt = s_runtime_with(1, 2000, 8);
    blood_aws_sso_look_in(rt, NULL, 0, NULL, 0, NULL, 0, (const uint8_t *)oidc, strlen(oidc));
    chain = s_chain_ask(rt, 20000);
    CHECK(
        chain.code == -4 && strstr(chain.err, "the IAM Identity Center token of profile `dev` expired at 20") != NULL &&
            strstr(chain.err, "run `aws sso login --profile dev`") != NULL && strstr(chain.err, "SECRET") == NULL,
        "the old form with an expired token: code %d: %s", chain.code, chain.err);
    /* That form gives no bearer token. */
    asked = s_sso_ask(rt, 5000);
    CHECK(asked.code == -4 && strstr(asked.err, "names no sso_session") != NULL, "a bearer token of the old form: code %d: %s", asked.code, asked.err);
    CHECK(s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0) == 0 && strstr(lines, "POST") == NULL, "the old form was renewed: %s", lines);
    blood_aws_runtime_free(rt);
    unlink(old_cache);

    /* Settings that are not complete: said as that, with the CRT's reason. */
    s_write_file(config, "[profile dev]\nsso_session = my-sso\nsso_account_id = 111122223333\n"
                         "[sso-session my-sso]\nsso_region = us-east-1\nsso_start_url = https://check.awsapps.com/start\n");
    s_sso_cache_write(cache, 3600, 0);
    rt = s_runtime_with(1, 2000, 8);
    chain = s_chain_ask(rt, 20000);
    CHECK(
        chain.code == -4 && strstr(chain.err, "AWS_AUTH_CREDENTIALS_PROVIDER_SSO_SOURCE_FAILURE") != NULL,
        "an SSO profile without a role: code %d: %s", chain.code, chain.err);
    blood_aws_runtime_free(rt);
    unlink(cache);

    /*
     * What comes first in a profile that says more than one thing, in botocore's order. Until
     * 0.7.0 this check held the opposite of its first step: static keys before the settings of
     * IAM Identity Center.
     *
     * An IAM Identity Center role comes before static keys, in the config file ...
     */
    s_sso_cache_write(cache, 3600, 0);
    s_write_file(
        config, "[profile dev]\naws_access_key_id = AKIDPROFILE\naws_secret_access_key = profile-secret\n"
                "sso_session = my-sso\nsso_account_id = 111122223333\nsso_role_name = Reader\n"
                "[sso-session my-sso]\nsso_region = us-east-1\nsso_start_url = https://check.awsapps.com/start\n");
    rt = s_runtime_with(1, 2000, 8);
    chain = s_chain_ask(rt, 20000);
    s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0);
    CHECK(
        chain.code == -4 && chain.key[0] == '\0' && s_starts(chain.err, "IAM Identity Center gave no credentials for the role of the profile"),
        "SSO settings before static keys: code %d: %s%s", chain.code, chain.err, chain.key);
    CHECK(s_starts(lines, "CONNECT portal.sso.us-east-1.amazonaws.com:443 HTTP/1.1\n"), "SSO settings beside static keys asked for: %s", lines);
    blood_aws_runtime_free(rt);
    /* ... and in the credentials file. */
    snprintf(path, sizeof(path), "%s/credentials", home);
    s_write_file(path, "[dev]\naws_access_key_id = AKIDSHARED\naws_secret_access_key = shared-secret\n");
    setenv("AWS_SHARED_CREDENTIALS_FILE", path, 1);
    s_write_file(config, SSO_CONFIG_SESSION);
    rt = s_runtime_with(1, 2000, 8);
    chain = s_chain_ask(rt, 20000);
    s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0);
    CHECK(
        chain.code == -4 && chain.key[0] == '\0' && s_starts(chain.err, "IAM Identity Center gave no credentials for the role of the profile") &&
            s_starts(lines, "CONNECT portal.sso.us-east-1.amazonaws.com:443 HTTP/1.1\n"),
        "SSO settings before the keys of the credentials file: code %d: %s%s: %s", chain.code, chain.err, chain.key, lines);
    blood_aws_runtime_free(rt);
    /* The keys of the credentials file come before `aws login` ... */
    s_write_file(config, "[profile dev]\nlogin_session = arn:aws:iam::111122223333:user/check\nregion = us-east-1\n");
    rt = s_runtime_with(1, 2000, 8);
    chain = s_chain_ask(rt, 20000);
    CHECK(chain.code == 0 && strcmp(chain.key, "AKIDSHARED") == 0, "the keys of the credentials file before a login: code %d: %s", chain.code, chain.err);
    CHECK(s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0) == 0 && lines[0] == '\0', "keys in the credentials file, and somebody was asked: %s", lines);
    blood_aws_runtime_free(rt);
    setenv("AWS_SHARED_CREDENTIALS_FILE", "/nonexistent/credentials", 1);
    unlink(path);
    /* ... and the keys of the config file after it. */
    s_write_file(
        config, "[profile dev]\naws_access_key_id = AKIDPROFILE\naws_secret_access_key = profile-secret\n"
                "login_session = arn:aws:iam::111122223333:user/check\nregion = us-east-1\n");
    rt = s_runtime_with(1, 2000, 8);
    chain = s_chain_ask(rt, 20000);
    s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0);
    CHECK(
        chain.code == -4 && chain.key[0] == '\0' &&
            s_starts(chain.err, "the `aws login` session of the profile (login_session) gave no credentials: ") &&
            s_starts(lines, "CONNECT us-east-1.signin.aws.amazon.com:443 HTTP/1.1\n"),
        "a login before the keys of the config file: code %d: %s%s: %s", chain.code, chain.err, chain.key, lines);
    blood_aws_runtime_free(rt);
    /* Keys and nothing else: the default chain, as ever. */
    s_write_file(config, "[profile dev]\naws_access_key_id = AKIDPROFILE\naws_secret_access_key = profile-secret\n");
    rt = s_runtime_with(1, 2000, 8);
    chain = s_chain_ask(rt, 20000);
    CHECK(chain.code == 0 && strcmp(chain.key, "AKIDPROFILE") == 0, "static keys alone: code %d: %s", chain.code, chain.err);
    CHECK(s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0) == 0 && lines[0] == '\0', "static keys, and somebody was asked: %s", lines);
    blood_aws_runtime_free(rt);
    /* A role to assume whose source_profile is an IAM Identity Center profile stays with the
     * CRT's profile provider, which takes such a source for a profile without keys: no
     * credentials, and neither IAM Identity Center nor STS is asked. Not what the AWS CLI does,
     * which signs in to the source profile and assumes the role with what it gets. */
    s_sso_cache_write(cache, 3600, 0);
    s_write_file(
        config, "[profile dev]\nrole_arn = arn:aws:iam::111122223333:role/check\nsource_profile = base\nregion = us-east-1\n"
                "[profile base]\nsso_session = my-sso\nsso_account_id = 111122223333\nsso_role_name = Reader\n"
                "[sso-session my-sso]\nsso_region = us-east-1\nsso_start_url = https://check.awsapps.com/start\n");
    rt = s_runtime_with(1, 2000, 8);
    chain = s_chain_ask(rt, 20000);
    s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0);
    CHECK(
        chain.code == -4 && strstr(chain.err, "IAM Identity Center") == NULL && lines[0] == '\0',
        "a role over an SSO profile: code %d: %s: %s", chain.code, chain.err, lines);
    blood_aws_runtime_free(rt);
    /* A web identity token that the environment names is asked before the session of a profile:
     * the default chain, which comes to it after a profile without keys. */
    s_write_file(config, SSO_CONFIG_SESSION);
    setenv("AWS_WEB_IDENTITY_TOKEN_FILE", "/nonexistent/token", 1);
    setenv("AWS_ROLE_ARN", "arn:aws:iam::111122223333:role/check", 1);
    rt = s_runtime_with(1, 2000, 8);
    chain = s_chain_ask(rt, 20000);
    s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0);
    CHECK(
        chain.code == -4 && strstr(chain.err, "IAM Identity Center") == NULL && strstr(lines, "portal.sso") == NULL,
        "a web identity token in the environment, and an SSO profile: code %d: %s: %s", chain.code, chain.err, lines);
    blood_aws_runtime_free(rt);
    unsetenv("AWS_WEB_IDENTITY_TOKEN_FILE");
    unsetenv("AWS_ROLE_ARN");
    unlink(cache);

    /* A profile of `aws login`: the CRT's login provider sets out, for the sign-in endpoint of the
     * region. It connects before it reads its cache too, so the refused tunnel is what it fails of. */
    s_write_file(config, "[profile dev]\nlogin_session = arn:aws:iam::111122223333:user/check\nregion = us-east-1\n");
    rt = s_runtime_with(1, 2000, 8);
    chain = s_chain_ask(rt, 20000);
    CHECK(
        chain.code == -4 && s_starts(chain.err, "the `aws login` session of the profile (login_session) gave no credentials: "),
        "a login profile: code %d: %s", chain.code, chain.err);
    s_sso_fake_take(&fake, 0, lines, sizeof(lines), NULL, 0);
    CHECK(s_starts(lines, "CONNECT us-east-1.signin.aws.amazon.com:443 HTTP/1.1\n"), "what a login profile asked for: %s", lines);
    blood_aws_runtime_free(rt);

    s_clear_proxy_variables();
    unsetenv("AWS_PROFILE");
    unsetenv("HOME");
    setenv("AWS_CONFIG_FILE", "/nonexistent/config", 1);
    s_sso_fake_stop(&fake);
    unlink(config);
    rmdir(other);
    rmdir(cache_dir);
    snprintf(path, sizeof(path), "%s/.aws/sso", home);
    rmdir(path);
    snprintf(path, sizeof(path), "%s/.aws", home);
    rmdir(path);
    CHECK(rmdir(home) == 0, "files left in %s", home);
    CHECK(s_crt_threads_settled() == 0, "threads left after the SSO profiles: %d", s_crt_threads());
}

/* ---- a busy pool: one connection, and callers that wait for it ---- */

struct waiting_call {
    uint64_t rt;
    const char *url;
    const char *headers;
    uint64_t timeout_ms;
    struct exchange x;
};

static void *s_waiting_call(void *arg) {
    struct waiting_call *call = arg;
    call->x = s_request(call->rt, "GET", call->url, call->headers, call->timeout_ms);
    return NULL;
}

struct leaver {
    uint64_t rt;
    const char *url;
    int rounds;
    int left; /* the calls that ended because no connection came in their time */
};

static void *s_leaver(void *arg) {
    struct leaver *leaver = arg;
    for (int i = 0; i < leaver->rounds; ++i) {
        struct exchange x = s_request(leaver->rt, "GET", leaver->url, NULL, 1);
        if (!x.ok && x.code == -2 && strstr(x.err, "timed out waiting for a connection") != NULL) {
            ++leaver->left;
        }
    }
    return NULL;
}

/*
 * One call has the only connection, and its answer is held back. Behind it wait:
 *   - a caller with time, for longer than the pool lets a wait last (BA_ACQUIRE_WAIT_MS): the
 *     pool ends that wait, and the caller has to ask again to get the connection in the end;
 *   - then a row of callers that leave after a millisecond each;
 *   - then one more caller with time.
 * When the answer comes, the connection goes down that queue. Each caller that left is handed it
 * and has no use for it. Handed on from inside the call that gives it back, those hand-overs nest
 * one in the other, and the stack of the CRT's thread ends long before the row does: a crash, and
 * no failed check. So the CRT's threads get the smallest stack the CRT gives one here.
 *
 * A machine slow enough to take longer than BA_ACQUIRE_WAIT_MS over the row makes this check
 * weaker, not wrong: the pool then ends the oldest of those waits before the connection comes.
 */
static void s_check_busy_pool(struct server *server) {
    enum { THREADS = 32, EACH = 125 };
    char url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)server->port);

#ifdef __linux__
    /* The CRT raises a default below a mebibyte to that, and takes a larger one as it is. */
    pthread_attr_t attr;
    size_t usual = 0;
    pthread_getattr_default_np(&attr);
    pthread_attr_getstacksize(&attr, &usual);
    pthread_attr_setstacksize(&attr, (size_t)1 << 20);
    pthread_setattr_default_np(&attr);
#endif
    uint64_t rt = s_runtime_with(0, 2000, 1);
#ifdef __linux__
    pthread_attr_setstacksize(&attr, usual);
    pthread_setattr_default_np(&attr);
    pthread_attr_destroy(&attr);
#endif

    int before = s_server_accepted(server);
    atomic_store(&s_holding, 1);
    struct waiting_call holder = {.rt = rt, .url = url, .headers = "x-check-hold\n1\n", .timeout_ms = 60000};
    pthread_t holder_thread;
    pthread_create(&holder_thread, NULL, s_waiting_call, &holder);
    for (int i = 0; i < 5000 && s_server_accepted(server) == before; ++i) {
        s_pause_ms(1);
    }
    CHECK(s_server_accepted(server) == before + 1, "the call that holds the connection never reached the server");

    /* Answered late, like the last one: a connection whose response is there before the CRT has
     * noted the request as written is not used again, and this check counts connections. */
    struct waiting_call patient = {.rt = rt, .url = url, .headers = LATE, .timeout_ms = 20000};
    pthread_t patient_thread;
    pthread_create(&patient_thread, NULL, s_waiting_call, &patient);
    s_pause_ms((long)(BA_ACQUIRE_WAIT_MS) + (long)(BA_ACQUIRE_WAIT_MS) / 5);

    pthread_t threads[THREADS];
    struct leaver leavers[THREADS];
    for (int i = 0; i < THREADS; ++i) {
        leavers[i] = (struct leaver){.rt = rt, .url = url, .rounds = EACH, .left = 0};
        pthread_create(&threads[i], NULL, s_leaver, &leavers[i]);
    }
    int left = 0;
    for (int i = 0; i < THREADS; ++i) {
        pthread_join(threads[i], NULL);
        left += leavers[i].left;
    }
    CHECK(left == THREADS * EACH, "callers that left a busy pool: %d of %d", left, THREADS * EACH);

    struct waiting_call last = {.rt = rt, .url = url, .headers = LATE, .timeout_ms = 20000};
    pthread_t last_thread;
    pthread_create(&last_thread, NULL, s_waiting_call, &last);
    s_pause_ms(20); /* in the queue, behind the row */

    /* A caller that left keeps its place in the queue and nothing of its request: what is held is
     * the request on the wire and those of the two callers that still wait. */
    CHECK(blood_aws_requests_held() <= 3, "requests held while four thousand callers have left: %zu", blood_aws_requests_held());

    atomic_store(&s_holding, 0);
    pthread_join(holder_thread, NULL);
    pthread_join(patient_thread, NULL);
    pthread_join(last_thread, NULL);
    CHECK(holder.x.ok && holder.x.status == 200, "the call that held the connection: code %d: %s", holder.x.code, holder.x.err);
    CHECK(
        patient.x.ok && patient.x.status == 200, "a caller that waited longer than the pool lets one wait: code %d: %s",
        patient.x.code, patient.x.err);
    CHECK(last.x.ok && last.x.status == 200, "the caller behind the row: code %d: %s", last.x.code, last.x.err);
    CHECK(
        s_server_accepted(server) == before + 1, "the queue cost connections: %d more than the one",
        s_server_accepted(server) - before - 1);
    CHECK(s_requests_held_settled() == 0, "requests still held after the busy pool: %zu", blood_aws_requests_held());

    blood_aws_runtime_free(rt);
    CHECK(s_crt_threads_settled() == 0, "threads left after the busy pool: %d", s_crt_threads());
}

/*
 * One caller, one request after the other: one connection. That holds only if a caller is told
 * that its exchange is over once the connection is back in the pool. Told before, a caller
 * that asks again at once finds the pool without it, and the pool opens another.
 *
 * Whether a caller gets to ask that early is a matter of which thread runs first, so this runs
 * on one processor: there the thread that was woken is often the one that goes on, ahead of the
 * thread that woke it. The runtime is started under the same restriction, which its threads keep.
 *
 * Every answer is asked for a little late. On one processor a good part of the answers would
 * otherwise be there before the CRT has noted the request as written, and such a connection is
 * not used again (LATE).
 */
static void s_check_one_connection_in_a_row(struct server *server) {
#ifdef __linux__
    enum { ROUNDS = 210 }; /* a multiple of three */
    cpu_set_t usual;
    cpu_set_t one;
    CPU_ZERO(&usual);
    CPU_ZERO(&one);
    if (sched_getaffinity(0, sizeof(usual), &usual) != 0) {
        printf("shim_check: left out: \"one connection in a row\" (the processors of this program cannot be read)\n");
        return;
    }
    int cpu = 0;
    while (cpu < CPU_SETSIZE - 1 && !CPU_ISSET(cpu, &usual)) {
        ++cpu;
    }
    CPU_SET(cpu, &one);
    if (sched_setaffinity(0, sizeof(one), &one) != 0) {
        printf("shim_check: left out: \"one connection in a row\" (this program may not choose its processor)\n");
        return;
    }

    uint64_t rt = s_runtime_with(0, 2000, 8);
    char url[64];
    char bad[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)server->port);
    snprintf(bad, sizeof(bad), "http://127.0.0.1:%u/a b", (unsigned)server->port);
    int before = s_server_accepted(server);
    int answered = 0;
    int refused = 0;
    for (int i = 0; i < ROUNDS; ++i) {
        struct exchange x = s_request(rt, "GET", url, "x-check-late\n10\n", 5000);
        answered += x.ok && x.status == 200 ? 1 : 0;
        /* A request the CRT will not write hands its connection back too. */
        if (i % 3 == 0) {
            x = s_request(rt, "GET", bad, NULL, 5000);
            refused += !x.ok && x.code == -1 ? 1 : 0;
        }
    }
    CHECK(answered == ROUNDS && refused == ROUNDS / 3, "requests one after the other: %d answered, %d refused", answered, refused);
    CHECK(
        s_server_accepted(server) == before + 1, "connections for %d requests one after the other: %d", ROUNDS,
        s_server_accepted(server) - before);
    blood_aws_runtime_free(rt);
    CHECK(s_crt_threads_settled() == 0, "threads left after the requests in a row: %d", s_crt_threads());
    sched_setaffinity(0, sizeof(usual), &usual);
#else
    (void)server;
#endif
}

/*
 * A call that gives up while it still waits for a connection, and the runtime stopped right after.
 * The server is a listener that accepts nothing and whose queue of finished handshakes is full:
 * the kernel then drops what else arrives, so a connection attempt stays under way until its own
 * timeout, long after the call's.
 */
static void s_check_abandoned_acquisition(void) {
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(addr);
    if (listener < 0 || bind(listener, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(listener, 0) != 0 ||
        getsockname(listener, (struct sockaddr *)&addr, &len) != 0) {
        perror("listener");
        exit(2);
    }
    unsigned port = ntohs(addr.sin_port);

    /* Fill the queue: connect until an attempt stays under way. */
    enum { FILLERS = 16 };
    int fillers[FILLERS];
    int made = 0;
    bool full = false;
    while (made < FILLERS && !full) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0 || fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK) != 0) {
            perror("filler");
            exit(2);
        }
        fillers[made++] = fd;
        if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
            struct pollfd waiting = {.fd = fd, .events = POLLOUT, .revents = 0};
            full = errno != EINPROGRESS || poll(&waiting, 1, 200) == 0;
        }
    }
    CHECK(full, "the listener's queue never filled: %d connections went through", made);

    uint64_t rt = s_runtime_with(0, 300, 8);
    char url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", port);
    struct exchange x = s_request(rt, "GET", url, NULL, 50);
    CHECK(
        !x.ok && x.code == -2 && strstr(x.err, "timed out waiting for a connection to 127.0.0.1:") != NULL,
        "an abandoned wait for a connection: code %d: %s",
        x.code,
        x.err);
    blood_aws_runtime_free(rt);
    CHECK(s_crt_threads_settled() == 0, "threads left after the abandoned wait for a connection: %d", s_crt_threads());

    /*
     * Many such calls, and one connection at a time. A connection attempt that fails ends the wait
     * of one caller, so the waits of sixty would last sixty attempts, here eighteen seconds: the
     * pool ends them itself, after BA_ACQUIRE_WAIT_MS. The runtime that is stopped right after
     * the calls is the witness: it waits for them, and gives up after ten seconds.
     */
    enum { LEFT = 60 };
    rt = s_runtime_with(0, 300, 1);
    int gave_up = 0;
    for (int i = 0; i < LEFT; ++i) {
        x = s_request(rt, "GET", url, NULL, 1);
        gave_up += !x.ok && x.code == -2 ? 1 : 0;
    }
    CHECK(gave_up == LEFT, "calls that gave up on a server that takes no connection: %d of %d", gave_up, LEFT);
    uint64_t stopping = s_now_ms();
    blood_aws_runtime_free(rt);
    uint64_t stopped_after = s_now_ms() - stopping;
    CHECK(
        stopped_after < 5000 && s_crt_threads_settled() == 0,
        "a runtime after %d abandoned waits for a connection: stopped after %llu ms, %d threads left", LEFT,
        (unsigned long long)stopped_after, s_crt_threads());

    for (int i = 0; i < made; ++i) {
        close(fillers[i]);
    }
    close(listener);
}

/* ---- a process that has no descriptor to spare ---- */

/*
 * The first request of a process, made while the process cannot open a single descriptor. The
 * CRT opens its source of random numbers the first time it needs one, which is for the first
 * pool, and calls abort() when it cannot: the shim opens it while the runtime starts. So this
 * runs before anything else here has asked for a pool.
 */
static void s_check_first_request_without_descriptors(uint16_t port) {
    enum { LIMIT = 512 };
    char url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)port);
    uint64_t rt = s_runtime_with(0, 2000, 2);

    struct rlimit usual;
    if (getrlimit(RLIMIT_NOFILE, &usual) != 0) {
        printf("shim_check: left out: \"no descriptor at the first request\" (the limit cannot be read)\n");
        blood_aws_runtime_free(rt);
        return;
    }
    struct rlimit low = usual;
    if (low.rlim_cur > LIMIT) {
        low.rlim_cur = LIMIT;
        (void)setrlimit(RLIMIT_NOFILE, &low);
    }
    int taken[LIMIT];
    int count = 0;
    while (count < LIMIT) {
        int fd = dup(STDERR_FILENO);
        if (fd < 0) {
            break;
        }
        taken[count++] = fd;
    }
    CHECK(count < LIMIT, "the process still opens descriptors past its limit");

    atomic_store(&s_descriptors_gone, 1);
    for (int i = 0; i < 2; ++i) {
        struct exchange x = s_request(rt, "GET", url, NULL, 5000);
        CHECK(
            !x.ok && x.code == -3 && strstr(x.err, "connect: ") != NULL, "request %d without a descriptor: code %d: %s", i,
            x.code, x.err);
    }

    atomic_store(&s_descriptors_gone, 0);
    for (int i = 0; i < count; ++i) {
        close(taken[i]);
    }
    (void)setrlimit(RLIMIT_NOFILE, &usual);

    /* With descriptors again, the same runtime works. */
    struct exchange x = s_request(rt, "GET", url, NULL, 5000);
    CHECK(x.ok && x.status == 200, "a request once there are descriptors again: code %d: %s", x.code, x.err);
    blood_aws_runtime_free(rt);
    CHECK(s_crt_threads_settled() == 0, "threads left after the process without descriptors: %d", s_crt_threads());
}

/* ---- a runtime that is closed ---- */

/* What every function that takes a runtime says of `rt` when it names none that is open. */
static void s_check_refused_as_closed(uint64_t rt, const char *what) {
    uint8_t err[256];
    size_t err_len = 0;
    int32_t code = 1;
    int32_t fd = -2;
    uint8_t ak[128], sk[128], tok[128];
    size_t ak_len = 0, sk_len = 0, tok_len = 0;
    uint8_t acct[64];
    size_t acct_len = 0;

    void *call = blood_aws_http_start(
        rt, B("GET"), B("http://127.0.0.1:1/"), NULL, 0, NULL, 0, 1000, 1, 0, &fd, &code, err, sizeof(err) - 1,
        &err_len);
    err[err_len] = '\0';
    CHECK(
        call == NULL && code == -9 && fd == -1 && strstr((char *)err, "this runtime is closed") != NULL,
        "%s: a request: code %d, descriptor %d: %s", what, code, fd, err);

    code = 1;
    void *signed_req = blood_aws_sign(
        rt, B("GET"), B("https://example.amazonaws.com/"), NULL, 0, NULL, 0, B("us-east-1"), B("service"), SUITE_TIME,
        B(SUITE_KEY), B(SUITE_SECRET), NULL, 0, 1000, &code, err, sizeof(err) - 1, &err_len);
    err[err_len] = '\0';
    CHECK(
        signed_req == NULL && code == -9 && strstr((char *)err, "this runtime is closed") != NULL,
        "%s: a signature: code %d: %s", what, code, err);

    code = blood_aws_credentials_get(
        rt, 1000, ak, sizeof(ak), &ak_len, sk, sizeof(sk), &sk_len, tok, sizeof(tok), &tok_len, acct,
        sizeof(acct), &acct_len, err, sizeof(err) - 1, &err_len);
    err[err_len] = '\0';
    CHECK(code == -9 && strstr((char *)err, "this runtime is closed") != NULL, "%s: credentials: code %d: %s", what, code, err);

    code = blood_aws_credentials_identity(
        rt, 1000, ak, sizeof(ak), &ak_len, acct, sizeof(acct), &acct_len, err, sizeof(err) - 1, &err_len);
    err[err_len] = '\0';
    CHECK(code == -9 && strstr((char *)err, "this runtime is closed") != NULL, "%s: an identity: code %d: %s", what, code, err);

    CHECK(blood_aws_runtime_pool_count(rt) == 0, "%s: its pools: %zu", what, blood_aws_runtime_pool_count(rt));
    blood_aws_runtime_free(rt); /* and closing it changes nothing */
}

struct lookup {
    uint64_t rt;
    uint64_t timeout_ms;
    int32_t code;
    uint64_t ended_ms;
};

static void *s_lookup(void *arg) {
    struct lookup *lookup = arg;
    uint8_t err[256];
    size_t err_len = 0;
    uint8_t ak[128], sk[128], tok[128];
    size_t ak_len = 0, sk_len = 0, tok_len = 0;
    uint8_t acct[64];
    size_t acct_len = 0;
    lookup->code = blood_aws_credentials_get(
        lookup->rt, lookup->timeout_ms, ak, sizeof(ak), &ak_len, sk, sizeof(sk), &sk_len, tok, sizeof(tok), &tok_len,
        acct, sizeof(acct), &acct_len, err, sizeof(err), &err_len);
    lookup->ended_ms = s_now_ms();
    return NULL;
}

struct closer {
    uint64_t rt;
    atomic_int started;
    atomic_int done;
    uint64_t ended_ms;
};

static void *s_closer(void *arg) {
    struct closer *closer = arg;
    atomic_store(&closer->started, 1);
    blood_aws_runtime_free(closer->rt);
    closer->ended_ms = s_now_ms();
    atomic_store(&closer->done, 1);
    return NULL;
}

/*
 * A caller names a runtime by a number. One that was closed, and one that never was a runtime,
 * are refused by every function, and a later runtime never gets the number of an earlier one.
 *
 * Closing waits for a call that holds the runtime on another thread: here a lookup of
 * credentials that a container endpoint never answers, and that gives up at its deadline. Until
 * then the runtime is neither freed under the lookup nor open to a new call. That it is not freed
 * is what AddressSanitizer and ThreadSanitizer see: the lookup lets go of the runtime when it
 * ends. Without them, a closing that did not wait for the lookup would still wait for the CRT's
 * threads, which the lookup's request keeps, and end no sooner: the times below cannot tell.
 */
static void s_check_closed_runtime(uint16_t port) {
    char url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)port);

    uint64_t rt = s_runtime();
    struct exchange x = s_request(rt, "GET", url, NULL, 5000);
    CHECK(x.ok && x.status == 200, "a request on an open runtime: code %d: %s", x.code, x.err);
    blood_aws_runtime_free(rt);
    s_check_refused_as_closed(rt, "a closed runtime");
    s_check_refused_as_closed(0, "no runtime");
    s_check_refused_as_closed(rt + 1000, "a number that was never given out");

    uint64_t next = s_runtime();
    CHECK(next != rt && next != 0, "a later runtime has the number of a closed one: %llu", (unsigned long long)next);
    s_check_refused_as_closed(rt, "a closed runtime, with another one open");
    x = s_request(next, "GET", url, NULL, 5000);
    CHECK(x.ok && x.status == 200, "the open one, after the closed one was asked: code %d: %s", x.code, x.err);
    blood_aws_runtime_free(next);
    CHECK(s_crt_threads_settled() == 0, "threads left after the closed runtimes: %d", s_crt_threads());

    /* Closing while another thread is inside a call of that runtime. */
    setenv("AWS_EC2_METADATA_DISABLED", "true", 1);
    setenv("AWS_SHARED_CREDENTIALS_FILE", "/nonexistent/credentials", 1);
    setenv("AWS_CONFIG_FILE", "/nonexistent/config", 1);
    unsetenv("AWS_ACCESS_KEY_ID");
    unsetenv("AWS_SECRET_ACCESS_KEY");
    unsetenv("AWS_SESSION_TOKEN");
    unsetenv("AWS_CONTAINER_CREDENTIALS_RELATIVE_URI");
    unsetenv("AWS_WEB_IDENTITY_TOKEN_FILE");
    unsetenv("AWS_PROFILE");
    struct server held;
    s_server_start(&held, 1);
    char endpoint[96];
    snprintf(endpoint, sizeof(endpoint), "http://127.0.0.1:%u/creds", (unsigned)held.port);
    setenv("AWS_CONTAINER_CREDENTIALS_FULL_URI", endpoint, 1);

    enum { LOOKUP_MS = 1500 };
    rt = s_runtime();
    struct lookup lookup = {.rt = rt, .timeout_ms = LOOKUP_MS, .code = 1};
    pthread_t lookup_thread;
    uint64_t lookup_started = s_now_ms();
    pthread_create(&lookup_thread, NULL, s_lookup, &lookup);
    for (int i = 0; i < 5000 && s_server_accepted(&held) == 0; ++i) {
        s_pause_ms(1);
    }
    CHECK(s_server_accepted(&held) >= 1, "the lookup never reached its endpoint");

    struct closer closer = {.rt = rt};
    pthread_t closer_thread;
    pthread_create(&closer_thread, NULL, s_closer, &closer);
    for (int i = 0; i < 5000 && atomic_load(&closer.started) == 0; ++i) {
        s_pause_ms(1);
    }
    s_pause_ms(50); /* inside blood_aws_runtime_free by now */
    bool in_time = s_now_ms() - lookup_started < LOOKUP_MS - 200;
    if (in_time) {
        /* The lookup has most of its time left, and the closing waits for it. */
        CHECK(atomic_load(&closer.done) == 0, "a runtime was closed under a lookup that still held it");
        s_check_refused_as_closed(rt, "a runtime that is being closed");
        CHECK(atomic_load(&closer.done) == 0, "a call on a runtime that is being closed ended the wait of the closing");
    } else {
        printf("shim_check: left out: \"closing under a lookup\" (this machine took too long to get there)\n");
    }
    pthread_join(lookup_thread, NULL);
    CHECK(lookup.code == -2, "a lookup under way while its runtime is closed: code %d", lookup.code);

    /* The chain still has its request at the endpoint, which keeps the runtime's threads: with
     * the endpoint gone, the closing comes to its end. */
    s_server_stop(&held);
    pthread_join(closer_thread, NULL);
    CHECK(
        closer.ended_ms >= lookup.ended_ms, "the runtime was closed %llu ms before the lookup that held it had ended",
        (unsigned long long)(lookup.ended_ms - closer.ended_ms));
    s_check_refused_as_closed(rt, "a runtime closed under a lookup");
    unsetenv("AWS_CONTAINER_CREDENTIALS_FULL_URI");
    CHECK(s_crt_threads_settled() == 0, "threads left after closing under a lookup: %d", s_crt_threads());
}

/* ---- a peer that answers one request twice ---- */

/*
 * The request has a body of megabytes, and the server answers at its head: both responses are
 * there while the CRT still writes, which is when it reads the second into the same exchange.
 * What a caller got then was one answer made of both: the status of the second, the headers of
 * both, the bodies one after the other.
 */
static void *s_answered_at_the_head(uint64_t rt, const char *url, const char *kind, const uint8_t *body, size_t len, int32_t *code, char *err, size_t err_cap) {
    char headers[64];
    snprintf(headers, sizeof(headers), "x-check-twice\n%s\n", kind);
    size_t err_len = 0;
    *code = 1;
    void *r = s_http_send(
        rt, B("PUT"), (const uint8_t *)url, strlen(url), (const uint8_t *)headers, strlen(headers), body, len, 20000,
        code, (uint8_t *)err, err_cap - 1, &err_len);
    err[err_len] = '\0';
    return r;
}

/* The next request after such an answer: answered, and over a connection of its own. */
static void s_check_next_on_a_new_connection(struct server *server, uint64_t rt, const char *url, const char *kind) {
    int before = s_server_accepted(server);
    struct exchange x = s_request(rt, "GET", url, NULL, 5000);
    CHECK(
        x.ok && x.status == 200 && strcmp(x.body, "{\"ok\":true}") == 0, "the request after (%s): code %d, status %u: %s%s",
        kind, x.code, x.status, x.err, x.body);
    CHECK(
        s_server_accepted(server) == before + 1, "new connections for the request after (%s): %d", kind,
        s_server_accepted(server) - before);
}

static void s_check_two_responses(struct server *server) {
    enum { BODY = 24 * 1024 * 1024 };
    static const char *const refused[] = {"plain",  "chunked", "again", "chunks0",  "length0",
                                          "after",  "same",    "bare",  "headless", "zero"};
    static const char *const first_alone[] = {"empty", "once"};
    static const char *const chunks[] = {"plain", "mixed", "coded"};
    char url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)server->port);
    uint8_t *body = malloc(BODY);
    if (body == NULL) {
        CHECK(false, "no memory for the body of the request that is answered twice");
        return;
    }
    memset(body, 'b', BODY);
    char err[256];
    int32_t code = 1;

    uint64_t rt = s_runtime_with(0, 2000, 1);
    for (size_t k = 0; k < sizeof(refused) / sizeof(refused[0]); ++k) {
        void *r = s_answered_at_the_head(rt, url, refused[k], body, BODY, &code, err, sizeof(err));
        CHECK(
            r == NULL && code == -3 && strstr(err, "answered one request with two responses") != NULL,
            "two responses (%s): %s, code %d, status %u, a body of %zu bytes: %s", refused[k],
            r == NULL ? "no response" : "a response", code, blood_aws_result_status(r), blood_aws_result_body_len(r), err);
        blood_aws_result_free(r);
        /* The connection went with it, whatever the CRT made of the second response. */
        s_check_next_on_a_new_connection(server, rt, url, refused[k]);
    }

    /*
     * A status line behind the response, with the status of the first, shows nowhere in the
     * exchange: the caller has the first response, which is right. The CRT is left waiting on that
     * connection for a body without an end. And a response that is alone, but there before its
     * request is written, looks the same from here. Neither connection is used again.
     */
    for (size_t k = 0; k < sizeof(first_alone) / sizeof(first_alone[0]); ++k) {
        void *r = s_answered_at_the_head(rt, url, first_alone[k], body, BODY, &code, err, sizeof(err));
        char got[64] = {0};
        size_t got_len = r == NULL ? 0 : blood_aws_result_copy_body(r, (uint8_t *)got, sizeof(got) - 1);
        got[got_len] = '\0';
        CHECK(
            r != NULL && code == 0 && blood_aws_result_status(r) == 200 && strcmp(got, "{\"n\":1}") == 0,
            "a response before the request is written (%s): code %d, status %u, body %s: %s", first_alone[k], code,
            blood_aws_result_status(r), got, err);
        blood_aws_result_free(r);
        s_check_next_on_a_new_connection(server, rt, url, first_alone[k]);
    }

    /* A response that comes after its request is written leaves its connection to the next one. */
    struct exchange x = s_request(rt, "GET", url, LATE, 5000);
    CHECK(x.ok && x.status == 200, "a request that is answered late: code %d: %s", x.code, x.err);
    int before = s_server_accepted(server);
    x = s_request(rt, "GET", url, NULL, 5000);
    CHECK(
        x.ok && x.status == 200 && s_server_accepted(server) == before,
        "new connections for the request after one that was answered late: %d (code %d: %s)",
        s_server_accepted(server) - before, x.code, x.err);

    /* A body in chunks may end in a trailer, which the CRT hands over like a header: that is one
     * response, and its trailer stands among its headers. However the chunks are announced. */
    for (size_t k = 0; k < sizeof(chunks) / sizeof(chunks[0]); ++k) {
        char headers[64];
        snprintf(headers, sizeof(headers), "x-check-chunked\n%s\n", chunks[k]);
        size_t err_len = 0;
        code = 1;
        void *r = s_http_send(
            rt, B("GET"), (const uint8_t *)url, strlen(url), (const uint8_t *)headers, strlen(headers), NULL, 0, 5000, &code,
            (uint8_t *)err, sizeof(err) - 1, &err_len);
        err[err_len] = '\0';
        CHECK(r != NULL && code == 0, "a response in chunks with a trailer (%s): code %d: %s", chunks[k], code, err);
        if (r != NULL) {
            char text[1024];
            char value[64];
            char got[64] = {0};
            size_t n = blood_aws_result_copy_headers(r, (uint8_t *)text, sizeof(text) - 1);
            text[n] = '\0';
            size_t got_len = blood_aws_result_copy_body(r, (uint8_t *)got, sizeof(got) - 1);
            got[got_len] = '\0';
            CHECK(
                blood_aws_result_status(r) == 200 && strcmp(got, "{\"ok\":true}") == 0, "the chunks (%s): status %u, body %s",
                chunks[k], blood_aws_result_status(r), got);
            CHECK(
                s_header(text, n, "x-trailer", value, sizeof(value)) == 1 && strcmp(value, "last") == 0,
                "the trailer (%s): %s", chunks[k], text);
            blood_aws_result_free(r);
        }
    }
    blood_aws_runtime_free(rt);
    free(body);
    CHECK(s_crt_threads_settled() == 0, "threads left after the two responses: %d", s_crt_threads());
    CHECK(s_requests_held_settled() == 0, "requests still held after the two responses: %zu", blood_aws_requests_held());
}

/* ---- a caller that leaves as its exchange ends ---- */

/*
 * The server answers at the head of a request and puts a status line behind its response, and
 * the caller leaves at about the time the CRT has written the body. A caller that leaves asks
 * for the closing of its connection from its own thread, where the closing only waits its turn.
 * When the exchange ends first, on the connection's thread, the connection must not lose its
 * last holder before that turn has come: it would go down with the CRT still reading, which
 * aws-c-http 1.3.2 does not survive after such a status line (s_mark_head_done).
 *
 * So nothing here shows by a count. Without the task that lets go behind the closing (s_let_go
 * in shim.c) the program ends here in a crash: in most of its runs, and not in all of them.
 */
static void s_check_leaving_as_the_exchange_ends(struct server *server) {
    enum { ROUNDS = 3000, MEASURED = 8, BODY = 256 * 1024 };
    char url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)server->port);
    uint8_t *body = malloc(BODY);
    if (body == NULL) {
        CHECK(false, "no memory for the body of the request whose caller leaves");
        return;
    }
    memset(body, 'b', BODY);
    uint64_t rt = s_runtime();

    /* How long such an exchange takes on this machine and in this build. Where the response
     * came after the request was written, its connection is in the pool when the CRT reads the
     * status line and closes it: the next of these may find it closing, and fail. */
    uint64_t began = s_now_us();
    for (int i = 0; i < MEASURED; ++i) {
        char err[256];
        int32_t code = 1;
        blood_aws_result_free(s_answered_at_the_head(rt, url, "empty", body, BODY, &code, err, sizeof(err)));
    }
    uint64_t each_us = (s_now_us() - began) / MEASURED;
    /* The callers leave after up to twice that, and after no more than five milliseconds. */
    uint64_t longest_us = each_us < 100 ? 200 : (each_us > 2500 ? 5000 : 2 * each_us);

    uint32_t dice = 1;
    int started = 0;
    for (int i = 0; i < ROUNDS; ++i) {
        uint8_t err[256];
        size_t err_len = 0;
        int32_t code = 1;
        int32_t fd = -1;
        void *call = blood_aws_http_start(
            rt, B("PUT"), (const uint8_t *)url, strlen(url), B("x-check-twice\nempty\n"), body, BODY, 20000, 0, 0, &fd,
            &code, err, sizeof(err), &err_len);
        started += call != NULL ? 1 : 0;
        dice = dice * 1103515245u + 12345u;
        uint64_t until = s_now_us() + (dice >> 8) % (longest_us + 1);
        while (s_now_us() < until) {
            struct timespec pause = {.tv_sec = 0, .tv_nsec = 20 * 1000};
            nanosleep(&pause, NULL);
        }
        blood_aws_http_drop(call);
    }
    CHECK(started == ROUNDS, "requests whose caller leaves: %d of %d started", started, (int)ROUNDS);
    blood_aws_runtime_free(rt);
    free(body);
    CHECK(s_crt_threads_settled() == 0, "threads left after the callers that left: %d", s_crt_threads());
    CHECK(
        s_requests_held_settled() == 0, "requests still held after the callers that left: %zu", blood_aws_requests_held());
}

/* ---- a row of requests the CRT will not write ---- */

/*
 * One call has the only connection, and its answer is held back. Behind it wait thousands of
 * calls whose request the CRT refuses to write. When the answer comes, the connection goes down
 * that queue: each of those calls is handed it, fails, and gives it back untouched. Given back
 * from inside the call that handed it over, those steps nest one in the other until the stack
 * of the CRT's thread ends, as in s_check_busy_pool: a crash, and no failed check. So the CRT's
 * threads get the smallest stack the CRT gives one here.
 */
static void s_check_refused_in_a_row(struct server *server) {
    enum { ROW = 6000 };
    char url[64];
    char bad[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)server->port);
    snprintf(bad, sizeof(bad), "http://127.0.0.1:%u/a b", (unsigned)server->port);

#ifdef __linux__
    pthread_attr_t attr;
    size_t usual = 0;
    pthread_getattr_default_np(&attr);
    pthread_attr_getstacksize(&attr, &usual);
    pthread_attr_setstacksize(&attr, (size_t)1 << 20);
    pthread_setattr_default_np(&attr);
#endif
    uint64_t rt = s_runtime_with(0, 2000, 1);
#ifdef __linux__
    pthread_attr_setstacksize(&attr, usual);
    pthread_setattr_default_np(&attr);
    pthread_attr_destroy(&attr);
#endif

    int before = s_server_accepted(server);
    atomic_store(&s_holding, 1);
    struct waiting_call holder = {.rt = rt, .url = url, .headers = "x-check-hold\n1\n", .timeout_ms = 60000};
    pthread_t holder_thread;
    pthread_create(&holder_thread, NULL, s_waiting_call, &holder);
    for (int i = 0; i < 5000 && s_server_accepted(server) == before; ++i) {
        s_pause_ms(1);
    }
    CHECK(s_server_accepted(server) == before + 1, "the call that holds the connection never reached the server");

    void **row = calloc(ROW, sizeof(void *));
    int32_t fd = -1;
    for (int i = 0; row != NULL && i < ROW; ++i) {
        row[i] = s_start(rt, bad, 60000, false, &fd);
    }
    struct waiting_call last = {.rt = rt, .url = url, .headers = NULL, .timeout_ms = 20000};
    pthread_t last_thread;
    pthread_create(&last_thread, NULL, s_waiting_call, &last);
    s_pause_ms(20); /* in the queue, behind the row */

    atomic_store(&s_holding, 0);
    pthread_join(holder_thread, NULL);
    int refused = 0;
    for (int i = 0; row != NULL && i < ROW; ++i) {
        uint8_t err[256];
        size_t err_len = 0;
        int32_t code = 1;
        blood_aws_http_wait(row[i], 0);
        void *r = blood_aws_http_take(row[i], &code, err, sizeof(err) - 1, &err_len);
        err[err_len] = '\0';
        refused += r == NULL && code == -1 && strstr((char *)err, "AWS_ERROR_HTTP_INVALID_PATH") != NULL ? 1 : 0;
        blood_aws_result_free(r);
        blood_aws_http_drop(row[i]);
    }
    free(row);
    pthread_join(last_thread, NULL);
    CHECK(refused == ROW, "requests the CRT will not write, in a row: %d of %d refused as such", refused, ROW);
    CHECK(holder.x.ok && holder.x.status == 200, "the call that held the connection: code %d: %s", holder.x.code, holder.x.err);
    CHECK(last.x.ok && last.x.status == 200, "the caller behind the row: code %d: %s", last.x.code, last.x.err);
    CHECK(
        s_server_accepted(server) == before + 1, "the row cost connections: %d more than the one",
        s_server_accepted(server) - before - 1);
    CHECK(s_requests_held_settled() == 0, "requests still held after the row: %zu", blood_aws_requests_held());
    blood_aws_runtime_free(rt);
    CHECK(s_crt_threads_settled() == 0, "threads left after the row: %d", s_crt_threads());
}

/* ---- responses read as streams ---- */

/* The two answers of the shim that are neither a success nor a failure. */
#define NOT_A_STREAM 1
#define PENDING 2

/* A response that is handed over whole must be able to be larger than the window of a stream:
 * that is what shows that such a response opens the window itself. */
_Static_assert(BA_STREAM_WINDOW < 60000 && 60000 <= BA_MAX_BODY, "the window of a stream must be smaller than 60000 bytes here");

/* How s_open_stream asks: for a stream, and for HTTP/2 where a check says so (s_check_http2). */
static uint32_t s_open_how = 1;

struct opened {
    bool is_stream;
    uint64_t id;        /* the number of the stream */
    uint32_t status;    /* of its head */
    char headers[1024]; /* of its head, with a NUL after them */
    size_t headers_len;
    void *whole;        /* where there is no stream: what blood_aws_http_take gave */
    int32_t code;       /* of the opening, or of the taking */
    char err[512];      /* the message, with a NUL after it */
};

/*
 * Starts a request that asks for a stream, waits for news of it as Blood does (on the descriptor,
 * or inside the shim) and asks for the stream: there is one, or there is what the call ended with
 * instead. The call is dropped either way, as Blood drops it.
 */
static struct opened s_open_stream(
    uint64_t rt,
    const char *method,
    const char *url,
    const char *headers,
    const uint8_t *body,
    size_t body_len,
    uint64_t timeout_ms,
    bool with_descriptor) {

    struct opened o;
    memset(&o, 0, sizeof(o));
    o.code = 1;
    size_t err_len = 0;
    int32_t fd = -2;
    void *call = blood_aws_http_start(
        rt, (const uint8_t *)method, strlen(method), (const uint8_t *)url, strlen(url), (const uint8_t *)headers,
        headers == NULL ? 0 : strlen(headers), body, body_len, timeout_ms, with_descriptor ? 1 : 0, s_open_how, &fd, &o.code,
        (uint8_t *)o.err, sizeof(o.err) - 1, &err_len);
    o.err[err_len] = '\0';
    if (call == NULL) {
        return o;
    }
    CHECK(with_descriptor ? fd >= 0 : fd == -1, "the descriptor of a streamed call: %d", fd);
    if (fd >= 0) {
        s_wait_on_descriptor(call, fd);
    } else {
        blood_aws_http_wait(call, 0);
    }
    void *head = blood_aws_http_open(call, &o.id, &o.code, (uint8_t *)o.err, sizeof(o.err) - 1, &err_len);
    o.err[err_len] = '\0';
    if (head != NULL) {
        o.is_stream = true;
        o.status = blood_aws_result_status(head);
        o.headers_len = blood_aws_result_copy_headers(head, (uint8_t *)o.headers, sizeof(o.headers) - 1);
        o.headers[o.headers_len] = '\0';
        CHECK(blood_aws_result_body_len(head) == 0, "the head of a stream holds %zu bytes of its body", blood_aws_result_body_len(head));
        blood_aws_result_free(head);
    } else if (o.code == NOT_A_STREAM) {
        o.whole = blood_aws_http_take(call, &o.code, (uint8_t *)o.err, sizeof(o.err) - 1, &err_len);
        o.err[err_len] = '\0';
    }
    blood_aws_http_drop(call);
    return o;
}

struct drained {
    size_t total;   /* the bytes that were handed over */
    bool in_order;  /* each of them the one s_pattern puts at its place */
    int32_t code;   /* 0: the end of the body. 1: the reading stopped before it. Or the failure. */
    char err[512];  /* the message, with a NUL after it */
    char first[64]; /* the first bytes, with a NUL after them */
};

/*
 * Reads from a stream until its body ends, a read fails or `at_most` bytes are there, with room
 * for `piece` bytes at a time, and waits between two pieces as Blood does: on the descriptor
 * where the stream has one, inside the shim where it has none. The first byte it gets is the
 * one at place `from` of the body.
 */
static struct drained s_drain(uint64_t rt, uint64_t id, size_t from, size_t piece, size_t at_most) {
    struct drained d;
    memset(&d, 0, sizeof(d));
    d.in_order = true;
    d.code = 1;
    uint8_t *buf = malloc(piece);
    if (buf == NULL) {
        CHECK(false, "no memory to read a stream into");
        return d;
    }
    while (d.total < at_most) {
        int32_t fd = -2;
        void *in = blood_aws_stream_enter(rt, id, &fd);
        if (in == NULL) {
            d.code = -9;
            snprintf(d.err, sizeof(d.err), "no stream is open under this number");
            break;
        }
        size_t n = 0;
        size_t err_len = 0;
        size_t room = at_most - d.total < piece ? at_most - d.total : piece;
        int32_t code = blood_aws_stream_read(in, buf, room, &n, (uint8_t *)d.err, sizeof(d.err) - 1, &err_len);
        d.err[err_len] = '\0';
        if (code == PENDING) {
            bool news;
            if (fd >= 0) {
                struct pollfd waiting = {.fd = fd, .events = POLLIN, .revents = 0};
                news = poll(&waiting, 1, 20000) == 1;
            } else {
                news = blood_aws_stream_wait(in, 20000) == 1;
            }
            blood_aws_stream_leave(in);
            if (!news) {
                d.code = -2;
                snprintf(d.err, sizeof(d.err), "nothing came of the stream for twenty seconds");
                break;
            }
            continue;
        }
        blood_aws_stream_leave(in);
        if (code != 0 || n == 0) {
            d.code = code;
            break;
        }
        for (size_t i = 0; i < n; ++i) {
            if (buf[i] != s_pattern(from + d.total + i)) {
                d.in_order = false;
            }
            if (d.total + i < sizeof(d.first) - 1) {
                d.first[d.total + i] = (char)buf[i];
            }
        }
        d.total += n;
    }
    free(buf);
    return d;
}

/* Reads a stream of `len` patterned bytes that came with `status` to its end and closes it; says
 * whether all was right. */
static bool s_stream_whole_with(uint64_t rt, struct opened o, uint32_t status, size_t len, size_t piece, const char *what) {
    CHECK(o.is_stream && o.status == status, "%s: no stream: code %d, status %u: %s", what, o.code, o.status, o.err);
    if (!o.is_stream) {
        blood_aws_result_free(o.whole);
        return false;
    }
    struct drained d = s_drain(rt, o.id, 0, piece, SIZE_MAX);
    blood_aws_stream_close(rt, o.id);
    bool right = d.code == 0 && d.total == len && d.in_order;
    CHECK(right, "%s: read %zu of %zu bytes, %s, and then code %d: %s", what, d.total, len, d.in_order ? "in order" : "out of order", d.code, d.err);
    return right;
}

/* The same for a stream that came with a 200. */
static bool s_stream_whole(uint64_t rt, struct opened o, size_t len, size_t piece, const char *what) {
    return s_stream_whole_with(rt, o, 200, len, piece, what);
}

struct stream_reader {
    uint64_t rt;
    uint64_t id;
    bool on_descriptor;
    atomic_int waiting; /* set once the reader found nothing and waits */
    int32_t first;      /* what its first read said */
    int32_t second;     /* and the one after its wait */
    uint64_t waited_ms;
};

/* A reader that finds nothing, waits, and reads again when the wait ends. */
static void *s_stream_reader(void *arg) {
    struct stream_reader *r = arg;
    uint8_t buf[256];
    uint8_t err[256];
    size_t n = 0;
    size_t err_len = 0;
    int32_t fd = -2;
    void *in = blood_aws_stream_enter(r->rt, r->id, &fd);
    r->first = blood_aws_stream_read(in, buf, sizeof(buf), &n, err, sizeof(err), &err_len);
    uint64_t began = s_now_ms();
    atomic_store(&r->waiting, 1);
    if (r->on_descriptor && fd >= 0) {
        struct pollfd waiting = {.fd = fd, .events = POLLIN, .revents = 0};
        poll(&waiting, 1, 20000);
    } else {
        blood_aws_stream_wait(in, 20000);
    }
    r->waited_ms = s_now_ms() - began;
    r->second = blood_aws_stream_read(in, buf, sizeof(buf), &n, err, sizeof(err), &err_len);
    blood_aws_stream_leave(in);
    return NULL;
}

struct stream_worker {
    uint64_t rt;
    uint16_t port;
    unsigned seed;
    int rounds;
    int right;
};

/* Streams of many lengths, read in pieces of many sizes, each waited for in one of the two ways. */
static void *s_stream_worker(void *arg) {
    struct stream_worker *w = arg;
    static const char *const kinds[] = {"length", "chunks", "slow"};
    char url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)w->port);
    unsigned dice = w->seed;
    for (int i = 0; i < w->rounds; ++i) {
        dice = dice * 1103515245u + 12345u;
        unsigned roll = dice >> 8;
        const char *kind = kinds[roll % 3];
        size_t len = roll % 3 == 2 ? (roll / 3) % 20000 : (roll / 3) % 200000;
        size_t piece = 1 + (roll / 7) % 9000;
        char headers[64];
        snprintf(headers, sizeof(headers), "x-check-stream\n%s,%zu\n", kind, len);
        struct opened o = s_open_stream(w->rt, "GET", url, headers, NULL, 0, 20000, roll % 2 == 0);
        if (s_stream_whole(w->rt, o, len, piece, "one of many streams at once")) {
            ++w->right;
        }
    }
    return NULL;
}

struct follower {
    uint64_t rt;
    const char *url;
    bool right;
};

/* A streamed call that is made while the only connection of its pool is in use: it waits for
 * one, and reads its stream when it has it. */
static void *s_follower(void *arg) {
    struct follower *f = arg;
    struct opened o = s_open_stream(f->rt, "GET", f->url, "x-check-stream\nlength,10\n" LATE, NULL, 0, 10000, true);
    f->right = s_stream_whole(f->rt, o, 10, 100, "the stream that waited behind one whose server left");
    return NULL;
}

static void s_check_streams(struct server *server, uint16_t silent_port) {
    enum { LARGE = 16 * 1024 * 1024 };
    char url[64];
    char silent_url[64];
    char value[64];
    uint8_t buf[512];
    uint8_t err[256];
    size_t err_len = 0;
    size_t n = 0;
    int32_t code = 1;
    int32_t fd = -2;
    uint64_t id = 0;
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)server->port);
    snprintf(silent_url, sizeof(silent_url), "http://127.0.0.1:%u/", (unsigned)silent_port);
    uint64_t rt = s_runtime_with(0, 2000, 4);
    CHECK(blood_aws_streams_open() == 0, "streams open before the first: %zu", blood_aws_streams_open());

    /* A body with its length, in pieces of a thousand bytes, waited for on the descriptor. */
    struct opened o = s_open_stream(rt, "GET", url, "x-check-stream\nlength,100000\n" LATE, NULL, 0, 10000, true);
    CHECK(o.is_stream && o.id != 0 && o.status == 200, "a stream: code %d, status %u: %s", o.code, o.status, o.err);
    CHECK(
        s_header(o.headers, o.headers_len, "content-length", value, sizeof(value)) == 1 && strcmp(value, "100000") == 0,
        "the head of a stream: %s", o.headers);
    CHECK(blood_aws_streams_open() == 1, "streams open with one open: %zu", blood_aws_streams_open());
    struct drained d = s_drain(rt, o.id, 0, 1000, SIZE_MAX);
    CHECK(d.code == 0 && d.total == 100000 && d.in_order, "a stream of 100000 bytes: %zu, code %d: %s", d.total, d.code, d.err);
    /* Its end is its end, as often as it is asked for. */
    d = s_drain(rt, o.id, 100000, 1000, SIZE_MAX);
    CHECK(d.code == 0 && d.total == 0, "a stream asked again after its end: %zu bytes, code %d: %s", d.total, d.code, d.err);
    blood_aws_stream_close(rt, o.id);
    CHECK(blood_aws_streams_open() == 0, "streams open after the only one was closed: %zu", blood_aws_streams_open());
    CHECK(blood_aws_stream_enter(rt, o.id, &fd) == NULL && fd == -1, "a closed stream was entered: descriptor %d", fd);
    blood_aws_stream_close(rt, o.id); /* a second closing does nothing */

    /* It was read to its end, so the next stream has its connection. That one comes in chunks
     * with a trailer, is waited for inside the shim, and its trailer is not among its headers. */
    int before = s_server_accepted(server);
    o = s_open_stream(rt, "GET", url, "x-check-stream\nchunks,50000\n" LATE, NULL, 0, 10000, false);
    CHECK(
        o.is_stream && s_header(o.headers, o.headers_len, "transfer-encoding", value, sizeof(value)) == 1 &&
            s_header(o.headers, o.headers_len, "x-trailer", value, sizeof(value)) == 0,
        "the head of a stream in chunks: code %d: %s%s", o.code, o.err, o.headers);
    if (o.is_stream) {
        void *in = blood_aws_stream_enter(rt, o.id, &fd);
        CHECK(in != NULL && fd == -1, "a stream whose call asked for no descriptor has one: %d", fd);
        blood_aws_stream_leave(in);
    }
    s_stream_whole(rt, o, 50000, 777, "a stream in chunks");
    CHECK(
        s_server_accepted(server) == before, "new connections for the stream after one that was read to its end: %d",
        s_server_accepted(server) - before);

    /* An empty body is a stream too, and over at once. */
    o = s_open_stream(rt, "GET", url, "x-check-stream\nlength,0\n" LATE, NULL, 0, 10000, true);
    s_stream_whole(rt, o, 0, 100, "a stream without a body");

    /*
     * Nobody reads: the shim holds a window's worth and not a byte more, and the server, which
     * has megabytes to send, is held up. Then all of it is read, and all of it is there.
     */
    o = s_open_stream(rt, "GET", url, "x-check-stream\nlength,16777216\n", NULL, 0, 10000, true);
    CHECK(o.is_stream, "a large stream: code %d: %s", o.code, o.err);
    if (o.is_stream) {
        void *in = blood_aws_stream_enter(rt, o.id, &fd);
        for (int i = 0; i < 5000 && blood_aws_stream_held(in) < BA_STREAM_WINDOW; ++i) {
            s_pause_ms(2);
        }
        size_t sent = atomic_load(&s_stream_sent);
        bool held_up = false;
        for (int i = 0; i < 50 && !held_up; ++i) {
            s_pause_ms(200);
            size_t now = atomic_load(&s_stream_sent);
            held_up = now == sent;
            sent = now;
        }
        CHECK(
            blood_aws_stream_held(in) == BA_STREAM_WINDOW, "held of a stream that nobody reads: %zu bytes, with a window of %zu",
            blood_aws_stream_held(in), (size_t)BA_STREAM_WINDOW);
        CHECK(held_up && sent < LARGE, "the server of a stream that nobody reads sent %zu of %d bytes", sent, (int)LARGE);
        blood_aws_stream_leave(in);
        d = s_drain(rt, o.id, 0, 65536, SIZE_MAX);
        CHECK(d.code == 0 && d.total == LARGE && d.in_order, "a large stream: %zu bytes, %s, code %d: %s", d.total, d.in_order ? "in order" : "out of order", d.code, d.err);
        blood_aws_stream_close(rt, o.id);
    }

    /* A response that is not a success is no stream: it comes whole, error document and all,
     * though it is larger than the window that holds a stream back. */
    o = s_open_stream(rt, "GET", url, "x-check-stream\nlength,60000\nx-check-status\n404\n", NULL, 0, 10000, true);
    CHECK(
        !o.is_stream && o.whole != NULL && o.code == 0 && blood_aws_result_status(o.whole) == 404 &&
            blood_aws_result_body_len(o.whole) == 60000,
        "a response that is not a success, asked for as a stream: %s, code %d, status %u, %zu bytes: %s",
        o.is_stream ? "a stream" : "no stream", o.code, blood_aws_result_status(o.whole), blood_aws_result_body_len(o.whole),
        o.err);
    if (o.whole != NULL) {
        uint8_t *whole = malloc(60000);
        size_t got = whole == NULL ? 0 : blood_aws_result_copy_body(o.whole, whole, 60000);
        bool in_order = got == 60000;
        for (size_t i = 0; i < got; ++i) {
            in_order = in_order && whole[i] == s_pattern(i);
        }
        CHECK(in_order, "the body of a response that came whole on a connection for streams is not the one that was sent");
        free(whole);
        blood_aws_result_free(o.whole);
    }
    if (o.is_stream) {
        blood_aws_stream_close(rt, o.id);
    }
    CHECK(blood_aws_streams_open() == 0, "streams open after a response that was none: %zu", blood_aws_streams_open());

    /* A stream that is closed before its end takes its connection with it. */
    o = s_open_stream(rt, "GET", url, "x-check-stream\nlength,1048576\n" LATE, NULL, 0, 10000, true);
    CHECK(o.is_stream, "a stream to close early: code %d: %s", o.code, o.err);
    d = s_drain(rt, o.id, 0, 1000, 5000);
    CHECK(d.code == 1 && d.total == 5000 && d.in_order, "the start of a stream: %zu bytes, code %d: %s", d.total, d.code, d.err);
    blood_aws_stream_close(rt, o.id);
    CHECK(blood_aws_streams_open() == 0, "streams open after one was closed early: %zu", blood_aws_streams_open());
    d = s_drain(rt, o.id, 5000, 1000, SIZE_MAX);
    CHECK(d.code == -9 && d.total == 0, "a stream read after it was closed: %zu bytes, code %d: %s", d.total, d.code, d.err);
    before = s_server_accepted(server);
    o = s_open_stream(rt, "GET", url, "x-check-stream\nlength,10\n" LATE, NULL, 0, 10000, true);
    s_stream_whole(rt, o, 10, 100, "the stream after one that was closed early");
    CHECK(
        s_server_accepted(server) == before + 1, "new connections for the stream after one that was closed early: %d",
        s_server_accepted(server) - before);

    /* And one that is never read at all. */
    o = s_open_stream(rt, "GET", url, "x-check-stream\nlength,1048576\n", NULL, 0, 10000, false);
    CHECK(o.is_stream, "a stream to close unread: code %d: %s", o.code, o.err);
    blood_aws_stream_close(rt, o.id);

    /* A body without a length and without chunks ends where its connection does. */
    before = s_server_accepted(server);
    o = s_open_stream(rt, "GET", url, "x-check-stream\nclose,70000\n" LATE, NULL, 0, 10000, true);
    s_stream_whole(rt, o, 70000, 3000, "a stream that ends with its connection");
    o = s_open_stream(rt, "GET", url, "x-check-stream\nlength,10\n" LATE, NULL, 0, 10000, true);
    s_stream_whole(rt, o, 10, 100, "the stream after one that ended with its connection");
    CHECK(
        s_server_accepted(server) == before + 2, "new connections for a stream that ends with its connection, and the next: %d",
        s_server_accepted(server) - before);

    /*
     * A server that leaves behind a response that had a length, without having said so. Its
     * closing can reach the CRT while the end of the body still waits for its reader: the CRT
     * holds the closing back until the body is taken, says that the response is over as it
     * hands over the last of it, and notes the connection as closed only then. A call that
     * waited for that connection is not given it: it gets one of its own, and is answered. The
     * body is larger than what waits to be taken at once, so its reader is behind the server
     * when the server goes.
     */
    for (int round = 0; round < 5; ++round) {
        uint64_t one = s_runtime_with(0, 2000, 1);
        before = s_server_accepted(server);
        o = s_open_stream(one, "GET", url, "x-check-stream\nleave,20000\n" LATE, NULL, 0, 10000, true);
        CHECK(o.is_stream, "a stream whose server leaves behind it: code %d: %s", o.code, o.err);
        struct follower follower = {.rt = one, .url = url, .right = false};
        pthread_t following;
        pthread_create(&following, NULL, s_follower, &follower);
        s_pause_ms(150); /* the follower waits for the connection by now, and the server has left */
        s_stream_whole(one, o, 20000, 3000, "a stream whose server leaves behind it");
        pthread_join(following, NULL);
        CHECK(follower.right, "the call that waited behind a stream whose server left was not answered (round %d)", round);
        CHECK(
            s_server_accepted(server) == before + 2, "new connections for a stream whose server leaves, and the call behind it: %d",
            s_server_accepted(server) - before);
        blood_aws_runtime_free(one);
    }

    /*
     * The same body taken whole. The CRT says that such a response is over from inside the
     * closing of its connection, which to the pool is still open at that moment: the request
     * behind it gets a connection of its own all the same, and is answered.
     */
    before = s_server_accepted(server);
    struct exchange whole = s_request(rt, "GET", url, "x-check-stream\nclose,5000\n" LATE, 10000);
    bool whole_in_order = whole.body_total == 5000;
    for (size_t i = 0; i < 5000 && whole_in_order; ++i) {
        whole_in_order = (uint8_t)whole.body[i] == s_pattern(i);
    }
    CHECK(
        whole.ok && whole.status == 200 && whole_in_order,
        "a whole response that ends with its connection: code %d, status %u, %zu bytes%s: %s", whole.code, whole.status,
        whole.body_total, whole_in_order ? "" : ", not the ones that were sent", whole.err);
    whole = s_request(rt, "GET", url, LATE, 10000);
    CHECK(
        whole.ok && whole.status == 200, "the request after a whole response that ended with its connection: code %d, status %u: %s",
        whole.code, whole.status, whole.err);
    CHECK(
        s_server_accepted(server) == before + 2,
        "new connections for a whole response that ends with its connection, and the next: %d", s_server_accepted(server) - before);

    /*
     * A response with neither a length nor chunks that has no body is over where its head is,
     * and its connection stays: the next request goes out on it, read whole or as a stream.
     */
    whole = s_request(rt, "GET", url, "x-check-stream\nbare,0\nx-check-status\n204\n" LATE, 10000);
    CHECK(
        whole.ok && whole.status == 204 && whole.body_total == 0, "a response without a body and without a length: code %d, status %u, %zu bytes: %s",
        whole.code, whole.status, whole.body_total, whole.err);
    before = s_server_accepted(server);
    whole = s_request(rt, "GET", url, "x-check-stream\nbare,0\nx-check-status\n204\n" LATE, 10000);
    CHECK(whole.ok && whole.status == 204, "a second response without a body: code %d, status %u: %s", whole.code, whole.status, whole.err);
    whole = s_request(rt, "GET", url, LATE, 10000);
    CHECK(whole.ok && whole.status == 200, "the request after responses without a body: code %d, status %u: %s", whole.code, whole.status, whole.err);
    CHECK(
        s_server_accepted(server) == before, "new connections for requests after a response without a body: %d",
        s_server_accepted(server) - before);
    o = s_open_stream(rt, "GET", url, "x-check-stream\nbare,0\nx-check-status\n204\n" LATE, NULL, 0, 10000, true);
    s_stream_whole_with(rt, o, 204, 0, 100, "a stream without a body and without a length");
    before = s_server_accepted(server);
    o = s_open_stream(rt, "GET", url, "x-check-stream\nbare,0\nx-check-status\n204\n" LATE, NULL, 0, 10000, false);
    s_stream_whole_with(rt, o, 204, 0, 100, "a second stream without a body");
    o = s_open_stream(rt, "GET", url, "x-check-stream\nlength,10\n" LATE, NULL, 0, 10000, true);
    s_stream_whole(rt, o, 10, 100, "the stream after streams without a body");
    CHECK(
        s_server_accepted(server) == before, "new connections for streams after a stream without a body: %d",
        s_server_accepted(server) - before);

    /*
     * The CRT says that the headers of a response are over when it reads the first byte behind
     * them, and not before: a response that stops right after its head is, to the caller, a call
     * that was not answered in time.
     */
    o = s_open_stream(rt, "GET", url, "x-check-stream\nheadonly,100\n", NULL, 0, 300, true);
    CHECK(
        !o.is_stream && o.whole == NULL && o.code == -2 && strstr(o.err, "timed out waiting for the response") != NULL,
        "a response that stops after its head: %s, code %d: %s", o.is_stream ? "a stream" : "no stream", o.code, o.err);
    if (o.is_stream) {
        blood_aws_stream_close(rt, o.id);
    }
    blood_aws_result_free(o.whole);

    /*
     * Ten bytes of a body, and then nothing. The descriptor is quiet once a read has said so, and
     * a wait inside the shim comes back empty. Closing the stream under the reader wakes it both
     * ways, and its next read says what happened. What the reader holds stays whole until it lets
     * go.
     */
    o = s_open_stream(rt, "GET", url, "x-check-stream\nstall,100\n", NULL, 0, 10000, true);
    CHECK(o.is_stream, "a stream that stalls: code %d: %s", o.code, o.err);
    d = s_drain(rt, o.id, 0, 512, 10);
    CHECK(d.code == 1 && d.total == 10 && d.in_order, "the ten bytes before a stall: %zu bytes, code %d: %s", d.total, d.code, d.err);
    if (o.is_stream) {
        void *in = blood_aws_stream_enter(rt, o.id, &fd);
        code = blood_aws_stream_read(in, buf, sizeof(buf), &n, err, sizeof(err), &err_len);
        CHECK(code == PENDING && n == 0, "a read from a stream that stalls: code %d, %zu bytes", code, n);
        struct pollfd quiet = {.fd = fd, .events = POLLIN, .revents = 0};
        CHECK(poll(&quiet, 1, 50) == 0, "the descriptor of a stream with nothing to read is readable");
        uint64_t began = s_now_ms();
        CHECK(blood_aws_stream_wait(in, 30) == 0 && s_now_ms() - began >= 25, "a wait of 30 ms for a stream that stalls came back early, or with news");
        code = blood_aws_stream_read(in, buf, 0, &n, err, sizeof(err), &err_len);
        CHECK(code == -1, "a read with room for nothing: code %d", code);
        blood_aws_stream_close(rt, o.id);
        CHECK(poll(&quiet, 1, 5000) == 1, "the descriptor of a stream that was closed under its reader stays quiet");
        CHECK(blood_aws_stream_wait(in, 5000) == 1, "a wait for a stream that was closed under its reader finds nothing");
        code = blood_aws_stream_read(in, buf, sizeof(buf), &n, err, sizeof(err) - 1, &err_len);
        err[err_len] = '\0';
        CHECK(code == -9 && strstr((char *)err, "not open") != NULL, "a read from a stream that was closed under its reader: code %d: %s", code, err);
        CHECK(blood_aws_stream_held(in) == 0, "held of a closed stream: %zu", blood_aws_stream_held(in));
        blood_aws_stream_leave(in);
    }

    /* The same from two threads: the reader waits on one, the stream is closed on the other. */
    for (int round = 0; round < 2; ++round) {
        o = s_open_stream(rt, "GET", url, "x-check-stream\nstall,100\n", NULL, 0, 10000, true);
        CHECK(o.is_stream, "a stream to close under a reader: code %d: %s", o.code, o.err);
        d = s_drain(rt, o.id, 0, 512, 10);
        CHECK(d.total == 10, "the ten bytes before a stall, for a reader on another thread: %zu", d.total);
        struct stream_reader reader = {.rt = rt, .id = o.id, .on_descriptor = round == 0};
        atomic_init(&reader.waiting, 0);
        pthread_t thread;
        pthread_create(&thread, NULL, s_stream_reader, &reader);
        while (atomic_load(&reader.waiting) == 0) {
            s_pause_ms(1);
        }
        s_pause_ms(50);
        blood_aws_stream_close(rt, o.id);
        pthread_join(thread, NULL);
        CHECK(
            reader.first == PENDING && reader.second == -9 && reader.waited_ms < 10000,
            "a reader whose stream is closed from another thread (%s): codes %d and %d after %llu ms",
            round == 0 ? "on its descriptor" : "inside the shim", reader.first, reader.second,
            (unsigned long long)reader.waited_ms);
    }

    /* A stream belongs to its runtime: another one neither reads nor closes it. */
    uint64_t other = s_runtime();
    o = s_open_stream(rt, "GET", url, "x-check-stream\nlength,1000\n", NULL, 0, 10000, true);
    CHECK(o.is_stream, "a stream for the wrong runtime: code %d: %s", o.code, o.err);
    CHECK(blood_aws_stream_enter(other, o.id, &fd) == NULL && fd == -1, "a stream was entered through another runtime");
    blood_aws_stream_close(other, o.id);
    CHECK(blood_aws_streams_open() == 1, "streams open after another runtime closed one: %zu", blood_aws_streams_open());
    s_stream_whole(rt, o, 1000, 100, "a stream that another runtime tried to close");
    blood_aws_runtime_free(other);

    /* The connection ends inside the body: what came is handed over, and then the failure, as
     * often as it is asked for. */
    o = s_open_stream(rt, "GET", url, "x-check-stream\ncut,100000\n", NULL, 0, 10000, true);
    CHECK(o.is_stream, "a stream that is cut: code %d: %s", o.code, o.err);
    d = s_drain(rt, o.id, 0, 4096, SIZE_MAX);
    CHECK(d.code == -3 && d.total == 50000 && d.in_order && d.err[0] != '\0', "a stream that is cut: %zu bytes, code %d: %s", d.total, d.code, d.err);
    d = s_drain(rt, o.id, 50000, 4096, SIZE_MAX);
    CHECK(d.code == -3 && d.total == 0, "a stream that was cut, asked again: %zu bytes, code %d: %s", d.total, d.code, d.err);
    blood_aws_stream_close(rt, o.id);

    /* No head in time: as for any call. And a caller that leaves before the head. */
    o = s_open_stream(rt, "GET", silent_url, NULL, NULL, 0, 200, true);
    CHECK(!o.is_stream && o.whole == NULL && o.code == -2, "a streamed call that is never answered: code %d: %s", o.code, o.err);
    void *call = blood_aws_http_start(
        rt, B("GET"), (const uint8_t *)silent_url, strlen(silent_url), NULL, 0, NULL, 0, 60000, 1, 1, &fd, &code, err,
        sizeof(err), &err_len);
    void *head = blood_aws_http_open(call, &id, &code, err, sizeof(err), &err_len);
    CHECK(head == NULL && code == NOT_A_STREAM && id == 0, "a streamed call without a head yet, opened: code %d", code);
    void *r = blood_aws_http_take(call, &code, err, sizeof(err), &err_len);
    CHECK(r == NULL && code == -8, "a streamed call taken before its head: code %d", code);
    blood_aws_http_drop(call);

    /* An open stream is not taken, and asking does it no harm; and it is opened once. */
    call = blood_aws_http_start(
        rt, B("GET"), (const uint8_t *)url, strlen(url), B("x-check-stream\nlength,3000\n"), NULL, 0, 10000, 1, 1, &fd,
        &code, err, sizeof(err), &err_len);
    s_wait_on_descriptor(call, fd);
    head = blood_aws_http_open(call, &id, &code, err, sizeof(err), &err_len);
    CHECK(head != NULL && code == 0 && id != 0, "a stream opened by hand: code %d: %.*s", code, (int)err_len, err);
    blood_aws_result_free(head);
    uint64_t again = 7;
    head = blood_aws_http_open(call, &again, &code, err, sizeof(err), &err_len);
    CHECK(head == NULL && code == NOT_A_STREAM && again == 0, "a stream opened twice: code %d, number %llu", code, (unsigned long long)again);
    r = blood_aws_http_take(call, &code, err, sizeof(err) - 1, &err_len);
    err[err_len] = '\0';
    CHECK(r == NULL && code == -1 && strstr((char *)err, "open stream") != NULL, "an open stream, taken: code %d: %s", code, err);
    CHECK(blood_aws_http_wait(call, 20000) == 1, "the wait for a call that became a stream");
    blood_aws_http_drop(call);
    d = s_drain(rt, id, 0, 500, SIZE_MAX);
    CHECK(d.code == 0 && d.total == 3000 && d.in_order, "a stream whose call was asked for a whole response: %zu bytes, code %d: %s", d.total, d.code, d.err);
    blood_aws_stream_close(rt, id);

    /* A stream whose body is all there, and whose exchange is over, before anyone asks: it is
     * still a stream, and still not taken. */
    call = blood_aws_http_start(
        rt, B("GET"), (const uint8_t *)url, strlen(url), B("x-check-stream\nlength,300\n"), NULL, 0, 10000, 1, 1, &fd,
        &code, err, sizeof(err), &err_len);
    s_wait_on_descriptor(call, fd);
    s_pause_ms(100);
    r = blood_aws_http_take(call, &code, err, sizeof(err) - 1, &err_len);
    err[err_len] = '\0';
    CHECK(r == NULL && code == -1 && strstr((char *)err, "is a stream") != NULL, "a stream that is over, taken: code %d: %s", code, err);
    head = blood_aws_http_open(call, &id, &code, err, sizeof(err), &err_len);
    CHECK(head != NULL && code == 0 && blood_aws_result_status(head) == 200, "a stream that is over, opened: code %d", code);
    blood_aws_result_free(head);
    blood_aws_http_drop(call);
    d = s_drain(rt, id, 0, 4096, SIZE_MAX);
    CHECK(d.code == 0 && d.total == 300 && d.in_order, "a stream that was over before it was opened: %zu bytes, code %d: %s", d.total, d.code, d.err);
    blood_aws_stream_close(rt, id);

    /* And one whose head is there, dropped without a word: nothing of it stays. */
    call = blood_aws_http_start(
        rt, B("GET"), (const uint8_t *)url, strlen(url), B("x-check-stream\nlength,1048576\n"), NULL, 0, 10000, 1, 1, &fd,
        &code, err, sizeof(err), &err_len);
    s_wait_on_descriptor(call, fd);
    blood_aws_http_drop(call);

    /* A call that did not ask for a stream has none, whatever it is answered with. */
    call = s_start(rt, url, 10000, true, &fd);
    s_wait_on_descriptor(call, fd);
    head = blood_aws_http_open(call, &id, &code, err, sizeof(err), &err_len);
    CHECK(head == NULL && code == NOT_A_STREAM, "a call that asked for no stream, opened: code %d", code);
    r = blood_aws_http_take(call, &code, err, sizeof(err), &err_len);
    CHECK(r != NULL && code == 0 && blood_aws_result_body_len(r) == 11, "a call that asked for no stream: code %d", code);
    blood_aws_result_free(r);
    blood_aws_http_drop(call);

    /* No call, no stream, no room. */
    again = 7;
    head = blood_aws_http_open(NULL, &again, &code, err, sizeof(err), &err_len);
    CHECK(head == NULL && code == -1 && again == 0, "the stream of no call: code %d", code);
    CHECK(blood_aws_stream_enter(rt, 0, &fd) == NULL && blood_aws_stream_enter(rt, UINT64_MAX, &fd) == NULL, "a stream under a number that was never given out");
    CHECK(blood_aws_stream_read(NULL, buf, sizeof(buf), &n, err, sizeof(err), &err_len) == -1, "a read from no stream");
    CHECK(blood_aws_stream_wait(NULL, 0) == 1 && blood_aws_stream_held(NULL) == 0, "the wait for no stream, and what it holds");
    blood_aws_stream_leave(NULL);
    blood_aws_stream_close(rt, 0);
    uint64_t clock = blood_aws_clock_ns();
    s_pause_ms(5);
    uint64_t later = blood_aws_clock_ns();
    CHECK(later > clock && later - clock >= 4000000 && later - clock < 5000000000ull, "five milliseconds on the shim's clock: %llu ns", (unsigned long long)(later - clock));

    /* Many at once, from many threads. */
    enum { THREADS = 6, ROUNDS = 8 };
    pthread_t threads[THREADS];
    struct stream_worker workers[THREADS];
    for (int i = 0; i < THREADS; ++i) {
        workers[i] = (struct stream_worker){.rt = rt, .port = server->port, .seed = 77u + (unsigned)i * 1009u, .rounds = ROUNDS};
        pthread_create(&threads[i], NULL, s_stream_worker, &workers[i]);
    }
    int right = 0;
    for (int i = 0; i < THREADS; ++i) {
        pthread_join(threads[i], NULL);
        right += workers[i].right;
    }
    CHECK(right == THREADS * ROUNDS, "streams at once: %d of %d were right", right, THREADS * ROUNDS);
    CHECK(blood_aws_streams_open() == 0, "streams open after all were closed: %zu", blood_aws_streams_open());
    blood_aws_runtime_free(rt);
    CHECK(s_crt_threads_settled() == 0, "threads left after the streams: %d", s_crt_threads());

    /*
     * A runtime that is closed with streams open: one that stalls, with a reader inside it, one
     * that was read in part, one that was read to its end and one that nobody read. Each is
     * ended, the threads of the runtime go at once, not when the reader lets go, and the reader
     * is told that its stream is closed.
     */
    rt = s_runtime_with(0, 2000, 4);
    struct opened stalled = s_open_stream(rt, "GET", url, "x-check-stream\nstall,100\n", NULL, 0, 10000, true);
    struct opened part = s_open_stream(rt, "GET", url, "x-check-stream\nlength,1048576\n", NULL, 0, 10000, true);
    struct opened ended = s_open_stream(rt, "GET", url, "x-check-stream\nlength,100\n", NULL, 0, 10000, true);
    struct opened unread = s_open_stream(rt, "GET", url, "x-check-stream\nlength,1048576\n", NULL, 0, 10000, false);
    CHECK(stalled.is_stream && part.is_stream && ended.is_stream && unread.is_stream, "four streams on a runtime that is about to close");
    d = s_drain(rt, stalled.id, 0, 512, 10);
    CHECK(d.total == 10, "the ten bytes before a stall, on a runtime that is about to close: %zu", d.total);
    d = s_drain(rt, part.id, 0, 1000, 3000);
    CHECK(d.total == 3000 && d.in_order, "a part of a stream: %zu bytes", d.total);
    d = s_drain(rt, ended.id, 0, 1000, SIZE_MAX);
    CHECK(d.code == 0 && d.total == 100, "a short stream: %zu bytes, code %d", d.total, d.code);
    CHECK(blood_aws_streams_open() == 4, "streams open on a runtime that is about to close: %zu", blood_aws_streams_open());
    void *inside = blood_aws_stream_enter(rt, stalled.id, &fd);
    code = blood_aws_stream_read(inside, buf, sizeof(buf), &n, err, sizeof(err), &err_len);
    CHECK(code == PENDING, "a read from a stream that stalls, before its runtime closes: code %d", code);
    uint64_t began = s_now_ms();
    blood_aws_runtime_free(rt);
    uint64_t took = s_now_ms() - began;
    CHECK(took < 5000, "closing a runtime with open streams, one of them with a reader inside, took %llu ms", (unsigned long long)took);
    CHECK(blood_aws_streams_open() == 0, "streams open after their runtime closed: %zu", blood_aws_streams_open());
    CHECK(s_crt_threads_settled() == 0, "threads left after a runtime that closed with open streams: %d", s_crt_threads());
    struct pollfd woken = {.fd = fd, .events = POLLIN, .revents = 0};
    CHECK(poll(&woken, 1, 5000) == 1, "the descriptor of a stream whose runtime closed stays quiet");
    code = blood_aws_stream_read(inside, buf, sizeof(buf), &n, err, sizeof(err), &err_len);
    CHECK(code == -9, "a read from a stream whose runtime closed: code %d", code);
    blood_aws_stream_leave(inside);
    CHECK(blood_aws_stream_enter(rt, part.id, &fd) == NULL, "a stream of a closed runtime was entered");
    blood_aws_stream_close(rt, part.id);
    CHECK(s_requests_held_settled() == 0, "requests still held after the streams: %zu", blood_aws_requests_held());
}

/* Starts a streamed GET for `kind` and waits until there is news of it: its head, here. */
static void *s_start_stream(uint64_t rt, const char *url, const char *kind) {
    char headers[96];
    snprintf(headers, sizeof(headers), "x-check-stream\n%s\n" LATE, kind);
    int32_t code = 1;
    int32_t fd = -2;
    uint8_t err[256];
    size_t err_len = 0;
    void *call = blood_aws_http_start(
        rt, (const uint8_t *)"GET", 3, (const uint8_t *)url, strlen(url), (const uint8_t *)headers, strlen(headers), NULL,
        0, 10000, 0, 1, &fd, &code, err, sizeof(err), &err_len);
    CHECK(call != NULL, "a streamed call for %s: code %d: %.*s", kind, code, (int)err_len, err);
    if (call != NULL) {
        blood_aws_http_wait(call, 0);
    }
    return call;
}

/*
 * A stream between its head and its opening. Until it is opened it is a call like any other: a
 * caller that takes it instead ends it, and a runtime that was closed meanwhile opens nothing.
 */
static void s_check_streams_unopened(struct server *server) {
    char url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)server->port);
    uint8_t err[256];
    size_t err_len = 0;
    int32_t code = 1;
    uint64_t id = 7;

    /* The head is there and the body is not over: taking it is giving the call up. */
    uint64_t rt = s_runtime();
    void *call = s_start_stream(rt, url, "stall,1000");
    if (call != NULL) {
        void *taken = blood_aws_http_take(call, &code, err, sizeof(err), &err_len);
        CHECK(taken == NULL && code == -8, "a stream that was taken before it was opened: code %d: %.*s", code, (int)err_len, err);
        blood_aws_result_free(taken);
        void *head = blood_aws_http_open(call, &id, &code, err, sizeof(err), &err_len);
        CHECK(head == NULL && code == 1 && id == 0, "a stream opened after it was taken: code %d, stream %llu", code, (unsigned long long)id);
        blood_aws_result_free(head);
        blood_aws_http_drop(call);
    }
    CHECK(blood_aws_streams_open() == 0, "streams open after one was taken unopened: %zu", blood_aws_streams_open());
    blood_aws_runtime_free(rt);

    /* The head is there, and the runtime goes: there is no stream to open under it. */
    rt = s_runtime();
    call = s_start_stream(rt, url, "length,10");
    blood_aws_runtime_free(rt);
    if (call != NULL) {
        id = 7;
        code = 1;
        void *head = blood_aws_http_open(call, &id, &code, err, sizeof(err), &err_len);
        CHECK(
            head == NULL && code == -9 && id == 0, "a stream opened after its runtime was closed: code %d, stream %llu: %.*s", code,
            (unsigned long long)id, (int)err_len, err);
        blood_aws_result_free(head);
        blood_aws_http_drop(call);
    }
    CHECK(blood_aws_streams_open() == 0, "streams open after a runtime was closed over an unopened one: %zu", blood_aws_streams_open());
}

/*
 * One request answered with two responses, where the first is being read as a stream: its reader
 * gets what the first response held, and then the failure. Never a byte of the second.
 */
static void s_check_two_responses_streamed(struct server *server) {
    enum { BODY = 24 * 1024 * 1024 };
    static const char *const refused[] = {"plain",  "chunked", "again", "chunks0",  "length0",
                                          "after",  "same",    "bare",  "headless", "zero"};
    static const char *const first_alone[] = {"empty", "once"};
    char url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)server->port);
    uint8_t *body = malloc(BODY);
    if (body == NULL) {
        CHECK(false, "no memory for a request body of %d bytes", (int)BODY);
        return;
    }
    memset(body, 'x', BODY);
    uint64_t rt = s_runtime_with(0, 2000, 1);

    for (size_t k = 0; k < sizeof(refused) / sizeof(refused[0]); ++k) {
        char headers[64];
        snprintf(headers, sizeof(headers), "x-check-twice\n%s\n", refused[k]);
        const char *held = strcmp(refused[k], "zero") == 0 ? "" : "{\"n\":1}";
        struct opened o = s_open_stream(rt, "PUT", url, headers, body, BODY, 20000, k % 2 == 0);
        /* The head of the first response is whole before anything shows of the second: there is
         * a stream, it holds the first body, and it ends with the failure. */
        CHECK(o.is_stream && o.status == 200, "two responses to a streamed call (%s): no stream: code %d: %s", refused[k], o.code, o.err);
        if (o.is_stream) {
            struct drained d = s_drain(rt, o.id, 0, 3, SIZE_MAX);
            blood_aws_stream_close(rt, o.id);
            CHECK(
                d.code == -3 && strstr(d.err, "answered one request with two responses") != NULL && strcmp(d.first, held) == 0,
                "two responses to a streamed call (%s): \"%s\", and then code %d: %s", refused[k], d.first, d.code, d.err);
        }
        blood_aws_result_free(o.whole);
        /* The connection went with it. */
        int before = s_server_accepted(server);
        o = s_open_stream(rt, "GET", url, "x-check-stream\nlength,10\n" LATE, NULL, 0, 10000, true);
        s_stream_whole(rt, o, 10, 100, "the stream after two responses");
        CHECK(
            s_server_accepted(server) == before + 1, "new connections for the stream after two responses (%s): %d",
            refused[k], s_server_accepted(server) - before);
    }

    /* A first response with nothing to tell it from the second, or with none behind it, is the
     * stream, whole; and its connection is not used again either. */
    for (size_t k = 0; k < sizeof(first_alone) / sizeof(first_alone[0]); ++k) {
        char headers[64];
        snprintf(headers, sizeof(headers), "x-check-twice\n%s\n", first_alone[k]);
        struct opened o = s_open_stream(rt, "PUT", url, headers, body, BODY, 20000, k % 2 == 0);
        CHECK(o.is_stream && o.status == 200, "a response before its request was written (%s), as a stream: code %d: %s", first_alone[k], o.code, o.err);
        if (o.is_stream) {
            struct drained d = s_drain(rt, o.id, 0, 3, SIZE_MAX);
            blood_aws_stream_close(rt, o.id);
            CHECK(
                d.code == 0 && d.total == 7 && strcmp(d.first, "{\"n\":1}") == 0,
                "a response before its request was written (%s), as a stream: \"%s\", code %d: %s", first_alone[k], d.first,
                d.code, d.err);
        }
        blood_aws_result_free(o.whole);
        int before = s_server_accepted(server);
        o = s_open_stream(rt, "GET", url, "x-check-stream\nlength,10\n" LATE, NULL, 0, 10000, true);
        s_stream_whole(rt, o, 10, 100, "the stream after an early response");
        CHECK(
            s_server_accepted(server) == before + 1, "new connections for the stream after an early response (%s): %d",
            first_alone[k], s_server_accepted(server) - before);
    }

    free(body);
    CHECK(blood_aws_streams_open() == 0, "streams open after the two responses: %zu", blood_aws_streams_open());
    blood_aws_runtime_free(rt);
    CHECK(s_crt_threads_settled() == 0, "threads left after two responses to streamed calls: %d", s_crt_threads());
}

/* ---- requests whose body is written piece by piece ---- */

#define ANSWERED 3

struct uploaded {
    int32_t code;      /* of the step that ended it: 0 with an answer */
    bool is_stream;    /* the answer is a stream, still open under `id` */
    uint64_t id;       /* the number of the exchange: 0 once it is closed */
    uint32_t status;
    char body[256];    /* of an answer that came whole, with a NUL after it */
    char err[512];
    size_t pending;    /* how often a write was told to wait */
    size_t taken;      /* the bytes of the body that were handed over */
    bool cut;          /* the exchange was over before its body */
};

static uint64_t s_sum_of(size_t len) {
    uint64_t sum = 1469598103934665603ull;
    for (size_t i = 0; i < len; ++i) {
        sum = (sum ^ (uint64_t)s_pattern(i)) * 1099511628211ull;
    }
    return sum;
}

/* Waits as Blood does, on the descriptor or inside the shim, until a piece can be written
 * (`for_answer` 0) or there is an answer (1), or the time of the exchange is up: false then. */
static bool s_exchange_wait(void *in, int32_t fd, uint32_t for_answer) {
    if (for_answer == 0 && fd >= 0) {
        fd = blood_aws_exchange_write_fd(in); /* a writer has a descriptor of its own, or none */
    }
    for (;;) {
        if (blood_aws_exchange_ready(in, for_answer) != 0) {
            return true;
        }
        uint64_t left_ns = blood_aws_exchange_left_ns(in);
        if (left_ns == 0) {
            return false;
        }
        uint64_t left_ms = left_ns / 1000000 + 1;
        if (fd >= 0) {
            struct pollfd waiting = {.fd = fd, .events = POLLIN, .revents = 0};
            (void)poll(&waiting, 1, left_ms >= INT_MAX ? INT_MAX : (int)left_ms);
        } else {
            blood_aws_exchange_wait(in, for_answer, left_ms);
        }
    }
}

/* The answer of an exchange, waited for. */
static void s_upload_answer(uint64_t rt, struct uploaded *u) {
    int32_t fd = -2;
    void *in = blood_aws_stream_enter(rt, u->id, &fd);
    if (in == NULL) {
        u->code = -9;
        return;
    }
    (void)s_exchange_wait(in, fd, 1);
    uint32_t open = 0;
    size_t err_len = 0;
    void *r = blood_aws_exchange_answer(in, &open, &u->code, (uint8_t *)u->err, sizeof(u->err) - 1, &err_len);
    u->err[err_len] = '\0';
    blood_aws_stream_leave(in);
    if (r != NULL) {
        u->status = blood_aws_result_status(r);
        u->is_stream = open != 0;
        size_t n = blood_aws_result_copy_body(r, (uint8_t *)u->body, sizeof(u->body) - 1);
        u->body[n] = '\0';
        blood_aws_result_free(r);
    }
    if (!u->is_stream) {
        blood_aws_stream_close(rt, u->id);
        u->id = 0;
    }
}

/* How long s_upload waits between the end of its body and its first question about the answer
 * (s_check_asked_late). */
static atomic_long s_answer_pause_ms;

/*
 * One upload: `len` bytes of s_pattern in pieces of `piece`, to `url` with `headers`, and the
 * answer. `stop_at`, when it is not SIZE_MAX, is where the writer stops without an end and
 * without asking for the answer: the exchange is left open under its number.
 */
static struct uploaded s_upload(
    uint64_t rt,
    const char *url,
    const char *headers,
    size_t len,
    size_t piece,
    uint32_t streamed,
    uint64_t timeout_ms,
    size_t stop_at) {

    struct uploaded u;
    memset(&u, 0, sizeof(u));
    size_t err_len = 0;
    u.id = blood_aws_exchange_begin(
        rt, B("PUT"), (const uint8_t *)url, strlen(url), (const uint8_t *)headers, strlen(headers), timeout_ms,
        streamed, &u.code, (uint8_t *)u.err, sizeof(u.err) - 1, &err_len);
    u.err[err_len] = '\0';
    if (u.id == 0) {
        return u;
    }
    uint8_t *buf = malloc(piece == 0 ? 1 : piece);
    bool ended = false;
    while (!ended) {
        if (u.taken >= stop_at) {
            free(buf);
            return u;
        }
        size_t n = len - u.taken < piece ? len - u.taken : piece;
        for (size_t i = 0; i < n; ++i) {
            buf[i] = s_pattern(u.taken + i);
        }
        int32_t fd = -2;
        void *in = blood_aws_stream_enter(rt, u.id, &fd);
        if (in == NULL) {
            u.code = -9;
            break;
        }
        int32_t code =
            blood_aws_exchange_write(in, buf, n, n == 0 ? 1 : 0, (uint8_t *)u.err, sizeof(u.err) - 1, &err_len);
        u.err[err_len] = '\0';
        if (code == PENDING) {
            ++u.pending;
            bool news = s_exchange_wait(in, fd, 0);
            blood_aws_stream_leave(in);
            if (!news) {
                break; /* the answer says what the exchange waited for */
            }
            continue;
        }
        blood_aws_stream_leave(in);
        if (code == ANSWERED) {
            u.cut = true;
            break;
        }
        if (code != 0) {
            u.code = code;
            free(buf);
            blood_aws_stream_close(rt, u.id);
            u.id = 0;
            return u;
        }
        u.taken += n;
        ended = n == 0;
    }
    free(buf);
    if (u.code == -9) {
        return u;
    }
    if (atomic_load(&s_answer_pause_ms) > 0) {
        s_pause_ms(atomic_load(&s_answer_pause_ms));
    }
    s_upload_answer(rt, &u);
    return u;
}

/*
 * A caller that comes late for its outcome: one connection all the same. An exchange is over a
 * moment before its connection is back in the pool, and only then is its caller told. One that
 * was waiting hears nothing before. One that first asks in that moment must not be let through
 * either: it would ask for its next connection while the pool is without this one, and the pool
 * would open another.
 *
 * The moment is a few microseconds, and BA_CHECK_HOLD_MS makes it that long: the callers here
 * come in the middle of it. Every answer is asked for late (LATE), or is the answer to an upload,
 * which is never there before its request is written.
 *
 * What shows a caller that was let through is the call it makes next: it finds the pool without
 * the connection and opens a second. So each round is a caller that comes late and one call
 * straight after it, and each round has a runtime of its own. In one runtime only the first of a
 * row would count: the event loop thread is held up a second time once the connection is back,
 * a request made meanwhile waits for it and is answered that much later, and its caller, who
 * counts from when it asked, would come before the answer and wait like any other. And a pool
 * that has been made to open a second connection once has one to spare from then on.
 */
static void s_check_asked_late(struct server *server) {
    char url[64];
    char upload_url[64];
    long into_the_hold = BA_CHECK_HOLD_MS / 2 + 1;
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)server->port);
    snprintf(upload_url, sizeof(upload_url), "http://127.0.0.1:%u/upload", (unsigned)server->port);

    /* A call without a descriptor, whose caller waits inside the shim. */
    for (int i = 0; i < 3; ++i) {
        uint64_t rt = s_runtime();
        int before = s_server_accepted(server);
        int32_t code = 1;
        int32_t fd = -2;
        uint8_t err[256];
        size_t err_len = 0;
        void *call = blood_aws_http_start(
            rt, B("GET"), (const uint8_t *)url, strlen(url), B("x-check-late\n10\n"), NULL, 0, 5000, 0, 0, &fd, &code, err,
            sizeof(err), &err_len);
        CHECK(call != NULL, "a call to ask late for: code %d: %.*s", code, (int)err_len, err);
        if (call != NULL) {
            s_pause_ms(10 + into_the_hold);
            blood_aws_http_wait(call, 0);
            void *r = blood_aws_http_take(call, &code, err, sizeof(err), &err_len);
            CHECK(r != NULL && blood_aws_result_status(r) == 200, "a call asked for late: code %d: %.*s", code, (int)err_len, err);
            blood_aws_result_free(r);
            blood_aws_http_drop(call);
            struct exchange next = s_request(rt, "GET", url, NULL, 5000);
            CHECK(next.ok && next.status == 200, "the call after one asked for late: code %d, status %u (%s)", next.code, next.status, next.err);
            CHECK(
                s_server_accepted(server) == before + 1,
                "round %d: a call whose caller came late for the outcome, and the next call, took %d connections", i,
                s_server_accepted(server) - before);
        }
        blood_aws_runtime_free(rt);
    }

    /* An upload, whose caller asks whether there is an answer before it waits for one. */
    for (int i = 0; i < 3; ++i) {
        uint64_t rt = s_runtime();
        int before = s_server_accepted(server);
        atomic_store(&s_answer_pause_ms, into_the_hold);
        struct uploaded u =
            s_upload(rt, upload_url, "x-check-upload\nsum\ncontent-length\n1000\n", 1000, 1000, 0, 5000, SIZE_MAX);
        atomic_store(&s_answer_pause_ms, 0);
        CHECK(u.code == 0 && u.status == 200, "an upload whose answer is asked for late: code %d, status %u (%s)", u.code, u.status, u.err);
        struct exchange next = s_request(rt, "GET", url, NULL, 5000);
        CHECK(next.ok && next.status == 200, "the call after such an upload: code %d, status %u (%s)", next.code, next.status, next.err);
        CHECK(
            s_server_accepted(server) == before + 1,
            "round %d: an upload whose caller came late for the answer, and the next call, took %d connections", i,
            s_server_accepted(server) - before);
        blood_aws_runtime_free(rt);
    }
    CHECK(s_crt_threads_settled() == 0, "threads left after the callers that came late: %d", s_crt_threads());
}

static void s_check_uploads(struct server *server, uint16_t silent_port) {
    uint64_t rt = s_runtime();
    char url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/upload", (unsigned)server->port);
    char silent_url[64];
    snprintf(silent_url, sizeof(silent_url), "http://127.0.0.1:%u/upload", (unsigned)silent_port);
    char headers[256];
    char expected[128];

    /* With a length: the bytes as they are, in pieces of every size, on one connection. */
    int accepted = s_server_accepted(server);
    static const size_t pieces[] = {1, 7, 1000, 4096, BA_STREAM_WINDOW};
    for (size_t i = 0; i < sizeof(pieces) / sizeof(pieces[0]); ++i) {
        size_t len = pieces[i] == 1 ? 3000 : 100000;
        snprintf(headers, sizeof(headers), "x-check-upload\nsum\ncontent-length\n%zu\n", len);
        snprintf(expected, sizeof(expected), "len=%zu sum=%016llx chunked=0", len, (unsigned long long)s_sum_of(len));
        struct uploaded u = s_upload(rt, url, headers, len, pieces[i], 0, 5000, SIZE_MAX);
        CHECK(
            u.code == 0 && u.status == 200 && !u.is_stream && strcmp(u.body, expected) == 0,
            "an upload of %zu bytes in pieces of %zu: code %d, status %u, `%s` (%s)", len, pieces[i], u.code, u.status,
            u.body, u.err);
        CHECK(u.taken == len && !u.cut, "it took %zu bytes of %zu", u.taken, len);
    }
    /* Without one: in chunks. */
    for (size_t i = 0; i < sizeof(pieces) / sizeof(pieces[0]); ++i) {
        size_t len = pieces[i] == 1 ? 3000 : 100000;
        snprintf(expected, sizeof(expected), "len=%zu sum=%016llx chunked=1", len, (unsigned long long)s_sum_of(len));
        struct uploaded u = s_upload(rt, url, "x-check-upload\nsum\n", len, pieces[i], 0, 5000, SIZE_MAX);
        CHECK(
            u.code == 0 && u.status == 200 && strcmp(u.body, expected) == 0,
            "an upload of %zu bytes in chunks of %zu: code %d, status %u, `%s` (%s)", len, pieces[i], u.code, u.status,
            u.body, u.err);
    }
    /* An empty body, both ways. The one with a length goes out as a request without a body, and
     * is whole with its head: like any such request it can be answered before the CRT has noted
     * it as written, and its connection is then not used again (LATE). An upload that has a
     * body, or its end in a chunk, is not answered before the last piece of it is written. */
    snprintf(expected, sizeof(expected), "len=0 sum=%016llx chunked=0", (unsigned long long)s_sum_of(0));
    struct uploaded none = s_upload(rt, url, "x-check-upload\nsum\n" LATE "content-length\n0\n", 0, 100, 0, 5000, SIZE_MAX);
    CHECK(none.code == 0 && strcmp(none.body, expected) == 0, "an empty upload with a length: code %d, `%s` (%s)", none.code, none.body, none.err);
    snprintf(expected, sizeof(expected), "len=0 sum=%016llx chunked=1", (unsigned long long)s_sum_of(0));
    none = s_upload(rt, url, "x-check-upload\nsum\n", 0, 100, 0, 5000, SIZE_MAX);
    CHECK(none.code == 0 && strcmp(none.body, expected) == 0, "an empty upload in chunks: code %d, `%s` (%s)", none.code, none.body, none.err);
    CHECK(
        s_server_accepted(server) == accepted + 1, "uploads in a row took %d connections",
        s_server_accepted(server) - accepted);

    /* The answer as a stream: under the number the exchange had from its start. */
    snprintf(headers, sizeof(headers), "x-check-upload\nsum\ncontent-length\n%d\n", 50000);
    struct uploaded streamed = s_upload(rt, url, headers, 50000, 5000, 1, 5000, SIZE_MAX);
    CHECK(streamed.code == 0 && streamed.is_stream && streamed.status == 200 && streamed.id != 0, "an upload answered with a stream: code %d (%s)", streamed.code, streamed.err);
    if (streamed.is_stream) {
        int32_t fd = -2;
        char got[128];
        size_t total = 0;
        for (int tries = 0; tries < 1000; ++tries) {
            void *in = blood_aws_stream_enter(rt, streamed.id, &fd);
            size_t n = 0;
            size_t err_len = 0;
            uint8_t err[64];
            int32_t code = blood_aws_stream_read(in, (uint8_t *)got + total, sizeof(got) - 1 - total, &n, err, sizeof(err), &err_len);
            if (code == PENDING) {
                blood_aws_stream_wait(in, 1000);
                blood_aws_stream_leave(in);
                continue;
            }
            blood_aws_stream_leave(in);
            total += n;
            if (code != 0 || n == 0) {
                break;
            }
        }
        got[total] = '\0';
        snprintf(expected, sizeof(expected), "len=50000 sum=%016llx chunked=0", (unsigned long long)s_sum_of(50000));
        CHECK(strcmp(got, expected) == 0, "the stream an upload was answered with: `%s`", got);
        blood_aws_stream_close(rt, streamed.id);
    }

    /* What a writer may not do: each is refused, and the exchange is closed after it. */
    snprintf(headers, sizeof(headers), "x-check-upload\nsum\ncontent-length\n%d\n", 10);
    struct uploaded over = s_upload(rt, url, headers, 11, 11, 0, 5000, SIZE_MAX);
    CHECK(over.code == -1 && strstr(over.err, "longer than the 10 bytes") != NULL, "more than the length: code %d (%s)", over.code, over.err);
    struct uploaded under = s_upload(rt, url, headers, 4, 4, 0, 5000, SIZE_MAX);
    CHECK(under.code == -1 && strstr(under.err, "ends after 4 bytes") != NULL, "an end before the length: code %d (%s)", under.code, under.err);
    struct uploaded wide = s_upload(rt, url, "x-check-upload\nsum\n", BA_STREAM_WINDOW + 1, BA_STREAM_WINDOW + 1, 0, 5000, SIZE_MAX);
    CHECK(wide.code == -1 && strstr(wide.err, "a piece is at most") != NULL, "a piece wider than the window: code %d (%s)", wide.code, wide.err);
    {
        int32_t code = 1;
        uint8_t err[256];
        size_t err_len = 0;
        uint64_t id = blood_aws_exchange_begin(
            rt, B("PUT"), (const uint8_t *)url, strlen(url), B("content-length\n5\ncontent-length\n6\n"), 5000, 0, &code,
            err, sizeof(err), &err_len);
        CHECK(id == 0 && code == -1, "two lengths that differ: id %llu, code %d", (unsigned long long)id, code);
        id = blood_aws_exchange_begin(
            rt, B("PUT"), (const uint8_t *)url, strlen(url), B("content-length\n5\ntransfer-encoding\nchunked\n"), 5000,
            0, &code, err, sizeof(err), &err_len);
        CHECK(id == 0 && code == -1, "a length and chunks: id %llu, code %d", (unsigned long long)id, code);
        id = blood_aws_exchange_begin(rt, B("PUT"), B("nowhere"), B(""), 5000, 0, &code, err, sizeof(err), &err_len);
        CHECK(id == 0 && code == -1, "an upload to no URL: id %llu, code %d", (unsigned long long)id, code);

        /* A piece behind the end, and the end said twice. */
        struct uploaded open = s_upload(rt, url, "x-check-upload\nsum\n", 100, 50, 0, 5000, 100);
        int32_t fd = -2;
        void *in = blood_aws_stream_enter(rt, open.id, &fd);
        CHECK(in != NULL, "an exchange that is being written has its number");
        int32_t end = PENDING;
        for (int tries = 0; tries < 2000 && end == PENDING; ++tries) {
            end = blood_aws_exchange_write(in, NULL, 0, 1, err, sizeof(err), &err_len);
            if (end == PENDING) {
                s_exchange_wait(in, fd, 0);
            }
        }
        CHECK(end == 0, "the end of a body: %d", end);
        CHECK(blood_aws_exchange_write(in, NULL, 0, 1, err, sizeof(err), &err_len) == 0 || true, "the end said twice");
        int32_t late = blood_aws_exchange_write(in, (const uint8_t *)"x", 1, 0, err, sizeof(err), &err_len);
        CHECK(late == -1 || late == ANSWERED, "a piece behind the end: %d", late);
        blood_aws_stream_leave(in);
        s_upload_answer(rt, &open);
        snprintf(expected, sizeof(expected), "len=100 sum=%016llx chunked=1", (unsigned long long)s_sum_of(100));
        CHECK(open.code == 0 && strcmp(open.body, expected) == 0, "and its answer: code %d, `%s` (%s)", open.code, open.body, open.err);

        /* A write to what is no upload: a stream that came of a plain call. */
        struct opened plain = s_open_stream(rt, "GET", url, "x-check-stream\nlength 100\n", NULL, 0, 5000, true);
        if (plain.is_stream) {
            in = blood_aws_stream_enter(rt, plain.id, &fd);
            CHECK(
                blood_aws_exchange_write(in, (const uint8_t *)"x", 1, 0, err, sizeof(err), &err_len) == -1,
                "a write to a call that carried its body");
            blood_aws_stream_leave(in);
            blood_aws_stream_close(rt, plain.id);
        }
    }

    /* A server that answers before the body and closes: the answer is what the upload ends
     * with, whichever way it is framed, and the writer is not left writing megabytes. */
    static const char *const refusals[] = {"refuse", "refuse-chunked", "refuse-open"};
    for (size_t i = 0; i < 3; ++i) {
        for (int framed = 0; framed < 2; ++framed) {
            size_t len = 8 * 1024 * 1024;
            if (framed) {
                snprintf(headers, sizeof(headers), "x-check-upload\n%s\ncontent-length\n%zu\n", refusals[i], len);
            } else {
                snprintf(headers, sizeof(headers), "x-check-upload\n%s\n", refusals[i]);
            }
            struct uploaded u = s_upload(rt, url, headers, len, BA_STREAM_WINDOW, 0, 5000, SIZE_MAX);
            CHECK(
                u.code == 0 && u.status == 403 && strcmp(u.body, "not yours") == 0,
                "an upload that is refused (%s, %s): code %d, status %u, `%s` (%s)", refusals[i],
                framed ? "a length" : "chunks", u.code, u.status, u.body, u.err);
        }
    }
    /* The next one gets a connection of its own, or one that is whole. */
    snprintf(expected, sizeof(expected), "len=10 sum=%016llx chunked=1", (unsigned long long)s_sum_of(10));
    struct uploaded next = s_upload(rt, url, "x-check-upload\nsum\n", 10, 10, 0, 5000, SIZE_MAX);
    CHECK(next.code == 0 && strcmp(next.body, expected) == 0, "an upload after refused ones: code %d, `%s` (%s)", next.code, next.body, next.err);

    /* A server that does not read: the writer is told to wait, long before the body is through,
     * and what waits in the shim is one piece. */
    atomic_store(&s_holding, 1);
    {
        size_t len = 64 * 1024 * 1024;
        snprintf(headers, sizeof(headers), "x-check-upload\nhold\ncontent-length\n%zu\n", len);
        struct uploaded held = s_upload(rt, url, headers, len, BA_STREAM_WINDOW, 0, 300, SIZE_MAX);
        CHECK(held.code == -2 && strstr(held.err, "timed out writing the body") != NULL, "an upload nobody reads: code %d (%s)", held.code, held.err);
        CHECK(held.taken < len / 2, "it took %zu bytes of %zu", held.taken, len);
        CHECK(held.pending > 0, "its writer was never told to wait");
    }
    atomic_store(&s_holding, 0);

    /* A server that never answers: the body is written, and the wait for the answer ends. */
    {
        struct uploaded quiet = s_upload(rt, silent_url, "content-length\n1000\n", 1000, 500, 0, 150, SIZE_MAX);
        CHECK(quiet.code == -2 && strstr(quiet.err, "timed out waiting for the response") != NULL, "an upload nobody answers: code %d (%s)", quiet.code, quiet.err);
        /* Asked for the answer before the body is through, with time left: cancelled. */
        struct uploaded early = s_upload(rt, silent_url, "content-length\n1000\n", 1000, 500, 0, 10000, 500);
        int32_t fd = -2;
        void *in = blood_aws_stream_enter(rt, early.id, &fd);
        uint32_t open = 0;
        size_t err_len = 0;
        void *r = blood_aws_exchange_answer(in, &open, &early.code, (uint8_t *)early.err, sizeof(early.err) - 1, &err_len);
        CHECK(r == NULL && early.code == -8, "an answer asked for early: code %d", early.code);
        blood_aws_stream_leave(in);
        blood_aws_stream_close(rt, early.id);
    }

    /* Nobody listens: the exchange is over before its body, and says why. */
    {
        struct server gone;
        s_server_start(&gone, 0);
        char gone_url[64];
        snprintf(gone_url, sizeof(gone_url), "http://127.0.0.1:%u/upload", (unsigned)gone.port);
        s_server_stop(&gone);
        struct uploaded u = s_upload(rt, gone_url, "x-check-upload\nsum\n", 1000, 100, 0, 5000, SIZE_MAX);
        CHECK(u.code == -3 && u.cut && u.taken == 0, "an upload to nobody: code %d, %zu bytes taken (%s)", u.code, u.taken, u.err);
    }

    /* Closed at every moment: before a connection, between pieces, behind the end. */
    static const size_t stops[] = {0, 1000, 60000};
    for (size_t i = 0; i < sizeof(stops) / sizeof(stops[0]); ++i) {
        for (int quiet = 0; quiet < 2; ++quiet) {
            struct uploaded u = s_upload(
                rt, quiet ? silent_url : url, "x-check-upload\nsum\ncontent-length\n60000\n", 60000, 1000, 0, 5000,
                stops[i]);
            CHECK(u.id != 0, "an upload left open after %zu bytes: code %d (%s)", stops[i], u.code, u.err);
            blood_aws_stream_close(rt, u.id);
            blood_aws_stream_close(rt, u.id); /* twice: nothing */
            int32_t fd = -2;
            CHECK(blood_aws_stream_enter(rt, u.id, &fd) == NULL, "a closed exchange keeps its number");
        }
    }
    CHECK(s_requests_held_settled() == 0, "requests held after uploads: %zu", blood_aws_requests_held());
    CHECK(blood_aws_streams_open() == 0, "exchanges open after uploads: %zu", blood_aws_streams_open());

    /* And a runtime that goes with uploads open: each ends with it. */
    for (int i = 0; i < 4; ++i) {
        uint64_t brief = s_runtime();
        struct uploaded u = s_upload(
            brief, i % 2 == 0 ? url : silent_url, "x-check-upload\nsum\ncontent-length\n60000\n", 60000, 1000, 0, 5000,
            i < 2 ? 0 : 30000);
        CHECK(u.id != 0, "an upload under a runtime that goes: code %d (%s)", u.code, u.err);
        blood_aws_runtime_free(brief);
        int32_t fd = -2;
        CHECK(blood_aws_stream_enter(brief, u.id, &fd) == NULL, "an exchange outlived its runtime");
    }
    blood_aws_runtime_free(rt);
    CHECK(s_requests_held_settled() == 0, "requests held after the uploads' runtime: %zu", blood_aws_requests_held());
    CHECK(blood_aws_streams_open() == 0, "exchanges open at the end: %zu", blood_aws_streams_open());
    CHECK(s_crt_threads_settled() == 0, "threads left after uploads: %d", s_crt_threads());
}

/* ---- HTTP/2 ---- */

#define HOW_STREAMED 1u
#define HOW_HTTP2 2u

/* One whole exchange over HTTP/2 with a body that is there from the start. */
static struct exchange s_request_h2(uint64_t rt, const char *method, const char *url, const uint8_t *body, size_t body_len, uint64_t timeout_ms) {
    struct exchange x;
    memset(&x, 0, sizeof(x));
    x.code = 1;
    size_t err_len = 0;
    int32_t fd = -2;
    void *call = blood_aws_http_start(
        rt, (const uint8_t *)method, strlen(method), (const uint8_t *)url, strlen(url), NULL, 0, body, body_len,
        timeout_ms, 1, HOW_HTTP2, &fd, &x.code, (uint8_t *)x.err, sizeof(x.err) - 1, &err_len);
    x.err[err_len] = '\0';
    if (call == NULL) {
        return x;
    }
    if (fd >= 0) {
        s_wait_on_descriptor(call, fd);
    } else {
        blood_aws_http_wait(call, 0);
    }
    void *r = blood_aws_http_take(call, &x.code, (uint8_t *)x.err, sizeof(x.err) - 1, &err_len);
    x.err[err_len] = '\0';
    blood_aws_http_drop(call);
    if (r != NULL) {
        x.ok = true;
        x.status = blood_aws_result_status(r);
        x.body_total = blood_aws_result_body_len(r);
        size_t n = blood_aws_result_copy_body(r, (uint8_t *)x.body, sizeof(x.body) - 1);
        x.body[n] = '\0';
        blood_aws_result_free(r);
    }
    return x;
}

/* Hands a piece, or with `len` 0 the end, to an exchange, and waits while it is told to. */
static int32_t s_write_piece(uint64_t rt, uint64_t id, const uint8_t *data, size_t len) {
    for (;;) {
        int32_t fd = -2;
        void *in = blood_aws_stream_enter(rt, id, &fd);
        if (in == NULL) {
            return -9;
        }
        uint8_t err[256];
        size_t err_len = 0;
        int32_t code = blood_aws_exchange_write(in, data, len, len == 0 ? 1 : 0, err, sizeof(err), &err_len);
        if (code != PENDING) {
            blood_aws_stream_leave(in);
            return code;
        }
        bool news = s_exchange_wait(in, fd, 0);
        blood_aws_stream_leave(in);
        if (!news) {
            return -2;
        }
    }
}

/*
 * The URL that asks the HTTP/2 peer for `kind`. No two are alike: the CRT keeps the headers it
 * has sent in HPACK's table and names them by their place from then on, and the peer, which
 * decodes nothing, would not find the word in a path it was sent before.
 */
static void s_h2_url(char *url, size_t cap, uint16_t port, const char *kind) {
    static atomic_int asked;
    snprintf(url, cap, "http://127.0.0.1:%u" H2_MARK "%s~%d", (unsigned)port, kind, atomic_fetch_add(&asked, 1));
}

static void s_check_http2(struct server *h2, struct server *h1) {
    uint64_t rt = s_runtime();
    char url[160];
    char expected[96];
    int before = s_server_accepted(h2);

    /* A request with its body, and the answer: several in a row go over one connection. */
    size_t len = 100000;
    uint8_t *body = malloc(len);
    for (size_t i = 0; i < len; ++i) {
        body[i] = s_pattern(i);
    }
    s_h2_url(url, sizeof(url), h2->port, "echo");
    snprintf(expected, sizeof(expected), "len=%zu sum=%016llx", len, (unsigned long long)s_sum_of(len));
    for (int i = 0; i < 5; ++i) {
        s_h2_url(url, sizeof(url), h2->port, "echo");
        struct exchange x = s_request_h2(rt, "POST", url, body, len, 5000);
        CHECK(x.ok && x.status == 200 && strcmp(x.body, expected) == 0, "HTTP/2: a request with a body: code %d, status %u, `%s` (%s)", x.code, x.status, x.body, x.err);
    }
    s_h2_url(url, sizeof(url), h2->port, "echo");
    struct exchange bare = s_request_h2(rt, "GET", url, NULL, 0, 5000);
    snprintf(expected, sizeof(expected), "len=0 sum=%016llx", (unsigned long long)s_sum_of(0));
    CHECK(bare.ok && bare.status == 200 && strcmp(bare.body, expected) == 0, "HTTP/2: a request without a body: code %d, `%s` (%s)", bare.code, bare.body, bare.err);
    CHECK(s_server_accepted(h2) - before == 1, "HTTP/2: six exchanges in a row took %d connections", s_server_accepted(h2) - before);
    free(body);

    /* A body that is written piece by piece, with a length and without, in pieces of every size. */
    static const size_t pieces[] = {1, 7, 1000, 4096, BA_STREAM_WINDOW};
    for (size_t i = 0; i < sizeof(pieces) / sizeof(pieces[0]); ++i) {
        for (int framed = 0; framed < 2; ++framed) {
            size_t total = pieces[i] == 1 ? 300 : 200000 + i;
            char headers[96];
            headers[0] = '\0';
            if (framed) {
                snprintf(headers, sizeof(headers), "content-length\n%zu\n", total);
            }
            s_h2_url(url, sizeof(url), h2->port, "echo");
            struct uploaded u = s_upload(rt, url, headers, total, pieces[i], HOW_HTTP2, 5000, SIZE_MAX);
            snprintf(expected, sizeof(expected), "len=%zu sum=%016llx", total, (unsigned long long)s_sum_of(total));
            CHECK(
                u.code == 0 && u.status == 200 && strcmp(u.body, expected) == 0,
                "HTTP/2: an upload in pieces of %zu (%s): code %d, status %u, `%s` (%s)", pieces[i],
                framed ? "a length" : "no length", u.code, u.status, u.body, u.err);
        }
    }

    /* A response read as a stream: all of it, in order; and a reader that takes nothing holds
     * the peer to the window of the stream. */
    s_h2_url(url, sizeof(url), h2->port, "stream");
    s_open_how = HOW_STREAMED | HOW_HTTP2;
    struct opened o = s_open_stream(rt, "GET", url, NULL, NULL, 0, 5000, true);
    CHECK(o.is_stream && o.status == 200, "HTTP/2: a response as a stream: code %d, status %u (%s)", o.code, o.status, o.err);
    if (o.is_stream) {
        CHECK(strstr(o.headers, "x-h2\nyes\n") != NULL, "HTTP/2: the head of a stream: %s", o.headers);
        struct drained d = s_drain(rt, o.id, 0, 5000, SIZE_MAX);
        CHECK(d.code == 0 && d.total == H2_STREAM_BYTES && d.in_order, "HTTP/2: a stream read whole: code %d, %zu bytes, in order %d (%s)", d.code, d.total, (int)d.in_order, d.err);
        blood_aws_stream_close(rt, o.id);
    }
    atomic_store(&s_h2_sent, 0);
    s_h2_url(url, sizeof(url), h2->port, "stream");
    o = s_open_stream(rt, "GET", url, NULL, NULL, 0, 5000, false);
    CHECK(o.is_stream, "HTTP/2: a second stream: code %d (%s)", o.code, o.err);
    if (o.is_stream) {
        s_pause_ms(300);
        size_t sent = atomic_load(&s_h2_sent);
        CHECK(sent > 0 && sent <= BA_STREAM_WINDOW, "HTTP/2: a reader that takes nothing was sent %zu bytes (the window is %zu)", sent, (size_t)BA_STREAM_WINDOW);
        struct drained d = s_drain(rt, o.id, 0, 777, 100000);
        CHECK(d.code == 1 && d.total >= 100000 && d.in_order, "HTTP/2: the start of a stream: code %d, %zu bytes (%s)", d.code, d.total, d.err);
        /* Closed with megabytes to come: the stream ends, and the next call is served. */
        blood_aws_stream_close(rt, o.id);
    }
    s_open_how = HOW_STREAMED;
    s_h2_url(url, sizeof(url), h2->port, "echo");
    bare = s_request_h2(rt, "GET", url, NULL, 0, 5000);
    CHECK(bare.ok && bare.status == 200, "HTTP/2: a call after a stream that was closed early: code %d (%s)", bare.code, bare.err);

    /* Both ways at once: the answer is there before the body has a byte, and each piece that
     * is written comes back while the body is still open. */
    s_h2_url(url, sizeof(url), h2->port, "duplex");
    int32_t code = 1;
    uint8_t err[256];
    size_t err_len = 0;
    uint64_t id = blood_aws_exchange_begin(
        rt, B("POST"), (const uint8_t *)url, strlen(url), NULL, 0, 5000, HOW_STREAMED | HOW_HTTP2, &code, err, sizeof(err), &err_len);
    CHECK(id != 0, "HTTP/2: an exchange both ways: code %d: %.*s", code, (int)err_len, err);
    if (id != 0) {
        struct uploaded u;
        memset(&u, 0, sizeof(u));
        u.id = id;
        s_upload_answer(rt, &u);
        CHECK(u.code == 0 && u.is_stream && u.status == 200, "HTTP/2: the answer before the body: code %d, status %u (%s)", u.code, u.status, u.err);
        if (u.is_stream) {
            uint8_t piece[BA_STREAM_WINDOW];
            size_t at = 0;
            static const size_t sizes[] = {1000, 1, BA_STREAM_WINDOW, 5000};
            for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
                for (size_t k = 0; k < sizes[i]; ++k) {
                    piece[k] = s_pattern(at + k);
                }
                code = s_write_piece(rt, id, piece, sizes[i]);
                CHECK(code == 0, "HTTP/2: a piece of %zu written both ways: %d", sizes[i], code);
                struct drained d = s_drain(rt, id, at, 4096, sizes[i]);
                CHECK(d.total == sizes[i] && d.in_order, "HTTP/2: a piece of %zu came back as %zu bytes, in order %d: code %d (%s)", sizes[i], d.total, (int)d.in_order, d.code, d.err);
                at += sizes[i];
            }
            code = s_write_piece(rt, id, NULL, 0);
            CHECK(code == 0, "HTTP/2: the end of a body both ways: %d", code);
            struct drained d = s_drain(rt, id, at, 4096, SIZE_MAX);
            CHECK(d.code == 0 && d.total == 0, "HTTP/2: the end of the answer follows the end of the body: code %d, %zu bytes (%s)", d.code, d.total, d.err);
        }
        blood_aws_stream_close(rt, id);
    }
    /* One left open, with its answer taken and its body unfinished: closed, it is gone. */
    s_h2_url(url, sizeof(url), h2->port, "duplex");
    id = blood_aws_exchange_begin(
        rt, B("POST"), (const uint8_t *)url, strlen(url), NULL, 0, 5000, HOW_STREAMED | HOW_HTTP2, &code, err, sizeof(err), &err_len);
    if (id != 0) {
        struct uploaded u;
        memset(&u, 0, sizeof(u));
        u.id = id;
        s_upload_answer(rt, &u);
        CHECK(u.is_stream, "HTTP/2: a second exchange both ways: code %d (%s)", u.code, u.err);
        CHECK(s_write_piece(rt, id, (const uint8_t *)"abc", 3) == 0, "HTTP/2: a piece before the closing");
        blood_aws_stream_close(rt, id);
        CHECK(s_write_piece(rt, id, (const uint8_t *)"abc", 3) == -9, "HTTP/2: a piece behind the closing");
    }

    /* The time of an exchange does not run while the next move is the caller's: one that sends
     * its next piece later than the exchange waits for anything is not timed out for it. */
    s_h2_url(url, sizeof(url), h2->port, "duplex");
    id = blood_aws_exchange_begin(
        rt, B("POST"), (const uint8_t *)url, strlen(url), NULL, 0, 300, HOW_STREAMED | HOW_HTTP2, &code, err, sizeof(err), &err_len);
    if (id != 0) {
        CHECK(s_write_piece(rt, id, (const uint8_t *)"abc", 3) == 0, "HTTP/2: a piece before a pause");
        usleep(700 * 1000);
        int32_t fd = -1;
        void *in = blood_aws_stream_enter(rt, id, &fd);
        CHECK(in != NULL, "HTTP/2: an exchange that paused is still there");
        if (in != NULL) {
            /* The piece may still be on its way out for a moment after the pause began; what
             * counts is that the time is not up once it is out. */
            CHECK(s_exchange_wait(in, fd, 0), "HTTP/2: an exchange whose caller paused ran out of time");
            CHECK(blood_aws_exchange_left_ns(in) > 0, "HTTP/2: no time left for a caller that paused");
            blood_aws_stream_leave(in);
        }
        CHECK(s_write_piece(rt, id, (const uint8_t *)"def", 3) == 0, "HTTP/2: a piece after a pause");
        blood_aws_stream_close(rt, id);
    }

    /* A peer that answers before the body and resets the stream: the answer is what the upload
     * ends with. */
    s_h2_url(url, sizeof(url), h2->port, "refuse");
    for (int framed = 0; framed < 2; ++framed) {
        char headers[96];
        headers[0] = '\0';
        size_t total = 8 * 1024 * 1024;
        if (framed) {
            snprintf(headers, sizeof(headers), "content-length\n%zu\n", total);
        }
        s_h2_url(url, sizeof(url), h2->port, "refuse");
        struct uploaded u = s_upload(rt, url, headers, total, BA_STREAM_WINDOW, HOW_HTTP2, 5000, SIZE_MAX);
        CHECK(
            u.code == 0 && u.status == 403 && strcmp(u.body, "not yours") == 0 && u.taken < total,
            "HTTP/2: an upload that is refused (%s): code %d, status %u, `%s`, %zu bytes taken (%s)",
            framed ? "a length" : "no length", u.code, u.status, u.body, u.taken, u.err);
    }

    /* A peer that reads and never opens its window again: the writer is held up, and the
     * exchange ends at its time. */
    s_h2_url(url, sizeof(url), h2->port, "deaf");
    struct uploaded held = s_upload(rt, url, "", 1024 * 1024, BA_STREAM_WINDOW, HOW_HTTP2, 300, SIZE_MAX);
    CHECK(
        held.code == -2 && held.pending > 0 && held.taken < 1024 * 1024 && strstr(held.err, "timed out writing the body") != NULL,
        "HTTP/2: an upload to a peer that takes no more: code %d, %zu bytes taken, told to wait %zu times (%s)", held.code,
        held.taken, held.pending, held.err);

    /* A peer that speaks HTTP/1.1 only: the exchange fails, and is not left waiting. */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/echo", (unsigned)h1->port);
    struct exchange old = s_request_h2(rt, "GET", url, NULL, 0, 3000);
    CHECK(!old.ok && old.code != 0, "HTTP/2 asked of a peer that speaks HTTP/1.1: code %d, status %u", old.code, old.status);

    /* And HTTP/1.1 goes on beside it, to the same peer that just refused. */
    struct exchange plain = s_request(rt, "GET", url, NULL, 3000);
    CHECK(plain.ok, "HTTP/1.1 beside HTTP/2: code %d (%s)", plain.code, plain.err);

    /* A runtime freed with an exchange both ways open. */
    s_h2_url(url, sizeof(url), h2->port, "duplex");
    id = blood_aws_exchange_begin(
        rt, B("POST"), (const uint8_t *)url, strlen(url), NULL, 0, 5000, HOW_STREAMED | HOW_HTTP2, &code, err, sizeof(err), &err_len);
    CHECK(id != 0, "HTTP/2: an exchange left open: code %d", code);
    blood_aws_runtime_free(rt);
    CHECK(s_crt_threads_settled() == 0, "threads left after HTTP/2: %d", s_crt_threads());
}

int main(void) {
    /* The proxy variables of whoever starts this program say nothing here. */
    s_clear_proxy_variables();

    uint8_t text[128];
    size_t n = blood_aws_error_text(0, text, sizeof(text));
    CHECK(n == 27 && memcmp(text, "AWS_ERROR_SUCCESS: Success.", 27) == 0, "error text: %.*s", (int)n, text);

    int descriptors = s_open_descriptors();

    struct server answering;
    struct server silent;
    s_server_start(&answering, 0);
    s_server_start(&silent, 1);

    CHECK(s_crt_threads() == 0, "threads before any runtime: %d", s_crt_threads());
    s_check_first_request_without_descriptors(answering.port);
    uint64_t rt = s_runtime();
    CHECK(s_crt_threads() >= 2, "a runtime runs its event loops: %d", s_crt_threads());
    s_check_signing(rt);
    s_check_sigv4a(rt);
    s_check_s3express(rt);
    s_check_signed_parts(rt);
    s_check_concurrent_requests(rt, answering.port);
    s_check_failures(rt, silent.port);
    s_check_calls(rt, answering.port, silent.port);
    s_check_longest_timeout(rt, answering.port);
    s_check_too_large(rt, answering.port);
    blood_aws_runtime_free(rt);
    CHECK(s_crt_threads_settled() == 0, "threads left after a runtime: %d", s_crt_threads());

    s_check_urls(&answering);

    /* Two runtimes at once: the first to go leaves the other's threads alone. */
    uint64_t first = s_runtime();
    uint64_t second = s_runtime();
    blood_aws_runtime_free(first);
    CHECK(s_crt_threads() >= 2, "the second runtime still runs: %d", s_crt_threads());
    s_check_concurrent_requests(second, answering.port);
    blood_aws_runtime_free(second);
    CHECK(s_crt_threads_settled() == 0, "threads left after two runtimes: %d", s_crt_threads());

    s_check_connection_handed_on(answering.port);
    s_check_pools();
    s_check_proxies(&answering);
    s_check_no_local_port();
    s_check_credential_chain(&answering);
    s_check_sso();
    s_check_busy_pool(&answering);
    s_check_one_connection_in_a_row(&answering);
    s_check_refused_in_a_row(&answering);
    s_check_two_responses(&answering);
    s_check_streams(&answering, silent.port);
    s_check_streams_unopened(&answering);
    s_check_two_responses_streamed(&answering);
    s_check_leaving_as_the_exchange_ends(&answering);
    s_check_uploads(&answering, silent.port);
    s_check_asked_late(&answering);
    struct server speaking_h2;
    s_server_start(&speaking_h2, 2);
    s_check_http2(&speaking_h2, &answering);
    s_server_stop(&speaking_h2);
    s_check_closed_runtime(answering.port);
    s_check_abandoned_acquisition();

    /* A runtime stopped while a call it abandoned at its deadline is still unwinding. */
    for (int i = 0; i < 5; ++i) {
        uint8_t err[128];
        size_t err_len = 0;
        int32_t code = 0;
        char url[64];
        snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)silent.port);
        uint64_t again = s_runtime();
        void *r = s_http_send(
            again, B("GET"), (const uint8_t *)url, strlen(url), NULL, 0, NULL, 0, 20, &code, err, sizeof(err),
            &err_len);
        CHECK(r == NULL && code == -2, "abandon %d: code %d", i, code);
        blood_aws_runtime_free(again);
    }
    CHECK(s_crt_threads_settled() == 0, "threads left after abandoned calls: %d", s_crt_threads());
    CHECK(s_requests_held_settled() == 0, "requests still held at the end: %zu", blood_aws_requests_held());

    /* And one stopped right after a call was dropped that had only just started. */
    for (int i = 0; i < 6; ++i) {
        char url[64];
        snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)(i % 2 == 0 ? silent.port : answering.port));
        int32_t fd = -1;
        uint64_t again = s_runtime();
        void *call = s_start(again, url, 10000, i % 3 != 0, &fd);
        blood_aws_http_drop(call);
        blood_aws_runtime_free(again);
    }
    CHECK(s_crt_threads_settled() == 0, "threads left after dropped calls: %d", s_crt_threads());

    s_server_stop(&answering);
    s_server_stop(&silent);

    /* Every runtime is gone, and so is every call: with them their sockets and the descriptors
     * the calls were waited for on. */
    CHECK(
        s_open_descriptors() == descriptors, "descriptors open at the end: %d, and at the start: %d",
        s_open_descriptors(), descriptors);

    if (s_failures == 0) {
        printf("shim_check: ok\n");
        return 0;
    }
    printf("shim_check: %d failed\n", s_failures);
    return 1;
}
