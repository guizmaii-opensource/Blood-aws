/*
 * crt_check.c: a C program that drives the AWS Common Runtime alone, without the shim, through what
 * aws/crt/patches is there for. scripts/check-shim.sh runs it against each copy of the CRT that it
 * runs shim_check.c against. It ends with "crt_check: ok", with a line that begins "FAIL", or the
 * process ends before either.
 *
 * The one case so far (aws/crt/patches/aws-c-http/shutdown-without-a-stream.patch):
 *
 *   1. A client sends a PUT with a body of 24 MiB.
 *   2. The server answers as soon as it has the head of the request, with a whole response and,
 *      right behind it, a second status line and an empty line.
 *   3. The request is not written yet, so the CRT reads the second status line into the same
 *      exchange: a response that states no length, whose body lasts until the peer closes.
 *   4. The request is written. The exchange is over, with success, and the connection has no
 *      request attached any more. Its decoder still waits for the end of that body.
 *   5. The server closes. aws-c-http 1.3.2 as it is released ends that body for a request that
 *      is not there, through a null pointer.
 *
 * The shim closes such a connection as soon as its exchange is over (shim.c, s_on_stream_complete),
 * which is why this program goes around it: the peer of step 5 can still be faster than that.
 *
 * Step 3 is a matter of timing, and the size of the body sees to it. An exchange in which the
 * request was written first has checked nothing: the program then tries again, and after five
 * such exchanges it says so and fails.
 */
#define _POSIX_C_SOURCE 200809L /* nanosleep, with -std=c11 */

#include <aws/common/allocator.h>
#include <aws/common/byte_buf.h>
#include <aws/http/connection.h>
#include <aws/http/http.h>
#include <aws/http/request_response.h>
#include <aws/io/channel_bootstrap.h>
#include <aws/io/event_loop.h>
#include <aws/io/host_resolver.h>
#include <aws/io/socket.h>
#include <aws/io/stream.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#ifndef BODY
#define BODY ((size_t)24 * 1024 * 1024)
#endif

static const char s_reply[] = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok"
                              "HTTP/1.1 200 OK\r\n\r\n";

#define CHECK(condition, ...)                                                                                        \
    do {                                                                                                             \
        if (!(condition)) {                                                                                          \
            printf("FAIL: " __VA_ARGS__);                                                                            \
            printf("\n");                                                                                            \
            exit(1);                                                                                                 \
        }                                                                                                            \
    } while (0)

/* The server: one connection, answered at the head of its request, closed 300 ms after its end. */
static void *s_serve(void *arg) {
    int listener = (int)(intptr_t)arg;
    int fd = accept(listener, NULL, NULL);
    if (fd < 0) {
        return NULL;
    }
    static char buf[64 * 1024];
    size_t have = 0;
    size_t head_len = 0;
    while (head_len == 0) {
        ssize_t n = recv(fd, buf + have, sizeof(buf) - 1 - have, 0);
        if (n <= 0) {
            close(fd);
            return NULL;
        }
        have += (size_t)n;
        buf[have] = '\0';
        char *end = strstr(buf, "\r\n\r\n");
        if (end != NULL) {
            head_len = (size_t)(end - buf) + 4;
        }
    }
    size_t sent = 0;
    while (sent < sizeof(s_reply) - 1) {
        ssize_t n = send(fd, s_reply + sent, sizeof(s_reply) - 1 - sent, 0);
        if (n <= 0) {
            close(fd);
            return NULL;
        }
        sent += (size_t)n;
    }
    size_t missing = head_len + BODY - have;
    while (missing > 0) {
        ssize_t n = recv(fd, buf, missing < sizeof(buf) ? missing : sizeof(buf), 0);
        if (n <= 0) {
            break;
        }
        missing -= (size_t)n;
    }
    struct timespec pause = {.tv_sec = 0, .tv_nsec = 300 * 1000000L};
    nanosleep(&pause, NULL);
    close(fd);
    return NULL;
}

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_changed = PTHREAD_COND_INITIALIZER;
static struct aws_http_connection *s_connection;
static bool s_setup_done, s_shut_down, s_complete;
static bool s_early; /* the response had ended before the CRT noted the request as written */
static int s_setup_error, s_complete_error;

