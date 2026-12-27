#include "manwise.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t stopped;
/* A signal that arrives just before the loop sleeps must still wake it, so
 * the handler also writes to a pipe that the loop watches. */
static int wake[2] = {-1, -1};
static void stop_handler(int signum) {
    int saved = errno;
    stopped = signum;
    if (wake[1] >= 0 && write(wake[1], "", 1) < 0) {}
    errno = saved;
}
static int flush(mw_server *s) {
    ssize_t n = write(1, s->output.data + s->sent, s->output.size - s->sent);
    if (n > 0) s->sent += (size_t)n;
    else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return 0;
    if (s->sent == s->output.size) { s->sent = 0; s->output.size = 0; }
    return 1;
}
static int signals(void) {
    if (wake[0] < 0) {
        if (pipe(wake)) return 0;
        for (int i = 0; i < 2; i++)
            if (fcntl(wake[i], F_SETFD, FD_CLOEXEC) || fcntl(wake[i], F_SETFL, O_NONBLOCK)) return 0;
    }
    struct sigaction action = {0}; action.sa_handler = stop_handler; sigemptyset(&action.sa_mask);
    if (sigaction(SIGTERM, &action, NULL) || sigaction(SIGINT, &action, NULL)) return 0;
    action.sa_handler = SIG_IGN; if (sigaction(SIGPIPE, &action, NULL)) return 0;
    action.sa_handler = SIG_DFL; return !sigaction(SIGCHLD, &action, NULL);
}
/* Run one tool call the way a client would, print its structured result, and
 * exit 0, or 1 when the tool reports an error. Used from scripts and hooks. */
