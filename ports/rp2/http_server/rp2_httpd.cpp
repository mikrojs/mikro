/* The HTTP server under native:mikro/http_server on the Pico 2 W (see
 * rp2_httpd.h). Like esp_http_server with HTTPD_DEFAULT_CONFIG(): up to 7 open
 * connections kept alive between requests, a 5 s receive and send timeout, a
 * 512-byte URI, and an error response followed by a close for a request it
 * cannot parse. Sockets are non-blocking in use (MSG_DONTWAIT plus poll), so a
 * stalled client cannot hold the task past a timeout.
 *
 * Not lwIP's httpd (pico_lwip_http): it only accepts GET and POST, gives GET
 * handlers no request headers, fixes the port at build time and cannot be
 * stopped, so an app restart could never release the port. */

#include "rp2_httpd.h"

#include <netinet/in.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#define MIK_HTTPD_MAX_OPEN_SOCKETS 7
#define MIK_HTTPD_BACKLOG 5
#define MIK_HTTPD_MAX_URI_LEN 512
#define MIK_HTTPD_MAX_RESP_HEADERS 8
#define MIK_HTTPD_TIMEOUT_MS 5000
/* How often a waiting task wakes to check for httpd_stop(). */
#define MIK_HTTPD_POLL_MS 250
/* Request line and headers; a longer head gets 414 or 431. */
#define MIK_HTTPD_HEAD_MAX 1536
#define MIK_HTTPD_STACK_BYTES 4096
/* Above the JS task (1), like esp_http_server's task on ESP32. */
#define MIK_HTTPD_TASK_PRIORITY 2

struct MIKHttpdHeader {
    const char* field;
    const char* value;
};

struct httpd_data {
    httpd_config_t config;
    int listen_fd;
    int fds[MIK_HTTPD_MAX_OPEN_SOCKETS]; /* -1 when free */
    volatile bool stop;
    SemaphoreHandle_t done; /* given by the task once every socket is closed */
    StaticSemaphore_t done_buf;
    TaskHandle_t task;
    StaticTask_t tcb;
    StackType_t stack[MIK_HTTPD_STACK_BYTES / sizeof(StackType_t)];

    /* The request being served. head[] holds its head and then any bytes that
     * came with it: body first, then a pipelined request. */
    httpd_req_t req;
    int fd;
    char head[MIK_HTTPD_HEAD_MAX];
    size_t head_len; /* through the blank line */
    size_t buf_len;  /* bytes received into head[] */
    size_t pend_off; /* next unread byte in head[] */
    size_t remaining;  /* body bytes not read yet */
    const char* hdrs;  /* header lines; nullptr once the response starts */
    const char* status;
    MIKHttpdHeader resp_hdrs[MIK_HTTPD_MAX_RESP_HEADERS];
    size_t resp_hdr_count;
    bool head_sent;
    bool failed; /* a send failed: close after this request */
    char tx[TCP_MSS];
    size_t tx_len;
};

/* ── Socket I/O ─────────────────────────────────────────────────────── */

/* 1 when ready, 0 on timeout, -1 on error. */
static int mik__httpd_poll(int fd, short events, int timeout_ms) {
    struct pollfd p = {fd, events, 0};
    return poll(&p, 1, timeout_ms);
}

/* Waits up to the timeout in short slices, so httpd_stop() does not wait out a
 * slow client. 1 when ready, 0 on timeout, -1 on error or stop. */
static int mik__httpd_wait(httpd_data* hd, int fd, short events) {
    for (int waited = 0; waited < MIK_HTTPD_TIMEOUT_MS; waited += MIK_HTTPD_POLL_MS) {
        if (hd->stop) return -1;
        int ready = mik__httpd_poll(fd, events, MIK_HTTPD_POLL_MS);
        if (ready != 0) return ready;
    }
    return 0;
}

/* A byte count, 0 when the client has closed, or HTTPD_SOCK_ERR_*. */
static int mik__httpd_recv(httpd_data* hd, int fd, char* buf, size_t len) {
    for (;;) {
        int ready = mik__httpd_wait(hd, fd, POLLIN);
        if (ready == 0) return HTTPD_SOCK_ERR_TIMEOUT;
        if (ready < 0) return HTTPD_SOCK_ERR_FAIL;
        ssize_t n = recv(fd, buf, len, MSG_DONTWAIT);
        if (n >= 0) return static_cast<int>(n);
        if (errno != EWOULDBLOCK && errno != EAGAIN) return HTTPD_SOCK_ERR_FAIL;
    }
}

