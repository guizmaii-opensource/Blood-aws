/*
 * shim_check.c: exercises shim.c directly from C, so it can run under AddressSanitizer,
 * UndefinedBehaviorSanitizer and ThreadSanitizer (scripts/check-shim.sh). It is not part of the
 * Blood package: `package.blood` compiles shim.c only.
 *
 * Covered: start and stop, signing (a published test vector, bad input, re-signing), requests
 * to a local server from many threads at once, a server that never answers (the deadline path),
 * a refused connection, a response the caller abandons and stopping the runtime right after,
 * the default credential chain with and without credentials in the environment, and that a
 * freed runtime leaves no CRT thread behind.
 */

#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

void *blood_aws_runtime_new(const uint8_t *, size_t, uint32_t, uint32_t, uint32_t, uint8_t *, size_t, size_t *);
void blood_aws_runtime_free(void *);
void *blood_aws_http_send(
    void *, const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t,
    uint64_t, int32_t *, uint8_t *, size_t, size_t *);
void *blood_aws_sign(
    void *, const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t, const uint8_t *, size_t,
    const uint8_t *, size_t, const uint8_t *, size_t, uint64_t, const uint8_t *, size_t, const uint8_t *, size_t,
    const uint8_t *, size_t, uint64_t, int32_t *, uint8_t *, size_t, size_t *);
int32_t blood_aws_credentials_get(
    void *, uint64_t, uint8_t *, size_t, size_t *, uint8_t *, size_t, size_t *, uint8_t *, size_t, size_t *, uint8_t *,
    size_t, size_t *);
uint32_t blood_aws_result_status(const void *);
size_t blood_aws_result_headers_len(const void *);
size_t blood_aws_result_body_len(const void *);
size_t blood_aws_result_copy_headers(const void *, uint8_t *, size_t);
size_t blood_aws_result_copy_body(const void *, uint8_t *, size_t);
void blood_aws_result_free(void *);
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

/* ---- a tiny server: answers every request on a connection, or never answers ---- */

struct server {
    int fd;
    uint16_t port;
    int silent;
    pthread_t thread;
};

static void *s_serve_connection(void *arg) {
    int conn = (int)(intptr_t)arg;
    char buf[8192];
    size_t have = 0;
    for (;;) {
        ssize_t n = recv(conn, buf + have, sizeof(buf) - 1 - have, 0);
        if (n <= 0) {
            break;
        }
        have += (size_t)n;
        buf[have] = '\0';
        if (strstr(buf, "\r\n\r\n") == NULL) {
            continue;
        }
        const char *reply = "HTTP/1.1 200 OK\r\ncontent-type: application/json\r\nx-amzn-requestid: check\r\n"
                            "content-length: 11\r\n\r\n{\"ok\":true}";
        if (send(conn, reply, strlen(reply), MSG_NOSIGNAL) < 0) {
            break;
        }
        have = 0;
    }
    close(conn);
    return NULL;
}

static void *s_hold_connection(void *arg) {
    int conn = (int)(intptr_t)arg;
    char buf[1024];
    while (recv(conn, buf, sizeof(buf), 0) > 0) {
    }
    close(conn);
    return NULL;
}

static void *s_accept_loop(void *arg) {
    struct server *server = arg;
    for (;;) {
        int conn = accept(server->fd, NULL, NULL);
        if (conn < 0) {
            return NULL;
        }
        pthread_t thread;
        if (pthread_create(&thread, NULL, server->silent ? s_hold_connection : s_serve_connection, (void *)(intptr_t)conn) ==
            0) {
            pthread_detach(thread);
        } else {
            close(conn);
        }
    }
}