int mw_call_once(mw_server *s, const char *tool, const char *arguments, cJSON **answer) {
    if (!signals()) return 2;
    cJSON *parsed = mw_parse(arguments, strlen(arguments));
    int object = cJSON_IsObject(parsed);
    cJSON_Delete(parsed);
    if (!object) {
        fprintf(stderr, "manwise: arguments must be one JSON object of at most %u bytes\n", MW_INPUT);
        return 2;
    }
    /* The arguments go on as they were typed, as a client's would: printing
     * them again would spell a number such as 1e0 another way. */
    cJSON *name = cJSON_CreateString(tool);
    char *quoted = cJSON_PrintUnformatted(name); cJSON_Delete(name);
    if (!quoted) mw_fatal("out of memory");
    static const char form[] = "{\"jsonrpc\":\"2.0\",\"id\":\"call\",\"method\":\"tools/call\",\"params\":{\"name\":%s,\"arguments\":%s}}";
    size_t size = sizeof(form) + strlen(quoted) + strlen(arguments);
    char *text = mw_alloc(size);
    int length = snprintf(text, size, form, quoted, arguments);
    free(quoted);
    if (length < 0 || (size_t)length >= size) mw_fatal("out of memory");
    s->output.limit = MW_QUEUE; s->initialized = s->ready = 1;
    mw_dispatch(s, text, (size_t)length); free(text);
    while (!s->output.size && !s->closing && !stopped) {
        struct pollfd fds[1 + 2 * MW_FETCHES] = {{wake[0], POLLIN, 0}};
        int descriptors[2 * MW_FETCHES];
        size_t running = mw_engine_descriptors(s, descriptors, 2 * MW_FETCHES);
        for (size_t i = 0; i < running; i++) fds[1 + i] = (struct pollfd){descriptors[i], POLLIN, 0};
        if (poll(fds, (nfds_t)(1 + running), mw_engine_tick(s)) < 0 && errno != EINTR) break;
        mw_engine_poll(s);
    }
    int status = 2;
    cJSON *reply = s->output.size ? cJSON_ParseWithLength(s->output.data, s->output.size) : NULL;
    const cJSON *result = mw_get(reply, "result"), *failure = mw_get(reply, "error");
    const cJSON *data = mw_get(result, "structuredContent");
    if (data && answer) {
        status = cJSON_IsTrue(mw_get(result, "isError")) ? 1 : 0;
        *answer = cJSON_Duplicate(data, 1);
    } else if (data) {
        char *printed = cJSON_Print(data);
        if (!printed) mw_fatal("out of memory");
        status = puts(printed) == EOF || fflush(stdout) ? 2 : cJSON_IsTrue(mw_get(result, "isError")) ? 1 : 0;
        free(printed);
    } else if (failure) fprintf(stderr, "manwise: %s\n", mw_string(mw_get(failure, "message")) ? mw_string(mw_get(failure, "message")) : "request failed");
    else if (stopped) fprintf(stderr, "manwise: interrupted\n");
    cJSON_Delete(reply); mw_engine_free(s);
    return status;
}
int mw_serve(mw_server *s) {
    if (!signals()) return 2;
    int input_flags = fcntl(0, F_GETFL), output_flags = fcntl(1, F_GETFL);
    if (input_flags < 0 || output_flags < 0) return 2;
    if (fcntl(0, F_SETFL, input_flags | O_NONBLOCK) || fcntl(1, F_SETFL, output_flags | O_NONBLOCK)) return 2;
    s->output.limit = MW_QUEUE;
    char *input = mw_alloc(MW_INPUT + 1);
    char chunk[8192];
    size_t used = 0, chunk_size = 0, chunk_at = 0;
    int dropping = 0, failed = 0;
    /* When the replies now queued began to wait for the client, or when it
     * last took some of them; negative while nothing waits. Time the client
     * spends idle with nothing owed to it must not count. */
    double waiting = -1;
    while (!s->closing && !stopped) {
        mw_engine_poll(s);
        /* Requests are taken only while the client keeps up with replies, so
         * a burst of requests cannot grow the reply queue without bound. */
        while (chunk_at < chunk_size && !s->closing && s->output.size - s->sent <= MW_HIGH_WATER) {
            char byte = chunk[chunk_at++];
            if (byte == '\n') {
                if (!dropping && used) mw_dispatch(s, input, used);
                dropping = 0; used = 0;
            } else if (!dropping) {
                if (used == MW_INPUT) {
                    dropping = 1; used = 0;
                    mw_error(s, NULL, -32700, "Message exceeds 65536 bytes", NULL);
                } else input[used++] = byte;
            }
        }
        if (s->closing) break;
        int pending = s->output.size > s->sent;
        int reading = chunk_at == chunk_size && s->output.size - s->sent <= MW_HIGH_WATER;
        if (!pending) waiting = -1;
        else if (waiting < 0) waiting = mw_now();
        else if (mw_now() - waiting > MW_STALL_MS) {
            fprintf(stderr, "manwise: client stopped reading; the output queue made no progress\n");
            failed = 1; break;
        }
        struct pollfd fds[3 + 2 * MW_FETCHES] = {{reading ? 0 : -1, POLLIN, 0}, {1, pending ? POLLOUT : 0, 0}, {wake[0], POLLIN, 0}};
        int descriptors[2 * MW_FETCHES];
        size_t running = mw_engine_descriptors(s, descriptors, 2 * MW_FETCHES);
        for (size_t i = 0; i < running; i++) fds[3 + i] = (struct pollfd){descriptors[i], POLLIN, 0};
        int ready = poll(fds, (nfds_t)(3 + running), running ? mw_engine_tick(s) : pending ? 1000 : -1);
        if (ready < 0) { if (errno == EINTR) continue; failed = 1; break; }
        if (fds[1].revents & (POLLHUP | POLLERR | POLLNVAL)) { failed = 1; break; }
        if (fds[1].revents & POLLOUT) {
            size_t before = s->output.size - s->sent;
            if (!flush(s)) { failed = 1; break; }
            if (s->output.size - s->sent < before) waiting = mw_now();
        }
        if (fds[0].revents & (POLLIN | POLLHUP)) {
            ssize_t n = read(0, chunk, sizeof(chunk));
            if (!n) break;
            if (n < 0) { if (errno == EINTR || errno == EAGAIN) continue; failed = 1; break; }
            chunk_size = (size_t)n; chunk_at = 0;
        }
        if (fds[0].revents & (POLLERR | POLLNVAL)) { failed = 1; break; }
    }
    mw_engine_free(s);
    double deadline = mw_now() + 250;
    while (!stopped && s->output.size > s->sent && mw_now() < deadline) {
        struct pollfd out = {1, POLLOUT, 0};
        if (poll(&out, 1, 10) > 0 && (out.revents & POLLOUT)) { if (!flush(s)) break; }
        if (out.revents & (POLLERR | POLLHUP | POLLNVAL)) break;
    }
    fcntl(0, F_SETFL, input_flags); fcntl(1, F_SETFL, output_flags);
    free(input);
    return failed || s->closing ? 2 : 0;
}