static bool mik__httpd_send_all(httpd_data* hd, int fd, const char* p, size_t len) {
    while (len > 0) {
        ssize_t n = send(fd, p, len, MSG_DONTWAIT);
        if (n > 0) {
            p += n;
            len -= static_cast<size_t>(n);
        } else if (n < 0 && (errno == EWOULDBLOCK || errno == EAGAIN)) {
            if (mik__httpd_wait(hd, fd, POLLOUT) <= 0) return false;
        } else {
            return false;
        }
    }
    return true;
}

/* Responses go out through tx[] so a head and a small body share a segment. */
static int mik__httpd_flush(httpd_data* hd) {
    if (!hd->failed && hd->tx_len > 0 && !mik__httpd_send_all(hd, hd->fd, hd->tx, hd->tx_len)) {
        hd->failed = true;
    }
    hd->tx_len = 0;
    return hd->failed ? -1 : 0;
}

static void mik__httpd_write(httpd_data* hd, const char* p, size_t len) {
    while (len > 0 && !hd->failed) {
        size_t n = sizeof(hd->tx) - hd->tx_len;
        if (n > len) n = len;
        memcpy(hd->tx + hd->tx_len, p, n);
        hd->tx_len += n;
        p += n;
        len -= n;
        if (hd->tx_len == sizeof(hd->tx)) mik__httpd_flush(hd);
    }
}

static void mik__httpd_puts(httpd_data* hd, const char* s) {
    mik__httpd_write(hd, s, strlen(s));
}

/* ── Request ────────────────────────────────────────────────────────── */

static const char* mik__httpd_find_hdr(httpd_data* hd, const char* field, size_t* len) {
    const char* p = hd->hdrs;
    if (!p) return nullptr;
    size_t flen = strlen(field);
    const char* end = hd->head + hd->head_len - 2; /* the blank line */
    while (p < end) {
        auto* eol = static_cast<const char*>(memmem(p, end + 2 - p, "\r\n", 2));
        if (static_cast<size_t>(eol - p) > flen && p[flen] == ':' &&
            strncasecmp(p, field, flen) == 0) {
            const char* v = p + flen + 1;
            while (v < eol && (*v == ' ' || *v == '\t')) v++;
            const char* e = eol;
            while (e > v && (e[-1] == ' ' || e[-1] == '\t')) e--;
            *len = static_cast<size_t>(e - v);
            return v;
        }
        p = eol + 2;
    }
    return nullptr;
}

/* Answers a request that never reaches the handler, then closes the
 * connection, as esp_http_server does. */
static bool mik__httpd_fail(httpd_data* hd, httpd_err_code_t error) {
    httpd_resp_send_err(&hd->req, error, nullptr);
    return false;
}

static int mik__httpd_parse_method(const char* s) {
    /* Indexed by httpd_method_t. */
    static const char* const kMethods[] = {"DELETE", "GET",     "HEAD", "POST",
                                           "PUT",    "OPTIONS", "PATCH"};
    for (int i = 0; i < static_cast<int>(sizeof(kMethods) / sizeof(kMethods[0])); i++) {
        if (strcmp(s, kMethods[i]) == 0) return i;
    }
    return -1;
}

/* Reads and parses the next request head on hd->fd. Returns false to close
 * the connection. */