static void s_on_setup(struct aws_http_connection *connection, int error_code, void *user_data) {
    (void)user_data;
    pthread_mutex_lock(&s_lock);
    s_connection = connection;
    s_setup_error = error_code;
    s_setup_done = true;
    pthread_cond_broadcast(&s_changed);
    pthread_mutex_unlock(&s_lock);
}

static void s_on_shutdown(struct aws_http_connection *connection, int error_code, void *user_data) {
    (void)connection;
    (void)error_code;
    (void)user_data;
    pthread_mutex_lock(&s_lock);
    s_shut_down = true;
    pthread_cond_broadcast(&s_changed);
    pthread_mutex_unlock(&s_lock);
}

/* The CRT's own times for the exchange, which it hands over right before s_on_complete. */
static void s_on_metrics(
    struct aws_http_stream *stream,
    const struct aws_http_stream_metrics *metrics,
    void *user_data) {
    (void)stream;
    (void)user_data;
    pthread_mutex_lock(&s_lock);
    s_early = metrics->receive_end_timestamp_ns != -1 && metrics->send_end_timestamp_ns != -1 &&
              metrics->receive_end_timestamp_ns <= metrics->send_end_timestamp_ns;
    pthread_mutex_unlock(&s_lock);
}

static void s_on_complete(struct aws_http_stream *stream, int error_code, void *user_data) {
    (void)stream;
    (void)user_data;
    pthread_mutex_lock(&s_lock);
    s_complete_error = error_code;
    s_complete = true;
    pthread_cond_broadcast(&s_changed);
    pthread_mutex_unlock(&s_lock);
}