static void s_server_start(struct server *server, int silent) {
    server->silent = silent;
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

static void s_server_stop(struct server *server) {
    shutdown(server->fd, SHUT_RDWR);
    close(server->fd);
    pthread_join(server->thread, NULL);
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
static int s_crt_threads_settled(void) {
    int count = s_crt_threads();
    for (int i = 0; i < 100 && count > 0; ++i) {
        struct timespec pause = {.tv_sec = 0, .tv_nsec = 2 * 1000 * 1000};
        nanosleep(&pause, NULL);
        count = s_crt_threads();
    }
    return count;
}

/* ---- checks ---- */

static void *s_runtime(void) {
    uint8_t err[256];
    size_t err_len = 0;
    void *rt = blood_aws_runtime_new(NULL, 0, 0, 2000, 8, err, sizeof(err), &err_len);
    if (rt == NULL) {
        fprintf(stderr, "runtime: %.*s\n", (int)err_len, err);
        exit(2);
    }
    return rt;
}

static void s_check_signing(void *rt) {
    uint8_t err[256];
    size_t err_len = 0;
    int32_t code = 1;
    uint8_t headers[1024];

    /* get-vanilla from the AWS Signature Version 4 test suite, with its published example key. */
    void *signed_req = blood_aws_sign(
        rt, B("GET"), B("https://example.amazonaws.com/"), B("Host\nexample.amazonaws.com\n"), NULL, 0, B("us-east-1"),
        B("service"), 1440938160000ull, B("AKIDEXAMPLE"), B("wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY"), NULL, 0, 0,
        &code, err, sizeof(err), &err_len);
    CHECK(signed_req != NULL && code == 0, "sign: code %d: %.*s", code, (int)err_len, err);
    size_t n = blood_aws_result_copy_headers(signed_req, headers, sizeof(headers) - 1);
    headers[n] = '\0';
    CHECK(n == blood_aws_result_headers_len(signed_req), "headers length");
    CHECK(
        strstr((char *)headers, "Signature=5fa00fa31553b73ebf1942676e86291e8372ff2a2260956d9b8aae1d763fbf31\n") != NULL,
        "signature: %s",
        headers);

    /* Signing the signed request again replaces the signature instead of failing or stacking. */
    void *again = blood_aws_sign(
        rt, B("GET"), B("https://example.amazonaws.com/"), headers, n, NULL, 0, B("us-east-1"), B("service"),
        1440938160000ull, B("AKIDEXAMPLE"), B("wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY"), NULL, 0, 0, &code, err,
        sizeof(err), &err_len);
    CHECK(again != NULL && blood_aws_result_headers_len(again) == n, "re-sign: code %d: %.*s", code, (int)err_len, err);
    blood_aws_result_free(again);
    blood_aws_result_free(signed_req);

    /* Amazon S3 signs the path as it is sent and the hash of the body in a header of its own:
     * the GET Object and PUT Object examples of the Amazon S3 API reference. */
    void *s3_get = blood_aws_sign(
        rt, B("GET"), B("https://examplebucket.s3.amazonaws.com/test.txt"),
        B("Host\nexamplebucket.s3.amazonaws.com\nRange\nbytes=0-9\n"), NULL, 0, B("us-east-1"), B("s3"),
        1369353600000ull, B("AKIAIOSFODNN7EXAMPLE"), B("wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY"), NULL, 0, 0, &code,
        err, sizeof(err), &err_len);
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
    blood_aws_result_free(s3_get);

    void *s3_put = blood_aws_sign(
        rt, B("PUT"), B("https://examplebucket.s3.amazonaws.com/test%24file.text"),
        B("Host\nexamplebucket.s3.amazonaws.com\nDate\nFri, 24 May 2013 00:00:00 GMT\nx-amz-storage-class\n"
          "REDUCED_REDUNDANCY\n"),
        B("Welcome to Amazon S3."), B("us-east-1"), B("s3"), 1369353600000ull, B("AKIAIOSFODNN7EXAMPLE"),
        B("wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY"), NULL, 0, 0, &code, err, sizeof(err), &err_len);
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

    /* A name that only begins like S3's is signed like every other service: no header for the hash. */
    void *tables = blood_aws_sign(
        rt, B("GET"), B("https://s3tables.us-east-1.amazonaws.com/buckets"), B("Host\ns3tables.us-east-1.amazonaws.com\n"),
        NULL, 0, B("us-east-1"), B("s3tables"), 1369353600000ull, B("AKIAIOSFODNN7EXAMPLE"),
        B("wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY"), NULL, 0, 0, &code, err, sizeof(err), &err_len);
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

struct worker {
    void *rt;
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

        void *resp = blood_aws_http_send(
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

static void s_check_concurrent_requests(void *rt, uint16_t port) {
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

static void s_check_failures(void *rt, uint16_t silent_port) {
    uint8_t err[256];
    size_t err_len = 0;
    int32_t code = 1;
    char url[64];

    /* A server that accepts and never answers: the deadline ends the call. */
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)silent_port);
    void *r = blood_aws_http_send(
        rt, B("GET"), (const uint8_t *)url, strlen(url), NULL, 0, NULL, 0, 300, &code, err, sizeof(err), &err_len);
    CHECK(r == NULL && code == -2, "silent server: code %d: %.*s", code, (int)err_len, err);

    /* Nothing listens on port 1: refused, reported as an I/O failure. */
    r = blood_aws_http_send(
        rt, B("GET"), B("http://127.0.0.1:1/"), NULL, 0, NULL, 0, 3000, &code, err, sizeof(err), &err_len);
    CHECK(r == NULL && code == -3 && err_len > 0, "refused: code %d: %.*s", code, (int)err_len, err);

    r = blood_aws_http_send(
        rt, B("GET"), B("ftp://127.0.0.1/"), NULL, 0, NULL, 0, 3000, &code, err, sizeof(err), &err_len);
    CHECK(r == NULL && code == -1, "scheme: code %d", code);

    r = blood_aws_http_send(
        rt, B("GET"), B("http://127.0.0.1:1/"), B("x-bad\nline\rbreak\n"), NULL, 0, 3000, &code, err, sizeof(err),
        &err_len);
    CHECK(r == NULL && code == -1, "header injection: code %d", code);

    /* The accessors accept a missing result. */
    CHECK(blood_aws_result_status(NULL) == 0 && blood_aws_result_body_len(NULL) == 0, "null result");
    blood_aws_result_free(NULL);
    blood_aws_runtime_free(NULL);
}

/* The longest timeout there is means "wait", not "already late": no arithmetic on it wraps. */
static void s_check_longest_timeout(void *rt, uint16_t port) {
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

    r = blood_aws_http_send(
        rt, B("GET"), (const uint8_t *)url, strlen(url), NULL, 0, NULL, 0, UINT64_MAX, &code, err, sizeof(err),
        &err_len);
    CHECK(
        r != NULL && blood_aws_result_status(r) == 200, "send with the longest timeout: code %d: %.*s", code,
        (int)err_len, err);
    blood_aws_result_free(r);
}

/* The default chain reads the environment, so the environment is only changed while no runtime runs. */
static void s_check_credential_chain(void) {
    uint8_t err[256];
    size_t err_len = 0;
    uint8_t ak[128], sk[128], tok[128];
    size_t ak_len = 0, sk_len = 0, tok_len = 0;
    int32_t code = 1;

    setenv("AWS_EC2_METADATA_DISABLED", "true", 1);
    setenv("AWS_SHARED_CREDENTIALS_FILE", "/nonexistent/credentials", 1);
    setenv("AWS_CONFIG_FILE", "/nonexistent/config", 1);
    unsetenv("AWS_CONTAINER_CREDENTIALS_RELATIVE_URI");
    unsetenv("AWS_CONTAINER_CREDENTIALS_FULL_URI");
    unsetenv("AWS_WEB_IDENTITY_TOKEN_FILE");
    unsetenv("AWS_PROFILE");
    setenv("AWS_ACCESS_KEY_ID", "AKIDEXAMPLE", 1);
    setenv("AWS_SECRET_ACCESS_KEY", "wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY", 1);
    unsetenv("AWS_SESSION_TOKEN");

    void *rt = s_runtime();
    code = blood_aws_credentials_get(
        rt, 5000, ak, sizeof(ak), &ak_len, sk, sizeof(sk), &sk_len, tok, sizeof(tok), &tok_len, err, sizeof(err),
        &err_len);
    CHECK(code == 0, "chain: code %d: %.*s", code, (int)err_len, err);
    CHECK(ak_len == 11 && memcmp(ak, "AKIDEXAMPLE", 11) == 0 && sk_len == 40 && tok_len == 0, "chain credentials");

    /* A buffer too small for a key is an error, not a truncated key. */
    uint8_t small[4];
    size_t small_len = 0;
    code = blood_aws_credentials_get(
        rt, 5000, small, sizeof(small), &small_len, sk, sizeof(sk), &sk_len, tok, sizeof(tok), &tok_len, err,
        sizeof(err), &err_len);
    CHECK(code == -6, "small key buffer: code %d", code);

    /* An empty access key makes the signer take the chain's credentials: same signature as explicit keys. */
    uint8_t headers[1024];
    void *signed_req = blood_aws_sign(
        rt, B("GET"), B("https://example.amazonaws.com/"), B("Host\nexample.amazonaws.com\n"), NULL, 0, B("us-east-1"),
        B("service"), 1440938160000ull, NULL, 0, NULL, 0, NULL, 0, 5000, &code, err, sizeof(err), &err_len);
    CHECK(signed_req != NULL && code == 0, "chain sign: code %d: %.*s", code, (int)err_len, err);
    size_t n = blood_aws_result_copy_headers(signed_req, headers, sizeof(headers) - 1);
    headers[n] = '\0';
    CHECK(
        strstr((char *)headers, "Signature=5fa00fa31553b73ebf1942676e86291e8372ff2a2260956d9b8aae1d763fbf31\n") != NULL,
        "chain signature: %s",
        headers);
    blood_aws_result_free(signed_req);
    blood_aws_runtime_free(rt);
    CHECK(s_crt_threads_settled() == 0, "threads left after the chain: %d", s_crt_threads());

    /* Nothing anywhere: the chain fails as a credentials error, for a lookup and for signing alike. */
    unsetenv("AWS_ACCESS_KEY_ID");
    unsetenv("AWS_SECRET_ACCESS_KEY");
    rt = s_runtime();
    code = blood_aws_credentials_get(
        rt, 5000, ak, sizeof(ak), &ak_len, sk, sizeof(sk), &sk_len, tok, sizeof(tok), &tok_len, err, sizeof(err),
        &err_len);
    CHECK(code == -4 && err_len > 0, "empty chain: code %d: %.*s", code, (int)err_len, err);
    signed_req = blood_aws_sign(
        rt, B("GET"), B("https://example.amazonaws.com/"), NULL, 0, NULL, 0, B("us-east-1"), B("service"),
        1440938160000ull, NULL, 0, NULL, 0, NULL, 0, 5000, &code, err, sizeof(err), &err_len);
    CHECK(signed_req == NULL && code == -4, "empty chain sign: code %d: %.*s", code, (int)err_len, err);
    blood_aws_runtime_free(rt);
    CHECK(s_crt_threads_settled() == 0, "threads left after the empty chain: %d", s_crt_threads());
}

int main(void) {
    uint8_t text[128];
    size_t n = blood_aws_error_text(0, text, sizeof(text));
    CHECK(n == 27 && memcmp(text, "AWS_ERROR_SUCCESS: Success.", 27) == 0, "error text: %.*s", (int)n, text);

    struct server answering;
    struct server silent;
    s_server_start(&answering, 0);
    s_server_start(&silent, 1);

    CHECK(s_crt_threads() == 0, "threads before any runtime: %d", s_crt_threads());
    void *rt = s_runtime();
    CHECK(s_crt_threads() >= 2, "a runtime runs its event loops: %d", s_crt_threads());
    s_check_signing(rt);
    s_check_concurrent_requests(rt, answering.port);
    s_check_failures(rt, silent.port);
    s_check_longest_timeout(rt, answering.port);
    blood_aws_runtime_free(rt);
    CHECK(s_crt_threads_settled() == 0, "threads left after a runtime: %d", s_crt_threads());

    /* Two runtimes at once: the first to go leaves the other's threads alone. */
    void *first = s_runtime();
    void *second = s_runtime();
    blood_aws_runtime_free(first);
    CHECK(s_crt_threads() >= 2, "the second runtime still runs: %d", s_crt_threads());
    s_check_concurrent_requests(second, answering.port);
    blood_aws_runtime_free(second);
    CHECK(s_crt_threads_settled() == 0, "threads left after two runtimes: %d", s_crt_threads());

    s_check_credential_chain();

    /* A runtime stopped while a call it abandoned at its deadline is still unwinding. */
    for (int i = 0; i < 5; ++i) {
        uint8_t err[128];
        size_t err_len = 0;
        int32_t code = 0;
        char url[64];
        snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)silent.port);
        void *again = s_runtime();
        void *r = blood_aws_http_send(
            again, B("GET"), (const uint8_t *)url, strlen(url), NULL, 0, NULL, 0, 20, &code, err, sizeof(err),
            &err_len);
        CHECK(r == NULL && code == -2, "abandon %d: code %d", i, code);
        blood_aws_runtime_free(again);
    }
    CHECK(s_crt_threads_settled() == 0, "threads left after abandoned calls: %d", s_crt_threads());

    s_server_stop(&answering);
    s_server_stop(&silent);

    if (s_failures == 0) {
        printf("shim_check: ok\n");
        return 0;
    }
    printf("shim_check: %d failed\n", s_failures);
    return 1;
}