static bool mik__httpd_read_req(httpd_data* hd) {
    httpd_req_t* r = &hd->req;
    *r = {};
    r->handle = hd;
    r->method = HTTP_GET;
    r->user_ctx = hd->config.user_ctx;
    hd->hdrs = nullptr;
    hd->status = nullptr;
    hd->resp_hdr_count = 0;
    hd->head_sent = false;
    hd->failed = false;
    hd->tx_len = 0;
    hd->pend_off = 0;
    hd->remaining = 0;

    char* end;
    while (!(end = static_cast<char*>(memmem(hd->head, hd->buf_len, "\r\n\r\n", 4)))) {
        if (hd->buf_len == sizeof(hd->head)) {
            bool line_done = memchr(hd->head, '\n', hd->buf_len) != nullptr;
            return mik__httpd_fail(
                hd, line_done ? HTTPD_431_REQ_HDR_FIELDS_TOO_LARGE : HTTPD_414_URI_TOO_LONG);
        }
        int n = mik__httpd_recv(hd, hd->fd, hd->head + hd->buf_len, sizeof(hd->head) - hd->buf_len);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && hd->buf_len > 0) {
            return mik__httpd_fail(hd, HTTPD_408_REQ_TIMEOUT);
        }
        if (n <= 0) return false;
        hd->buf_len += static_cast<size_t>(n);
    }
    hd->head_len = static_cast<size_t>(end - hd->head) + 4;
    hd->pend_off = hd->head_len;

    /* Request line: METHOD SP target SP HTTP/1.x */
    auto* line_end = static_cast<char*>(memmem(hd->head, hd->head_len, "\r\n", 2));
    *line_end = '\0';
    char* uri = strchr(hd->head, ' ');
    if (!uri) return mik__httpd_fail(hd, HTTPD_400_BAD_REQUEST);
    *uri++ = '\0';
    char* version = strchr(uri, ' ');
    if (!version) return mik__httpd_fail(hd, HTTPD_400_BAD_REQUEST);
    *version++ = '\0';
    if (version - 1 - uri > MIK_HTTPD_MAX_URI_LEN) {
        return mik__httpd_fail(hd, HTTPD_414_URI_TOO_LONG);
    }
    if (strncmp(version, "HTTP/", 5) != 0) return mik__httpd_fail(hd, HTTPD_400_BAD_REQUEST);
    if (strcmp(version + 5, "1.1") != 0 && strcmp(version + 5, "1.0") != 0) {
        return mik__httpd_fail(hd, HTTPD_505_VERSION_NOT_SUPPORTED);
    }
    int method = mik__httpd_parse_method(hd->head);
    if (method < 0) return mik__httpd_fail(hd, HTTPD_405_METHOD_NOT_ALLOWED);
    r->method = method;
    /* The ESP module registers "/*", which an absolute-form target misses. */
    if (uri[0] != '/') return mik__httpd_fail(hd, HTTPD_404_NOT_FOUND);
    r->uri = uri;

    hd->hdrs = line_end + 2;
    size_t len;
    /* esp_http_server has no chunked request bodies either. */
    if (mik__httpd_find_hdr(hd, "Transfer-Encoding", &len)) {
        return mik__httpd_fail(hd, HTTPD_411_LENGTH_REQUIRED);
    }
    const char* cl = mik__httpd_find_hdr(hd, "Content-Length", &len);
    if (cl) {
        if (len == 0 || len > 9) return mik__httpd_fail(hd, HTTPD_400_BAD_REQUEST);
        size_t v = 0;
        for (size_t i = 0; i < len; i++) {
            if (cl[i] < '0' || cl[i] > '9') return mik__httpd_fail(hd, HTTPD_400_BAD_REQUEST);
            v = v * 10 + static_cast<size_t>(cl[i] - '0');
        }
        r->content_len = v;
        hd->remaining = v;
    }
    return true;
}

/* Reads and drops what the handler left of the body. */
static bool mik__httpd_drain(httpd_data* hd) {
    while (hd->remaining > 0) {
        if (httpd_req_recv(&hd->req, hd->tx, sizeof(hd->tx)) <= 0) return false;
    }
    return true;
}

/* Serves the requests waiting on fd. Returns false to close the connection. */
static bool mik__httpd_serve(httpd_data* hd, int fd) {
    hd->fd = fd;
    hd->buf_len = 0;
    do {
        if (!mik__httpd_read_req(hd)) return false;
        hd->config.handler(&hd->req);
        hd->hdrs = nullptr;
        if (hd->failed || hd->stop || !mik__httpd_drain(hd)) return false;
        /* Keep what follows the body: the start of a pipelined request. */
        hd->buf_len -= hd->pend_off;
        memmove(hd->head, hd->head + hd->pend_off, hd->buf_len);
    } while (hd->buf_len > 0);
    return true;
}

/* ── Server task ────────────────────────────────────────────────────── */

static void mik__httpd_accept(httpd_data* hd) {
    int fd = accept(hd->listen_fd, nullptr, nullptr);
    if (fd < 0) return;
    /* Responses are already coalesced in tx[]; send each flush at once. */
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    for (int& slot : hd->fds) {
        if (slot < 0) {
            slot = fd;
            return;
        }
    }
    close(fd);
}