/* One exchange. True if it got to step 4: the response was there first, and the exchange ended well. */
static bool s_peer_closes_behind_a_status_line(void) {
    pthread_mutex_lock(&s_lock);
    s_connection = NULL;
    s_setup_done = s_shut_down = s_complete = s_early = false;
    s_setup_error = s_complete_error = 0;
    pthread_mutex_unlock(&s_lock);

    int listener = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t addr_len = sizeof(addr);
    CHECK(
        listener >= 0 && bind(listener, (struct sockaddr *)&addr, sizeof(addr)) == 0 && listen(listener, 1) == 0 &&
            getsockname(listener, (struct sockaddr *)&addr, &addr_len) == 0,
        "no local server");
    pthread_t server;
    CHECK(pthread_create(&server, NULL, s_serve, (void *)(intptr_t)listener) == 0, "no server thread");

    struct aws_allocator *alloc = aws_default_allocator();

    struct aws_event_loop_group_options elg_options;
    AWS_ZERO_STRUCT(elg_options);
    elg_options.loop_count = 1;
    struct aws_event_loop_group *elg = aws_event_loop_group_new(alloc, &elg_options);
    CHECK(elg != NULL, "event loop group: %s", aws_error_name(aws_last_error()));

    struct aws_host_resolver_default_options resolver_options;
    AWS_ZERO_STRUCT(resolver_options);
    resolver_options.el_group = elg;
    resolver_options.max_entries = 8;
    struct aws_host_resolver *resolver = aws_host_resolver_new_default(alloc, &resolver_options);
    CHECK(resolver != NULL, "host resolver: %s", aws_error_name(aws_last_error()));

    struct aws_client_bootstrap_options bootstrap_options;
    AWS_ZERO_STRUCT(bootstrap_options);
    bootstrap_options.event_loop_group = elg;
    bootstrap_options.host_resolver = resolver;
    struct aws_client_bootstrap *bootstrap = aws_client_bootstrap_new(alloc, &bootstrap_options);
    CHECK(bootstrap != NULL, "client bootstrap: %s", aws_error_name(aws_last_error()));

    struct aws_socket_options socket_options;
    AWS_ZERO_STRUCT(socket_options);
    socket_options.type = AWS_SOCKET_STREAM;
    socket_options.domain = AWS_SOCKET_IPV4;
    socket_options.connect_timeout_ms = 3000;

    struct aws_http_client_connection_options connect_options = AWS_HTTP_CLIENT_CONNECTION_OPTIONS_INIT;
    connect_options.allocator = alloc;
    connect_options.bootstrap = bootstrap;
    connect_options.host_name = aws_byte_cursor_from_c_str("127.0.0.1");
    connect_options.port = ntohs(addr.sin_port);
    connect_options.socket_options = &socket_options;
    connect_options.on_setup = s_on_setup;
    connect_options.on_shutdown = s_on_shutdown;
    CHECK(aws_http_client_connect(&connect_options) == AWS_OP_SUCCESS, "connect: %s", aws_error_name(aws_last_error()));
    pthread_mutex_lock(&s_lock);
    while (!s_setup_done) {
        pthread_cond_wait(&s_changed, &s_lock);
    }
    pthread_mutex_unlock(&s_lock);
    CHECK(s_connection != NULL, "connect: %s", aws_error_name(s_setup_error));

    uint8_t *body = malloc(BODY);
    CHECK(body != NULL, "no memory for the body");
    memset(body, 'b', BODY);
    struct aws_byte_cursor body_cursor = aws_byte_cursor_from_array(body, BODY);
    struct aws_input_stream *body_stream = aws_input_stream_new_from_cursor(alloc, &body_cursor);
    CHECK(body_stream != NULL, "body stream: %s", aws_error_name(aws_last_error()));

    char length_text[32];
    snprintf(length_text, sizeof(length_text), "%zu", BODY);
    struct aws_http_message *request = aws_http_message_new_request(alloc);
    CHECK(request != NULL, "request: %s", aws_error_name(aws_last_error()));
    struct aws_http_header host = {
        .name = aws_byte_cursor_from_c_str("Host"), .value = aws_byte_cursor_from_c_str("127.0.0.1")};
    struct aws_http_header length = {
        .name = aws_byte_cursor_from_c_str("Content-Length"), .value = aws_byte_cursor_from_c_str(length_text)};
    CHECK(
        aws_http_message_set_request_method(request, aws_byte_cursor_from_c_str("PUT")) == AWS_OP_SUCCESS &&
            aws_http_message_set_request_path(request, aws_byte_cursor_from_c_str("/")) == AWS_OP_SUCCESS &&
            aws_http_message_add_header(request, host) == AWS_OP_SUCCESS &&
            aws_http_message_add_header(request, length) == AWS_OP_SUCCESS,
        "request: %s",
        aws_error_name(aws_last_error()));
    aws_http_message_set_body_stream(request, body_stream);

    struct aws_http_make_request_options request_options;
    AWS_ZERO_STRUCT(request_options);
    request_options.self_size = sizeof(request_options);
    request_options.request = request;
    request_options.on_metrics = s_on_metrics;
    request_options.on_complete = s_on_complete;
    struct aws_http_stream *stream = aws_http_connection_make_request(s_connection, &request_options);
    CHECK(stream != NULL, "exchange: %s", aws_error_name(aws_last_error()));
    CHECK(aws_http_stream_activate(stream) == AWS_OP_SUCCESS, "exchange: %s", aws_error_name(aws_last_error()));

    /* However the exchange ends, the connection is kept, as a pool keeps it, until the server has
     * closed it. A CRT without the patch does not get past that. */
    pthread_mutex_lock(&s_lock);
    while (!s_complete || !s_shut_down) {
        pthread_cond_wait(&s_changed, &s_lock);
    }
    bool reached = s_early && s_complete_error == 0;
    pthread_mutex_unlock(&s_lock);

    aws_http_stream_release(stream);
    aws_http_connection_release(s_connection);
    aws_http_message_release(request);
    aws_input_stream_release(body_stream);
    free(body);
    pthread_join(server, NULL);
    close(listener);
    aws_client_bootstrap_release(bootstrap);
    aws_host_resolver_release(resolver);
    aws_event_loop_group_release(elg);
    return reached;
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    alarm(120); /* nothing here takes a second; a run that hangs ends itself */

    aws_http_library_init(aws_default_allocator());
    bool reached = false;
    for (int attempt = 0; attempt < 5 && !reached; attempt++) {
        reached = s_peer_closes_behind_a_status_line();
    }
    CHECK(reached, "in five exchanges the response was never there before the request was written: nothing was checked");
    aws_http_library_clean_up(); /* waits for the CRT's threads */

    printf("crt_check: ok\n");
    return 0;
}