static void mik__httpd_task(void* arg) {
    auto* hd = static_cast<httpd_data*>(arg);
    while (!hd->stop) {
        struct pollfd fds[MIK_HTTPD_MAX_OPEN_SOCKETS + 1];
        int slots[MIK_HTTPD_MAX_OPEN_SOCKETS + 1];
        nfds_t n = 0;
        bool slot_free = false;
        for (int i = 0; i < MIK_HTTPD_MAX_OPEN_SOCKETS; i++) {
            if (hd->fds[i] < 0) {
                slot_free = true;
                continue;
            }
            fds[n] = {hd->fds[i], POLLIN, 0};
            slots[n++] = i;
        }
        /* With every slot taken, new connections wait in lwIP's accept queue. */
        if (slot_free) {
            fds[n] = {hd->listen_fd, POLLIN, 0};
            slots[n++] = -1;
        }
        int ready = poll(fds, n, MIK_HTTPD_POLL_MS);
        /* poll fails when lwIP cannot allocate; wait rather than spin above JS. */
        if (ready < 0) vTaskDelay(pdMS_TO_TICKS(MIK_HTTPD_POLL_MS));
        if (ready <= 0) continue;
        for (nfds_t i = 0; i < n && !hd->stop; i++) {
            if (fds[i].revents == 0) continue;
            if (slots[i] < 0) {
                mik__httpd_accept(hd);
            } else if (!mik__httpd_serve(hd, fds[i].fd)) {
                close(fds[i].fd);
                hd->fds[slots[i]] = -1;
            }
        }
    }
    for (int fd : hd->fds) {
        if (fd >= 0) close(fd);
    }
    close(hd->listen_fd);
    xSemaphoreGive(hd->done);
    vTaskSuspend(nullptr);
}

int httpd_start(httpd_handle_t* handle, const httpd_config_t* config) {
    auto* hd = static_cast<httpd_data*>(calloc(1, sizeof(httpd_data)));
    if (!hd) return ENOMEM;
    hd->config = *config;

    /* Dual-stack, as esp_http_server binds with IPv6 enabled. */
    int fd = socket(AF_INET6, SOCK_STREAM, 0);
    if (fd < 0) {
        int err = errno;
        free(hd);
        return err;
    }
    /* Lets the next app bind the port while closed connections sit in
     * TIME_WAIT. Fails, as on ESP32, when lwIP is built without SO_REUSE. */
    int enable = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &enable, sizeof(enable));
    struct sockaddr_in6 addr = {};
    addr.sin6_family = AF_INET6;
    addr.sin6_port = htons(config->server_port);
    if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0 ||
        listen(fd, MIK_HTTPD_BACKLOG) < 0) {
        int err = errno;
        close(fd);
        free(hd);
        return err;
    }
    hd->listen_fd = fd;
    for (int& slot : hd->fds) slot = -1;

    /* Static objects in hd, so neither can fail once hd is allocated. */
    hd->done = xSemaphoreCreateBinaryStatic(&hd->done_buf);
    hd->task = xTaskCreateStatic(mik__httpd_task, "httpd",
                                 MIK_HTTPD_STACK_BYTES / sizeof(StackType_t), hd,
                                 MIK_HTTPD_TASK_PRIORITY, hd->stack, &hd->tcb);
    *handle = hd;
    return 0;
}

void httpd_stop(httpd_handle_t hd) {
    hd->stop = true;
    xSemaphoreTake(hd->done, portMAX_DELAY);
    vTaskDelete(hd->task);
    free(hd);
}

/* ── Request API ────────────────────────────────────────────────────── */

int httpd_req_recv(httpd_req_t* r, char* buf, size_t buf_len) {
    httpd_data* hd = r->handle;
    if (buf_len > hd->remaining) buf_len = hd->remaining;
    if (buf_len == 0) return 0;
    size_t pending = hd->buf_len - hd->pend_off;
    if (pending > 0) {
        size_t n = pending < buf_len ? pending : buf_len;
        memcpy(buf, hd->head + hd->pend_off, n);
        hd->pend_off += n;
        hd->remaining -= n;
        return static_cast<int>(n);
    }
    int n = mik__httpd_recv(hd, hd->fd, buf, buf_len);
    if (n == 0) return HTTPD_SOCK_ERR_FAIL; /* closed before the end of the body */
    if (n > 0) hd->remaining -= static_cast<size_t>(n);
    return n;
}

size_t httpd_req_get_hdr_value_len(httpd_req_t* r, const char* field) {
    size_t len = 0;
    return mik__httpd_find_hdr(r->handle, field, &len) ? len : 0;
}

int httpd_req_get_hdr_value_str(httpd_req_t* r, const char* field, char* val, size_t val_size) {
    size_t len = 0;
    const char* v = mik__httpd_find_hdr(r->handle, field, &len);
    if (!v || val_size == 0) return -1;
    if (len >= val_size) len = val_size - 1;
    memcpy(val, v, len);
    val[len] = '\0';
    return 0;
}

/* ── Response API ───────────────────────────────────────────────────── */

void httpd_resp_set_status(httpd_req_t* r, const char* status) {
    r->handle->status = status;
}

void httpd_resp_set_hdr(httpd_req_t* r, const char* field, const char* value) {
    httpd_data* hd = r->handle;
    /* esp_http_server drops headers past max_resp_headers the same way. */
    if (hd->resp_hdr_count == MIK_HTTPD_MAX_RESP_HEADERS) return;
    hd->resp_hdrs[hd->resp_hdr_count++] = {field, value};
}

static void mik__httpd_write_head(httpd_data* hd, const char* framing) {
    mik__httpd_puts(hd, "HTTP/1.1 ");
    mik__httpd_puts(hd, hd->status ? hd->status : "200 OK");
    mik__httpd_puts(hd, "\r\n");
    bool has_type = false;
    for (size_t i = 0; i < hd->resp_hdr_count; i++) {
        if (strcasecmp(hd->resp_hdrs[i].field, "Content-Type") == 0) has_type = true;
    }
    /* esp_http_server's default type, which it sends even next to the app's own. */
    if (!has_type) mik__httpd_puts(hd, "Content-Type: text/html\r\n");
    mik__httpd_puts(hd, framing);
    for (size_t i = 0; i < hd->resp_hdr_count; i++) {
        mik__httpd_puts(hd, hd->resp_hdrs[i].field);
        mik__httpd_puts(hd, ": ");
        mik__httpd_puts(hd, hd->resp_hdrs[i].value);
        mik__httpd_puts(hd, "\r\n");
    }
    mik__httpd_puts(hd, "\r\n");
    hd->head_sent = true;
    hd->hdrs = nullptr;
}

int httpd_resp_send(httpd_req_t* r, const char* buf, size_t buf_len) {
    httpd_data* hd = r->handle;
    char framing[32];
    snprintf(framing, sizeof(framing), "Content-Length: %u\r\n", static_cast<unsigned>(buf_len));
    mik__httpd_write_head(hd, framing);
    if (buf && r->method != HTTP_HEAD) mik__httpd_write(hd, buf, buf_len);
    return mik__httpd_flush(hd);
}

int httpd_resp_send_chunk(httpd_req_t* r, const char* buf, size_t buf_len) {
    httpd_data* hd = r->handle;
    if (!hd->head_sent) mik__httpd_write_head(hd, "Transfer-Encoding: chunked\r\n");
    if (r->method != HTTP_HEAD) {
        char size[12];
        snprintf(size, sizeof(size), "%x\r\n", static_cast<unsigned>(buf_len));
        mik__httpd_puts(hd, size);
        if (buf) mik__httpd_write(hd, buf, buf_len);
        mik__httpd_puts(hd, "\r\n");
    }
    return mik__httpd_flush(hd);
}

void httpd_resp_send_err(httpd_req_t* r, httpd_err_code_t error, const char* usr_msg) {
    /* Indexed by httpd_err_code_t; the texts are esp_http_server's. */
    static const char* const kErrors[][2] = {
        {"400 Bad Request", "Bad request syntax"},
        {"404 Not Found", "Nothing matches the given URI"},
        {"405 Method Not Allowed", "Specified method is invalid for this resource"},
        {"408 Request Timeout", "Server closed this connection"},
        {"411 Length Required", "Client must specify Content-Length"},
        {"414 URI Too Long", "URI is too long"},
        {"431 Request Header Fields Too Large", "Header fields are too long"},
        {"500 Internal Server Error", "Server has encountered an unexpected error"},
        {"505 Version Not Supported", "HTTP version not supported by server"},
    };
    const char* msg = usr_msg ? usr_msg : kErrors[error][1];
    httpd_resp_set_status(r, kErrors[error][0]);
    httpd_resp_send(r, msg, strlen(msg));
}
