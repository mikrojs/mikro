/**
 * native:mikro/http for the Pico 2 W: the contract of the ESP32 module
 * (mik_http.cpp in @mikrojs/firmware) on lwIP sockets and mbedTLS. Each request
 * runs in its own task that does blocking I/O and posts messages to a queue,
 * which the loop consumer drains on the JS task. As with esp_http_client in
 * streaming mode, redirects are returned to JS, not followed, and the
 * connection is not reused. Native code (the OTA client) shares the same
 * tasks and budgets through mikrojs/http_native.h.
 */

#include <strings.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "FreeRTOS.h"
#include "ca_roots.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/platform.h"
#include "mbedtls/ssl.h"
#include "mikrojs/http_native.h"
#include "mikrojs/mikrojs.h"
#include "mikrojs/platform.h"
#include "mikrojs/private.h"
#include "mikrojs/utils.h"
#include "pico/rand.h"
#include "queue.h"
#include "rp2_cyw43.h"
#include "semphr.h"
#include "task.h"

/* Dynamic module data slot, allocated on first import */
static int mik__http_slot = -1;

struct MIKHttpState;

/* Helper to access HTTP state from runtime module_data slot */
static inline MIKHttpState*& mik__http_st(MIKRuntime* rt) {
    return reinterpret_cast<MIKHttpState*&>(rt->module_data[mik__http_slot]);
}

/* Words (6 KB). The task's frame is about 1.1 KB and mbedTLS's deepest path
 * (an RSA-PSS signature check) about 2.5 KB more, per -fstack-usage. */
#define MIK_HTTP_TASK_STACK_WORDS 1536
#define MIK_HTTP_CHUNK_SIZE 2048
#define MIK_HTTP_MAX_PENDING 4
#define MIK_HTTP_MAX_CHUNKS_INFLIGHT 8
/* Idle limit for connect and for each read or write, as esp_http_client's
 * timeout_ms in the ESP32 module. */
#define MIK_HTTP_TIMEOUT_MS 10000
/* Sockets are polled, so a wait notices a cancel within this time; a cancel
 * would not wake a blocked select. */
#define MIK_HTTP_POLL_MS 10
/* Longest status or header line accepted. */
#define MIK_HTTP_MAX_LINE 8192
/* Most bytes of response head accepted, interim 1xx responses included. */
#define MIK_HTTP_MAX_HEAD (16 * 1024)
/* Refuse to start a task below this, leaving room for JS and lwIP, which share
 * the heap. An HTTPS request needs about 40 KB more, but mbedTLS fails cleanly
 * when it runs out. */
static constexpr size_t kMinFreeHeap = 16 * 1024;

/* ── Types ─────────────────────────────────────────────────────────── */

struct MIKHttpHeader {
    char* key;
    char* value;
};

enum MIKHttpMsgKind : uint8_t {
    MIK_HTTP_MSG_HEADERS,
    MIK_HTTP_MSG_CHUNK,
    MIK_HTTP_MSG_END,
    MIK_HTTP_MSG_ERROR,
};

struct MIKHttpMsg {
    uint32_t id;
    MIKHttpMsgKind kind;
    /* HEADERS */
    int status;
    MIKHttpHeader* headers;
    size_t header_count;
    /* CHUNK */
    uint8_t* chunk_data;
    size_t chunk_len;
    /* ERROR */
    bool is_cancelled;
    char* error_message;
};

struct MIKHttpQueuedMsg {
    MIKHttpMsgKind kind;
    uint8_t* chunk_data;
    size_t chunk_len;
    bool is_cancelled;
    char* error_message;
    MIKHttpQueuedMsg* next;
};

struct MIKHttpPending {
    uint32_t id;
    std::atomic<bool>* cancelled;
    bool js_cancelled;
    /* Native requests only: when this request stops being worth waiting for,
     * in boot microseconds. 0 means no deadline. */
    int64_t deadline_us;

    /* `done == nullptr` means this is a JS request and the promises below are
     * live. Otherwise messages route to the sink and the promises are unused. */
    MIKHttpNativeSink sink;

    MIKPromise headers_promise;
    bool headers_resolved;

    MIKPromise next_promise;
    bool next_promise_active;

    MIKHttpQueuedMsg* queue_head;
    MIKHttpQueuedMsg* queue_tail;
};

struct MIKHttpState {
    QueueHandle_t result_queue;
    SemaphoreHandle_t inflight;
    MIKHttpPending pending[MIK_HTTP_MAX_PENDING];
    size_t pending_count = 0;
    uint32_t next_id = 1;
};

struct MIKHttpRequest {
    char* url;
    const char* method;
    uint8_t* body;
    size_t body_len;
    MIKHttpHeader* headers;
    size_t header_count;
};

/* ── Background task ───────────────────────────────────────────────── */

struct MIKHttpTaskArgs {
    uint32_t id;
    MIKHttpRequest req;
    QueueHandle_t result_queue;
    SemaphoreHandle_t inflight;
    std::atomic<bool>* cancelled;
};

/* The methods esp_http_client knows; anything else is sent as GET, as there. */
static const char* const kMethods[] = {"GET",    "POST", "PUT",    "PATCH",
                                       "DELETE", "HEAD", "OPTIONS"};

static const char* mik__method_from_string(const char* method) {
    if (!method) return "GET";
    for (const char* m : kMethods) {
        if (strcasecmp(method, m) == 0) return m;
    }
    return "GET";
}

static void mik__http_free_headers(MIKHttpHeader* headers, size_t count) {
    for (size_t i = 0; i < count; i++) {
        free(headers[i].key);
        free(headers[i].value);
    }
    free(headers);
}

static void mik__http_free_request(MIKHttpRequest* req) {
    free(req->url);
    free(req->body);
    mik__http_free_headers(req->headers, req->header_count);
}

struct MIKHttpUrl {
    bool tls;
    bool ipv6;
    char* host;
    uint16_t port;
    const char* path; /* path and query, without the fragment */
    size_t path_len;
};

/* scheme://host[:port][/path][?query][#fragment], host possibly [IPv6]. */
static bool mik__http_parse_url(const char* url, MIKHttpUrl* u) {
    const char* p;
    if (strncasecmp(url, "http://", 7) == 0) {
        u->tls = false;
        u->port = 80;
        p = url + 7;
    } else if (strncasecmp(url, "https://", 8) == 0) {
        u->tls = true;
        u->port = 443;
        p = url + 8;
    } else {
        return false;
    }
    const char* end = p + strcspn(p, "/?#");
    const char* host = p;
    const char* host_end;
    if (*p == '[') {
        host = p + 1;
        host_end = static_cast<const char*>(memchr(host, ']', end - host));
        if (!host_end) return false;
        p = host_end + 1;
        u->ipv6 = true;
    } else {
        host_end = p;
        while (host_end < end && *host_end != ':' && *host_end != '@') host_end++;
        p = host_end;
    }
    /* Credentials in the URL are not supported. */
    if (host_end == host || (p < end && *p != ':')) return false;
    if (p < end) {
        unsigned long port = 0;
        for (p++; p < end; p++) {
            if (*p < '0' || *p > '9') return false;
            port = port * 10 + (*p - '0');
            if (port > 65535) return false;
        }
        if (port == 0) return false;
        u->port = static_cast<uint16_t>(port);
    }
    u->host = strndup(host, host_end - host);
    u->path = end;
    u->path_len = strcspn(end, "#");
    return u->host != nullptr;
}

/* ── Connection ────────────────────────────────────────────────────── */

struct MIKHttpTls {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_ctr_drbg_context drbg;
};

struct MIKHttpConn {
    int fd;
    MIKHttpTls* tls;
    std::atomic<bool>* cancelled;
    bool was_cancelled;
    bool timed_out;
    int sock_errno;
    int tls_err;
    /* Response bytes read but not yet parsed. */
    uint8_t rbuf[512];
    size_t rpos;
    size_t rlen;
    /* Status, header and chunk-size lines. */
    char* line;
    size_t line_cap;
};

/* Waits until the socket can be read (or written), the request is cancelled,
 * or MIK_HTTP_TIMEOUT_MS pass. */
static bool mik__http_wait(MIKHttpConn* c, bool write) {
    TickType_t start = xTaskGetTickCount();
    for (;;) {
        if (c->cancelled->load(std::memory_order_relaxed)) {
            c->was_cancelled = true;
            return false;
        }
        fd_set set;
        fd_set err;
        FD_ZERO(&set);
        FD_ZERO(&err);
        FD_SET(c->fd, &set);
        FD_SET(c->fd, &err);
        struct timeval zero = {};
        int n = select(c->fd + 1, write ? nullptr : &set, write ? &set : nullptr, &err, &zero);
        if (n < 0) {
            c->sock_errno = errno;
            return false;
        }
        if (n > 0) return true;
        if (xTaskGetTickCount() - start >= pdMS_TO_TICKS(MIK_HTTP_TIMEOUT_MS)) {
            c->timed_out = true;
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(MIK_HTTP_POLL_MS));
    }
}

/* > 0 bytes, 0 at end of stream, < 0 on error. */
static int mik__http_sock_recv(MIKHttpConn* c, uint8_t* buf, size_t len) {
    for (;;) {
        if (!mik__http_wait(c, false)) return -1;
        ssize_t n = recv(c->fd, buf, len, 0);
        if (n >= 0) return static_cast<int>(n);
        if (errno != EWOULDBLOCK && errno != EAGAIN) {
            c->sock_errno = errno;
            return -1;
        }
    }
}

static int mik__http_sock_send(MIKHttpConn* c, const uint8_t* buf, size_t len) {
    for (;;) {
        if (!mik__http_wait(c, true)) return -1;
        ssize_t n = send(c->fd, buf, len, 0);
        if (n > 0) return static_cast<int>(n);
        if (n < 0 && errno != EWOULDBLOCK && errno != EAGAIN) {
            c->sock_errno = errno;
            return -1;
        }
    }
}

static int mik__http_tls_send(void* ctx, const unsigned char* buf, size_t len) {
    int n = mik__http_sock_send(static_cast<MIKHttpConn*>(ctx), buf, len);
    return n < 0 ? MBEDTLS_ERR_NET_SEND_FAILED : n;
}

static int mik__http_tls_recv(void* ctx, unsigned char* buf, size_t len) {
    int n = mik__http_sock_recv(static_cast<MIKHttpConn*>(ctx), buf, len);
    return n < 0 ? MBEDTLS_ERR_NET_RECV_FAILED : n;
}

/* CTR_DRBG's seed, from pico_rand, which mixes in the RP2350's TRNG. */
static int mik__http_entropy(void* ctx, unsigned char* out, size_t len) {
    (void)ctx;
    while (len > 0) {
        uint64_t r = get_rand_64();
        size_t n = len < sizeof(r) ? len : sizeof(r);
        memcpy(out, &r, n);
        out += n;
        len -= n;
    }
    return 0;
}

/* The trusted roots whose subject is the certificate's issuer, parsed in
 * place from flash. mbedTLS frees the list (mbedtls_free) after one link. */
static int mik__http_ca_cb(void* ctx, const mbedtls_x509_crt* child,
                           mbedtls_x509_crt** candidates) {
    (void)ctx;
    mbedtls_x509_crt* found = nullptr;
    for (unsigned i = 0; i < mik__ca_root_count; i++) {
        const MIKCaRoot* r = &mik__ca_roots[i];
        if (r->subject_len != child->issuer_raw.len ||
            memcmp(r->der + r->subject_off, child->issuer_raw.p, r->subject_len) != 0) {
            continue;
        }
        if (!found) {
            found = static_cast<mbedtls_x509_crt*>(mbedtls_calloc(1, sizeof(mbedtls_x509_crt)));
            if (!found) return MBEDTLS_ERR_X509_ALLOC_FAILED;
            mbedtls_x509_crt_init(found);
        }
        mbedtls_x509_crt_parse_der_nocopy(found, r->der, r->der_len);
    }
    *candidates = found;
    return 0;
}

/* Returns nullptr once connected, or why it failed. */
static const char* mik__http_connect(MIKHttpConn* c, const MIKHttpUrl* u) {
    /* lwIP's DNS and sockets need its core lock, which exists once WiFi has
     * started lwIP. */
    if (!mik__rp2_cyw43_lwip_up()) return "WiFi is not started";

    struct addrinfo hints = {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = nullptr;
    if (getaddrinfo(u->host, nullptr, &hints, &res) != 0 || !res) return "DNS lookup failed";
    struct sockaddr_storage addr = {};
    memcpy(&addr, res->ai_addr, res->ai_addrlen);
    socklen_t addr_len = res->ai_addrlen;
    int family = res->ai_family;
    freeaddrinfo(res);
    if (family == AF_INET) {
        reinterpret_cast<struct sockaddr_in*>(&addr)->sin_port = htons(u->port);
    } else {
        reinterpret_cast<struct sockaddr_in6*>(&addr)->sin6_port = htons(u->port);
    }

    c->fd = socket(family, SOCK_STREAM, IPPROTO_TCP);
    if (c->fd < 0) {
        c->sock_errno = errno;
        return "could not open a socket";
    }
    int on = 1;
    ioctlsocket(c->fd, FIONBIO, &on);
    if (connect(c->fd, reinterpret_cast<struct sockaddr*>(&addr), addr_len) != 0 &&
        errno != EINPROGRESS) {
        c->sock_errno = errno;
        return "TCP connect failed";
    }
    if (!mik__http_wait(c, true)) return c->timed_out ? "timed out" : "TCP connect failed";
    int so_error = 0;
    socklen_t so_len = sizeof(so_error);
    getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &so_error, &so_len);
    if (so_error != 0) {
        c->sock_errno = so_error;
        return "TCP connect failed";
    }
    return nullptr;
}

static const char* mik__http_tls_start(MIKHttpConn* c, const char* host) {
    auto* t = static_cast<MIKHttpTls*>(calloc(1, sizeof(MIKHttpTls)));
    if (!t) {
        c->tls_err = MBEDTLS_ERR_SSL_ALLOC_FAILED;
        return "TLS setup failed";
    }
    c->tls = t;
    mbedtls_ssl_init(&t->ssl);
    mbedtls_ssl_config_init(&t->conf);
    mbedtls_ctr_drbg_init(&t->drbg);
    int ret = mbedtls_ctr_drbg_seed(&t->drbg, mik__http_entropy, nullptr, nullptr, 0);
    if (ret == 0) {
        ret = mbedtls_ssl_config_defaults(&t->conf, MBEDTLS_SSL_IS_CLIENT,
                                          MBEDTLS_SSL_TRANSPORT_STREAM,
                                          MBEDTLS_SSL_PRESET_DEFAULT);
    }
    if (ret == 0) {
        mbedtls_ssl_conf_authmode(&t->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
        mbedtls_ssl_conf_ca_cb(&t->conf, mik__http_ca_cb, nullptr);
        mbedtls_ssl_conf_rng(&t->conf, mbedtls_ctr_drbg_random, &t->drbg);
        /* Allocates the record buffers: 16 KB in, 2 KB out. */
        ret = mbedtls_ssl_setup(&t->ssl, &t->conf);
    }
    if (ret == 0) ret = mbedtls_ssl_set_hostname(&t->ssl, host);
    if (ret != 0) {
        c->tls_err = ret;
        return "TLS setup failed";
    }
    mbedtls_ssl_set_bio(&t->ssl, c, mik__http_tls_send, mik__http_tls_recv, nullptr);
    while ((ret = mbedtls_ssl_handshake(&t->ssl)) != 0) {
        if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            c->tls_err = ret;
            return c->timed_out ? "TLS handshake timed out" : "TLS handshake failed";
        }
    }
    return nullptr;
}

static void mik__http_close(MIKHttpConn* c) {
    if (c->tls) {
        mbedtls_ssl_free(&c->tls->ssl);
        mbedtls_ssl_config_free(&c->tls->conf);
        mbedtls_ctr_drbg_free(&c->tls->drbg);
        free(c->tls);
        c->tls = nullptr;
    }
    if (c->fd >= 0) {
        closesocket(c->fd);
        c->fd = -1;
    }
    free(c->line);
    c->line = nullptr;
}

/* > 0 bytes, 0 at end of stream, < 0 on error. */
static int mik__http_read(MIKHttpConn* c, uint8_t* buf, size_t len) {
    if (c->rpos < c->rlen) {
        size_t n = c->rlen - c->rpos < len ? c->rlen - c->rpos : len;
        memcpy(buf, c->rbuf + c->rpos, n);
        c->rpos += n;
        return static_cast<int>(n);
    }
    if (!c->tls) return mik__http_sock_recv(c, buf, len);
    for (;;) {
        int n = mbedtls_ssl_read(&c->tls->ssl, buf, len);
        /* 0 is a close without close_notify, which servers commonly do. */
        if (n >= 0) return n;
        if (n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
        if (n != MBEDTLS_ERR_SSL_WANT_READ && n != MBEDTLS_ERR_SSL_WANT_WRITE) {
            c->tls_err = n;
            return -1;
        }
    }
}

static bool mik__http_write(MIKHttpConn* c, const uint8_t* buf, size_t len) {
    while (len > 0) {
        int n = c->tls ? mbedtls_ssl_write(&c->tls->ssl, buf, len)
                       : mik__http_sock_send(c, buf, len);
        if (c->tls && (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE)) {
            continue;
        }
        if (n <= 0) {
            if (c->tls) c->tls_err = n;
            return false;
        }
        buf += n;
        len -= n;
    }
    return true;
}

/* Reads one line, CRLF or LF stripped, into c->line. */
static bool mik__http_read_line(MIKHttpConn* c, size_t* out_len) {
    size_t len = 0;
    for (;;) {
        if (len + 1 >= c->line_cap) {
            if (c->line_cap >= MIK_HTTP_MAX_LINE) return false;
            size_t cap = c->line_cap ? c->line_cap * 2 : 128;
            auto* line = static_cast<char*>(realloc(c->line, cap));
            if (!line) return false;
            c->line = line;
            c->line_cap = cap;
        }
        if (c->rpos == c->rlen) {
            int n = mik__http_read(c, c->rbuf, sizeof(c->rbuf));
            if (n <= 0) return false;
            c->rpos = 0;
            c->rlen = n;
        }
        char ch = static_cast<char>(c->rbuf[c->rpos++]);
        if (ch == '\n') break;
        c->line[len++] = ch;
    }
    if (len > 0 && c->line[len - 1] == '\r') len--;
    c->line[len] = '\0';
    *out_len = len;
    return true;
}

/* ── Request and response ──────────────────────────────────────────── */

struct MIKHttpBuf {
    char* data;
    size_t len;
    size_t cap;
    bool oom;
};

static void mik__buf_append(MIKHttpBuf* b, const char* s, size_t n) {
    if (b->oom) return;
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < b->len + n + 1) cap *= 2;
        auto* data = static_cast<char*>(realloc(b->data, cap));
        if (!data) {
            b->oom = true;
            return;
        }
        b->data = data;
        b->cap = cap;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void mik__buf_str(MIKHttpBuf* b, const char* s) {
    mik__buf_append(b, s, strlen(s));
}

static void mik__buf_header(MIKHttpBuf* b, const char* key, const char* value) {
    mik__buf_str(b, key);
    mik__buf_str(b, ": ");
    mik__buf_str(b, value);
    mik__buf_str(b, "\r\n");
}

static bool mik__http_has_header(const MIKHttpRequest* req, const char* key) {
    for (size_t i = 0; i < req->header_count; i++) {
        if (strcasecmp(req->headers[i].key, key) == 0) return true;
    }
    return false;
}

/* The request line and headers. Defaults as esp_http_client sends them; a
 * header the app sets twice is sent once, with the last value. */
static bool mik__http_build_head(const MIKHttpRequest* req, const MIKHttpUrl* u, MIKHttpBuf* b) {
    mik__buf_str(b, req->method);
    mik__buf_str(b, " ");
    if (u->path_len == 0 || u->path[0] != '/') mik__buf_str(b, "/");
    mik__buf_append(b, u->path, u->path_len);
    mik__buf_str(b, " HTTP/1.1\r\n");
    if (!mik__http_has_header(req, "Host")) {
        mik__buf_str(b, "Host: ");
        if (u->ipv6) mik__buf_str(b, "[");
        mik__buf_str(b, u->host);
        if (u->ipv6) mik__buf_str(b, "]");
        if (u->port != (u->tls ? 443 : 80)) {
            char port[8];
            snprintf(port, sizeof(port), ":%u", u->port);
            mik__buf_str(b, port);
        }
        mik__buf_str(b, "\r\n");
    }
    if (!mik__http_has_header(req, "User-Agent")) {
        mik__buf_header(b, "User-Agent", "mikrojs/" MIK_FW_VERSION);
    }
    if (req->body_len > 0 && !mik__http_has_header(req, "Content-Type")) {
        mik__buf_header(b, "Content-Type", "application/x-www-form-urlencoded");
    }
    bool length_required = strcmp(req->method, "GET") != 0 && strcmp(req->method, "HEAD") != 0 &&
                           strcmp(req->method, "DELETE") != 0;
    if (req->body_len > 0 || length_required) {
        char len[16];
        snprintf(len, sizeof(len), "%u", static_cast<unsigned>(req->body_len));
        mik__buf_header(b, "Content-Length", len);
    }
    /* The connection is never reused, so the server may close it at once. */
    mik__buf_header(b, "Connection", "close");
    for (size_t i = 0; i < req->header_count; i++) {
        const char* key = req->headers[i].key;
        if (strcasecmp(key, "Content-Length") == 0 || strcasecmp(key, "Transfer-Encoding") == 0 ||
            strcasecmp(key, "Connection") == 0) {
            continue;
        }
        bool overridden = false;
        for (size_t j = i + 1; j < req->header_count; j++) {
            if (strcasecmp(key, req->headers[j].key) == 0) overridden = true;
        }
        if (!overridden) mik__buf_header(b, key, req->headers[i].value);
    }
    mik__buf_str(b, "\r\n");
    return !b->oom;
}

enum MIKHttpBodyMode : uint8_t {
    MIK_HTTP_BODY_NONE,
    MIK_HTTP_BODY_LENGTH,
    MIK_HTTP_BODY_CHUNKED,
    MIK_HTTP_BODY_UNTIL_CLOSE,
};

struct MIKHttpResponse {
    int status;
    MIKHttpHeader* headers;
    size_t header_count;
    size_t header_capacity;
    bool oom;
    bool head_too_large;
    MIKHttpBodyMode mode;
    /* LENGTH: bytes left. CHUNKED: bytes left in the current chunk. */
    uint64_t remaining;
    bool chunk_crlf; /* CHUNKED: a chunk's trailing CRLF is still unread */
    bool chunks_done;
};

static void mik__http_add_header(MIKHttpResponse* r, const char* key, size_t key_len,
                                 const char* value, size_t value_len) {
    if (r->oom) return;
    if (r->header_count >= r->header_capacity) {
        size_t new_cap = r->header_capacity == 0 ? 8 : r->header_capacity * 2;
        auto* new_headers =
            static_cast<MIKHttpHeader*>(realloc(r->headers, new_cap * sizeof(MIKHttpHeader)));
        if (!new_headers) {
            r->oom = true;
            return;
        }
        r->headers = new_headers;
        r->header_capacity = new_cap;
    }
    char* k = strndup(key, key_len);
    char* v = strndup(value, value_len);
    if (!k || !v) {
        free(k);
        free(v);
        r->oom = true;
        return;
    }
    r->headers[r->header_count].key = k;
    r->headers[r->header_count].value = v;
    r->header_count++;
}

/* Reads the status line and headers, skipping interim 1xx responses. */
static bool mik__http_read_head(MIKHttpConn* c, const char* method, MIKHttpResponse* r) {
    bool chunked = false;
    bool has_length = false;
    size_t head_bytes = 0;
    for (;;) {
        size_t len;
        if (!mik__http_read_line(c, &len)) return false;
        head_bytes += len + 2;
        if (head_bytes > MIK_HTTP_MAX_HEAD) {
            r->head_too_large = true;
            return false;
        }
        if (len < 12 || strncmp(c->line, "HTTP/1.", 7) != 0 || c->line[8] != ' ') return false;
        r->status = atoi(c->line + 9);
        if (r->status < 100 || r->status > 999) return false;
        chunked = false;
        has_length = false;
        for (;;) {
            if (!mik__http_read_line(c, &len)) return false;
            head_bytes += len + 2;
            if (head_bytes > MIK_HTTP_MAX_HEAD) {
                r->head_too_large = true;
                return false;
            }
            if (len == 0) break;
            const char* colon = static_cast<const char*>(memchr(c->line, ':', len));
            if (!colon || colon == c->line) continue;
            const char* value = colon + 1;
            const char* end = c->line + len;
            while (value < end && (*value == ' ' || *value == '\t')) value++;
            while (end > value && (end[-1] == ' ' || end[-1] == '\t')) end--;
            size_t key_len = colon - c->line;
            if (key_len == 17 && strncasecmp(c->line, "Transfer-Encoding", 17) == 0) {
                /* chunked is the final coding when it appears at all. */
                for (const char* v = value; v + 7 <= end; v++) {
                    if (strncasecmp(v, "chunked", 7) == 0) chunked = true;
                }
            } else if (key_len == 14 && strncasecmp(c->line, "Content-Length", 14) == 0) {
                char* num_end;
                r->remaining = strtoull(value, &num_end, 10);
                has_length = num_end != value;
            }
            if (r->status >= 200 || r->status == 101) {
                mik__http_add_header(r, c->line, key_len, value, end - value);
            }
        }
        if (r->status >= 200 || r->status == 101) break;
    }
    if (strcmp(method, "HEAD") == 0 || r->status == 204 || r->status == 304 ||
        r->status < 200) {
        r->mode = MIK_HTTP_BODY_NONE;
    } else if (chunked) {
        r->mode = MIK_HTTP_BODY_CHUNKED;
        r->remaining = 0;
    } else if (has_length) {
        r->mode = MIK_HTTP_BODY_LENGTH;
    } else {
        r->mode = MIK_HTTP_BODY_UNTIL_CLOSE;
    }
    return true;
}

/* Body bytes with the transfer coding removed: > 0 bytes, 0 at the end of
 * the body, < 0 on error, including a body cut short. */
static int mik__http_read_body(MIKHttpConn* c, MIKHttpResponse* r, uint8_t* buf, size_t len) {
    if (r->mode == MIK_HTTP_BODY_NONE) return 0;
    if (r->mode == MIK_HTTP_BODY_UNTIL_CLOSE) return mik__http_read(c, buf, len);
    if (r->mode == MIK_HTTP_BODY_CHUNKED && r->remaining == 0) {
        if (r->chunks_done) return 0;
        size_t line_len;
        if (r->chunk_crlf) {
            if (!mik__http_read_line(c, &line_len) || line_len != 0) return -1;
            r->chunk_crlf = false;
        }
        if (!mik__http_read_line(c, &line_len)) return -1;
        char* end;
        r->remaining = strtoull(c->line, &end, 16);
        if (end == c->line) return -1;
        if (r->remaining == 0) {
            /* Trailer fields, up to the empty line. */
            do {
                if (!mik__http_read_line(c, &line_len)) return -1;
            } while (line_len != 0);
            r->chunks_done = true;
            return 0;
        }
        r->chunk_crlf = true;
    }
    if (r->remaining == 0) return 0;
    if (r->remaining < len) len = static_cast<size_t>(r->remaining);
    int n = mik__http_read(c, buf, len);
    if (n <= 0) return -1;
    r->remaining -= n;
    return n;
}

static bool mik__http_is_oom(const MIKHttpConn* c) {
    if (c->sock_errno == ENOMEM) return true;
    int code = -c->tls_err;
    int high = code & 0x7f80;
    return high == -MBEDTLS_ERR_SSL_ALLOC_FAILED || high == -MBEDTLS_ERR_X509_ALLOC_FAILED ||
           high == -MBEDTLS_ERR_PK_ALLOC_FAILED || high == -MBEDTLS_ERR_ECP_ALLOC_FAILED ||
           (code & 0x7f) == -MBEDTLS_ERR_MPI_ALLOC_FAILED;
}

static void mik__post_headers(QueueHandle_t q, uint32_t id, int status,
                              MIKHttpHeader* headers, size_t header_count) {
    MIKHttpMsg m = {};
    m.id = id;
    m.kind = MIK_HTTP_MSG_HEADERS;
    m.status = status;
    m.headers = headers;
    m.header_count = header_count;
    xQueueSend(q, &m, portMAX_DELAY);
}

static void mik__post_chunk(QueueHandle_t q, uint32_t id, uint8_t* data, size_t len) {
    MIKHttpMsg m = {};
    m.id = id;
    m.kind = MIK_HTTP_MSG_CHUNK;
    m.chunk_data = data;
    m.chunk_len = len;
    xQueueSend(q, &m, portMAX_DELAY);
}

static void mik__post_end(QueueHandle_t q, uint32_t id) {
    MIKHttpMsg m = {};
    m.id = id;
    m.kind = MIK_HTTP_MSG_END;
    xQueueSend(q, &m, portMAX_DELAY);
}

static void mik__post_error(QueueHandle_t q, uint32_t id, const char* msg, bool cancelled) {
    MIKHttpMsg m = {};
    m.id = id;
    m.kind = MIK_HTTP_MSG_ERROR;
    m.is_cancelled = cancelled;
    /* NULL under OOM reads as "" on the JS side. */
    m.error_message = strdup(msg);
    xQueueSend(q, &m, portMAX_DELAY);
}

static bool mik__task_cancelled(MIKHttpTaskArgs* args) {
    return args->cancelled->load(std::memory_order_relaxed);
}

static void mik__http_task(void* arg) {
    auto* args = static_cast<MIKHttpTaskArgs*>(arg);

    MIKHttpConn conn = {};
    conn.fd = -1;
    conn.cancelled = args->cancelled;
    MIKHttpUrl url = {};
    MIKHttpResponse resp = {};
    MIKHttpBuf head = {};
    bool headers_posted = false;
    bool cancelled = false;
    char error_buf[384] = {0};
    bool have_error = false;
    const char* reason = nullptr;

    if (!mik__http_parse_url(args->req.url, &url)) {
        snprintf(error_buf, sizeof(error_buf), "fetch failed: invalid URL %s", args->req.url);
        have_error = true;
        goto cleanup;
    }
    if (!mik__http_build_head(&args->req, &url, &head)) {
        snprintf(error_buf, sizeof(error_buf), "out of memory");
        have_error = true;
        goto cleanup;
    }

    if (mik__task_cancelled(args)) {
        cancelled = true;
        goto cleanup;
    }

    reason = mik__http_connect(&conn, &url);
    if (!reason && url.tls) reason = mik__http_tls_start(&conn, url.host);
    if (!reason && !mik__http_write(&conn, reinterpret_cast<uint8_t*>(head.data), head.len)) {
        reason = conn.timed_out ? "timed out" : "could not send the request";
    }
    if (reason) {
        if (conn.was_cancelled || mik__task_cancelled(args)) {
            cancelled = true;
            goto cleanup;
        }
        uint32_t flags = conn.tls ? mbedtls_ssl_get_verify_result(&conn.tls->ssl) : 0;
        snprintf(error_buf, sizeof(error_buf),
                 "fetch failed: %s %s (%s, errno=%d, mbedtls=-0x%04x, flags=0x%x, sysFree=%u)",
                 mik__http_is_oom(&conn) ? "out of memory connecting to" : "could not connect to",
                 args->req.url, reason, conn.sock_errno, -conn.tls_err,
                 static_cast<unsigned>(flags == UINT32_MAX ? 0 : flags),
                 static_cast<unsigned>(MIK_GetPlatform()->get_free_system_mem()));
        have_error = true;
        goto cleanup;
    }
    free(head.data);
    head.data = nullptr;

    if (mik__task_cancelled(args)) {
        cancelled = true;
        goto cleanup;
    }

    if (args->req.body && args->req.body_len > 0) {
        if (!mik__http_write(&conn, args->req.body, args->req.body_len)) {
            if (conn.was_cancelled) {
                cancelled = true;
                goto cleanup;
            }
            snprintf(error_buf, sizeof(error_buf),
                     "fetch failed: could not send request body to %s", args->req.url);
            have_error = true;
            goto cleanup;
        }
    }

    if (mik__task_cancelled(args)) {
        cancelled = true;
        goto cleanup;
    }

    if (!mik__http_read_head(&conn, args->req.method, &resp)) {
        if (conn.was_cancelled) {
            cancelled = true;
            goto cleanup;
        }
        snprintf(error_buf, sizeof(error_buf),
                 resp.head_too_large ? "fetch failed: response headers from %s exceed 16 KB"
                                     : "fetch failed: error reading response from %s",
                 args->req.url);
        have_error = true;
        goto cleanup;
    }

    /* Fail rather than drop headers: a missing Content-Type, Location or
     * Set-Cookie would cause harder bugs downstream. */
    if (resp.oom) {
        snprintf(error_buf, sizeof(error_buf),
                 "fetch failed: out of memory collecting response headers");
        have_error = true;
        goto cleanup;
    }

    if (mik__task_cancelled(args)) {
        cancelled = true;
        goto cleanup;
    }

    /* Ownership of the headers moves into the message. */
    mik__post_headers(args->result_queue, args->id, resp.status, resp.headers,
                      resp.header_count);
    resp.headers = nullptr;
    resp.header_count = 0;
    headers_posted = true;

    /* Stream body chunks. Each chunk takes one semaphore slot. */
    while (true) {
        if (mik__task_cancelled(args)) {
            cancelled = true;
            goto cleanup;
        }
        /* Wait for an inflight slot. Periodically wake to re-check cancel. */
        if (xSemaphoreTake(args->inflight, pdMS_TO_TICKS(500)) != pdTRUE) {
            continue;
        }

        auto* buf = static_cast<uint8_t*>(malloc(MIK_HTTP_CHUNK_SIZE));
        if (!buf) {
            xSemaphoreGive(args->inflight);
            snprintf(error_buf, sizeof(error_buf), "out of memory");
            have_error = true;
            goto cleanup;
        }

        int rlen = mik__http_read_body(&conn, &resp, buf, MIK_HTTP_CHUNK_SIZE);
        if (rlen < 0) {
            xSemaphoreGive(args->inflight);
            free(buf);
            if (conn.was_cancelled) {
                cancelled = true;
                goto cleanup;
            }
            snprintf(error_buf, sizeof(error_buf), "fetch failed: error reading body from %s",
                     args->req.url);
            have_error = true;
            goto cleanup;
        }
        if (rlen == 0) {
            /* End of body. Slot still held — give it back; we don't need it. */
            xSemaphoreGive(args->inflight);
            free(buf);
            break;
        }
        mik__post_chunk(args->result_queue, args->id, buf, rlen);
        /* Slot ownership transfers to consume, which gives it back on dequeue. */
    }

cleanup:
    mik__http_close(&conn);
    free(url.host);
    free(head.data);

    if (cancelled) {
        if (!headers_posted) mik__http_free_headers(resp.headers, resp.header_count);
        mik__post_error(args->result_queue, args->id, "cancelled", true);
    } else if (have_error) {
        if (!headers_posted) mik__http_free_headers(resp.headers, resp.header_count);
        mik__post_error(args->result_queue, args->id, error_buf, false);
    } else {
        mik__post_end(args->result_queue, args->id);
    }

    mik__http_free_request(&args->req);
    /* The JS side owns the `cancelled` atomic once the terminal message is
     * posted; this task does not read it again. */
    free(args);
    vTaskDelete(nullptr);
}

/* ── JS bindings ──────────────────────────────────────────────────── */

static MIKHttpPending* mik__find_pending(MIKHttpState* state, uint32_t id) {
    for (size_t i = 0; i < state->pending_count; i++) {
        if (state->pending[i].id == id) return &state->pending[i];
    }
    return nullptr;
}

static void mik__free_queued_msg(MIKHttpQueuedMsg* m) {
    if (!m) return;
    free(m->chunk_data);
    free(m->error_message);
    free(m);
}

/* Callers must resolve headers_promise and next_promise (if active) before
 * dropping the pending. */
static void mik__pending_drop(MIKHttpState* state, size_t idx) {
    MIKHttpPending* p = &state->pending[idx];
    delete p->cancelled;
    p->cancelled = nullptr;
    MIKHttpQueuedMsg* m = p->queue_head;
    while (m) {
        MIKHttpQueuedMsg* next = m->next;
        if (m->kind == MIK_HTTP_MSG_CHUNK) xSemaphoreGive(state->inflight);
        mik__free_queued_msg(m);
        m = next;
    }
    p->queue_head = nullptr;
    p->queue_tail = nullptr;
    state->pending[idx] = state->pending[--state->pending_count];
}

static JSValue mik__headers_result_ok(JSContext* ctx, int status, MIKHttpHeader* headers,
                                      size_t header_count) {
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "status", JS_NewInt32(ctx, status));
    JSValue js_headers = JS_NewArray(ctx);
    for (size_t h = 0; h < header_count; h++) {
        JSValue pair = JS_NewArray(ctx);
        JS_SetPropertyUint32(ctx, pair, 0, JS_NewString(ctx, headers[h].key));
        JS_SetPropertyUint32(ctx, pair, 1, JS_NewString(ctx, headers[h].value));
        JS_SetPropertyUint32(ctx, js_headers, h, pair);
    }
    JS_SetPropertyStr(ctx, obj, "headers", js_headers);
    return mik__result_ok(ctx, obj);
}

static JSValue mik__chunk_msg_value(JSContext* ctx, uint8_t* data, size_t len) {
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "kind", JS_NewString(ctx, "chunk"));
    JS_SetPropertyStr(ctx, obj, "data",
                      len > 0 ? JS_NewUint8ArrayCopy(ctx, data, len)
                              : JS_NewUint8ArrayCopy(ctx, nullptr, 0));
    return obj;
}

static JSValue mik__end_msg_value(JSContext* ctx) {
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "kind", JS_NewString(ctx, "end"));
    return obj;
}

static JSValue mik__error_msg_value(JSContext* ctx, bool cancelled, const char* message) {
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "kind", JS_NewString(ctx, "error"));
    JS_SetPropertyStr(ctx, obj, "cancelled", JS_NewBool(ctx, cancelled));
    JS_SetPropertyStr(ctx, obj, "message",
                      message ? JS_NewString(ctx, message) : JS_NewString(ctx, ""));
    return obj;
}

/* Resolve a pending's next_promise with a message. Caller sets *finished=true
 * when END or ERROR was delivered so the caller can drop the pending entry. */
static void mik__resolve_next(JSContext* ctx, MIKHttpPending* p, MIKHttpMsgKind kind,
                              uint8_t* chunk_data, size_t chunk_len, bool is_cancelled,
                              const char* error_message, bool* finished) {
    JSValue v;
    *finished = false;
    if (kind == MIK_HTTP_MSG_CHUNK) {
        v = mik__chunk_msg_value(ctx, chunk_data, chunk_len);
    } else if (kind == MIK_HTTP_MSG_END) {
        v = mik__end_msg_value(ctx);
        *finished = true;
    } else {
        v = mik__error_msg_value(ctx, is_cancelled, error_message);
        *finished = true;
    }
    MIK_ResolvePromise(ctx, &p->next_promise, 1, &v);
    p->next_promise_active = false;
}

/* Returns false on OOM. Callers must free the transferred payload themselves
 * and release any associated resources (inflight semaphore for CHUNK). */
static bool mik__enqueue_msg(MIKHttpPending* p, const MIKHttpMsg& m) {
    auto* q = static_cast<MIKHttpQueuedMsg*>(calloc(1, sizeof(MIKHttpQueuedMsg)));
    if (!q) return false;
    q->kind = m.kind;
    if (m.kind == MIK_HTTP_MSG_CHUNK) {
        q->chunk_data = m.chunk_data;
        q->chunk_len = m.chunk_len;
    } else if (m.kind == MIK_HTTP_MSG_ERROR) {
        q->is_cancelled = m.is_cancelled;
        q->error_message = m.error_message;  // ownership transferred
    }
    if (p->queue_tail) {
        p->queue_tail->next = q;
        p->queue_tail = q;
    } else {
        p->queue_head = p->queue_tail = q;
    }
    return true;
}

/* ── Native requests ───────────────────────────────────────────────── */
/* Native code (the OTA client) shares this module's tasks, TLS setup, inflight
 * ceiling and chunk budget rather than standing up a second client, as on the
 * ESP32. */

uint32_t mik__http_start_native(MIKRuntime* rt, const MIKHttpNativeRequest* spec,
                                const MIKHttpNativeSink* sink) {
    if (!rt || !spec || !sink || !sink->done) return 0;
    if (mik__http_slot < 0 || !mik__http_st(rt)) return 0;
    MIKHttpState* state = mik__http_st(rt);
    if (state->pending_count >= MIK_HTTP_MAX_PENDING) return 0;

    MIKHttpRequest req = {};
    req.url = strdup(spec->url ? spec->url : "");
    if (!req.url) return 0;
    req.method = mik__method_from_string(spec->method ? spec->method : "GET");

    if (spec->body && spec->body_len > 0) {
        req.body = static_cast<uint8_t*>(malloc(spec->body_len));
        if (!req.body) {
            mik__http_free_request(&req);
            return 0;
        }
        memcpy(req.body, spec->body, spec->body_len);
        req.body_len = spec->body_len;
    }

    if (spec->header_count > 0) {
        req.headers =
            static_cast<MIKHttpHeader*>(calloc(spec->header_count, sizeof(MIKHttpHeader)));
        if (!req.headers) {
            mik__http_free_request(&req);
            return 0;
        }
        for (size_t i = 0; i < spec->header_count; i++) {
            char* key = strdup(spec->header_keys[i]);
            char* value = strdup(spec->header_values[i]);
            if (!key || !value) {
                free(key);
                free(value);
                mik__http_free_request(&req);
                return 0;
            }
            req.headers[req.header_count].key = key;
            req.headers[req.header_count].value = value;
            req.header_count++;
        }
    }

    MIKHttpPending pending = {};
    pending.id = state->next_id++;
    pending.sink = *sink;
    pending.deadline_us =
        spec->timeout_ms > 0 ? MIK_GetPlatform()->get_boot_us() +
                                   static_cast<int64_t>(spec->timeout_ms) * 1000
                             : 0;

    auto* cancelled = new (std::nothrow) std::atomic<bool>(false);
    if (!cancelled) {
        mik__http_free_request(&req);
        return 0;
    }
    pending.cancelled = cancelled;

    auto* task_args = static_cast<MIKHttpTaskArgs*>(malloc(sizeof(MIKHttpTaskArgs)));
    if (!task_args) {
        mik__http_free_request(&req);
        delete cancelled;
        return 0;
    }
    task_args->id = pending.id;
    task_args->req = req;
    task_args->result_queue = state->result_queue;
    task_args->inflight = state->inflight;
    task_args->cancelled = cancelled;

    /* Below the floor, fail as when the task cannot be created. */
    bool heap_ok = MIK_GetPlatform()->get_free_system_mem() >= kMinFreeHeap;
    if (!heap_ok || xTaskCreate(mik__http_task, "mik_http", MIK_HTTP_TASK_STACK_WORDS,
                                task_args, tskIDLE_PRIORITY + 1, nullptr) != pdPASS) {
        mik__http_free_request(&task_args->req);
        free(task_args);
        delete cancelled;
        return 0;
    }

    state->pending[state->pending_count++] = pending;
    return pending.id;
}

void mik__http_cancel_native(MIKRuntime* rt, uint32_t id) {
    if (!rt || mik__http_slot < 0 || !mik__http_st(rt)) return;
    MIKHttpPending* p = mik__find_pending(mik__http_st(rt), id);
    if (!p || !p->sink.done) return;
    if (p->cancelled) p->cancelled->store(true, std::memory_order_relaxed);
    /* Stop delivering entirely: the task still emits a terminal message, which
     * the consume loop then drops along with the pending entry. */
    p->sink.headers = nullptr;
    p->sink.data = nullptr;
    p->js_cancelled = true;
}

static JSValue mik__http_request(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    CHECK_NOT_NULL(mik__http_st(mik_rt));

    if (mik__http_st(mik_rt)->pending_count >= MIK_HTTP_MAX_PENDING) {
        return mik__result_err_tag(ctx, "TooManyPending");
    }

    const char* url = JS_ToCString(ctx, argv[0]);
    if (!url) return JS_EXCEPTION;

    MIKHttpRequest req = {};
    req.url = strdup(url);
    JS_FreeCString(ctx, url);
    if (!req.url) {
        return mik__panic_oom(ctx, "http request url");
    }
    req.method = "GET";

    if (argc > 1 && JS_IsObject(argv[1])) {
        JSValue opts = argv[1];

        JSValue method_val = JS_GetPropertyStr(ctx, opts, "method");
        if (JS_IsString(method_val)) {
            const char* method_str = JS_ToCString(ctx, method_val);
            if (method_str) {
                req.method = mik__method_from_string(method_str);
                JS_FreeCString(ctx, method_str);
            }
        }
        JS_FreeValue(ctx, method_val);

        JSValue body_val = JS_GetPropertyStr(ctx, opts, "body");
        if (!JS_IsUndefined(body_val) && !JS_IsNull(body_val)) {
            size_t body_size;
            const uint8_t* body_ptr = JS_GetUint8Array(ctx, &body_size, body_val);
            if (!body_ptr && JS_HasException(ctx)) {
                JS_FreeValue(ctx, body_val);
                mik__http_free_request(&req);
                return JS_EXCEPTION;
            }
            if (body_ptr && body_size > 0) {
                req.body = static_cast<uint8_t*>(malloc(body_size));
                if (!req.body) {
                    JS_FreeValue(ctx, body_val);
                    mik__http_free_request(&req);
                    return mik__panic_oom(ctx, "http request body");
                }
                memcpy(req.body, body_ptr, body_size);
                req.body_len = body_size;
            }
        }
        JS_FreeValue(ctx, body_val);

        JSValue headers_val = JS_GetPropertyStr(ctx, opts, "headers");
        if (JS_IsArray(headers_val)) {
            JSValue len_val = JS_GetPropertyStr(ctx, headers_val, "length");
            int64_t len = 0;
            JS_ToInt64(ctx, &len, len_val);
            JS_FreeValue(ctx, len_val);

            if (len > 0) {
                req.headers = static_cast<MIKHttpHeader*>(calloc(len, sizeof(MIKHttpHeader)));
                if (!req.headers) {
                    JS_FreeValue(ctx, headers_val);
                    mik__http_free_request(&req);
                    return mik__panic_oom(ctx, "http request headers");
                }
                req.header_count = 0;
                bool oom = false;
                bool threw = false;
                for (int64_t i = 0; i < len; i++) {
                    JSValue pair = JS_GetPropertyUint32(ctx, headers_val, i);
                    threw = JS_IsException(pair);
                    if (JS_IsArray(pair)) {
                        JSValue k = JS_GetPropertyUint32(ctx, pair, 0);
                        JSValue v = JS_GetPropertyUint32(ctx, pair, 1);
                        const char* ks = JS_ToCString(ctx, k);
                        const char* vs = JS_ToCString(ctx, v);
                        if (ks && vs) {
                            char* k_dup = strdup(ks);
                            char* v_dup = strdup(vs);
                            if (k_dup && v_dup) {
                                req.headers[req.header_count].key = k_dup;
                                req.headers[req.header_count].value = v_dup;
                                req.header_count++;
                            } else {
                                free(k_dup);
                                free(v_dup);
                                oom = true;
                            }
                        }
                        /* A NULL string leaves an exception (a Symbol, a throwing toString). */
                        threw = !ks || !vs;
                        if (ks) JS_FreeCString(ctx, ks);
                        if (vs) JS_FreeCString(ctx, vs);
                        JS_FreeValue(ctx, k);
                        JS_FreeValue(ctx, v);
                    }
                    JS_FreeValue(ctx, pair);
                    if (oom || threw) break;
                }
                if (oom || threw) {
                    JS_FreeValue(ctx, headers_val);
                    mik__http_free_request(&req);
                    return oom ? mik__panic_oom(ctx, "http request header strings") : JS_EXCEPTION;
                }
            }
        }
        JS_FreeValue(ctx, headers_val);
    }

    /* Converting the headers ran app code, which may have filled the slots. */
    if (mik__http_st(mik_rt)->pending_count >= MIK_HTTP_MAX_PENDING) {
        mik__http_free_request(&req);
        return mik__result_err_tag(ctx, "TooManyPending");
    }

    MIKHttpPending pending = {};
    pending.id = mik__http_st(mik_rt)->next_id++;
    JSValue headers_promise = MIK_InitPromise(ctx, &pending.headers_promise);
    if (JS_IsException(headers_promise)) {
        /* Nothing is registered yet: its rfuncs are unwritten on failure. */
        mik__http_free_request(&req);
        return JS_EXCEPTION;
    }

    auto* cancelled = mik_new<std::atomic<bool>>(ctx, "http cancel flag", false);
    if (!cancelled) {
        mik__http_free_request(&req);
        MIK_FreePromise(ctx, &pending.headers_promise);
        JS_FreeValue(ctx, headers_promise);
        return JS_EXCEPTION;
    }
    pending.cancelled = cancelled;

    auto* task_args = static_cast<MIKHttpTaskArgs*>(malloc(sizeof(MIKHttpTaskArgs)));
    if (!task_args) {
        mik__http_free_request(&req);
        MIK_FreePromise(ctx, &pending.headers_promise);
        JS_FreeValue(ctx, headers_promise);
        delete cancelled;
        return mik__panic_oom(ctx, "http task args");
    }
    task_args->id = pending.id;
    task_args->req = req;
    task_args->result_queue = mik__http_st(mik_rt)->result_queue;
    task_args->inflight = mik__http_st(mik_rt)->inflight;
    task_args->cancelled = cancelled;

    /* Below the floor, fail as when the task cannot be created. */
    bool heap_ok = MIK_GetPlatform()->get_free_system_mem() >= kMinFreeHeap;
    if (!heap_ok || xTaskCreate(mik__http_task, "mik_http", MIK_HTTP_TASK_STACK_WORDS,
                                task_args, tskIDLE_PRIORITY + 1, nullptr) != pdPASS) {
        mik__http_free_request(&task_args->req);
        free(task_args);
        delete cancelled;
        MIK_FreePromise(ctx, &pending.headers_promise);
        JS_FreeValue(ctx, headers_promise);
        return mik__result_err_named(ctx, "Network", "failed to create HTTP background task");
    }

    mik__http_st(mik_rt)->pending[mik__http_st(mik_rt)->pending_count++] = pending;

    JSValue obj = JS_NewObject(ctx);
    JS_DefinePropertyValueStr(ctx, obj, "ok", JS_TRUE, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, obj, "id", JS_NewUint32(ctx, pending.id), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, obj, "headers", headers_promise, JS_PROP_C_W_E);
    return obj;
}

/* nextMessage(id) → Promise resolving with the next CHUNK/END/ERROR message. */
static JSValue mik__http_next_message(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    if (!mik__http_st(mik_rt)) {
        JSValue v = mik__end_msg_value(ctx);
        return MIK_NewResolvedPromise(ctx, 1, &v);
    }

    uint32_t id;
    if (JS_ToUint32(ctx, &id, argv[0])) return JS_EXCEPTION;

    MIKHttpState* state = mik__http_st(mik_rt);
    MIKHttpPending* p = mik__find_pending(state, id);
    if (!p) {
        /* Request already finished: END lets iterators stop cleanly. */
        JSValue v = mik__end_msg_value(ctx);
        return MIK_NewResolvedPromise(ctx, 1, &v);
    }
    if (p->next_promise_active) {
        /* Concurrent nextMessage calls are unsupported. */
        return JS_ThrowTypeError(ctx, "nextMessage already pending for request %u", id);
    }

    /* Fast path: a message is already buffered. */
    if (p->queue_head) {
        MIKHttpQueuedMsg* q = p->queue_head;
        p->queue_head = q->next;
        if (!p->queue_head) p->queue_tail = nullptr;

        JSValue v;
        bool finished = false;
        if (q->kind == MIK_HTTP_MSG_CHUNK) {
            v = mik__chunk_msg_value(ctx, q->chunk_data, q->chunk_len);
            xSemaphoreGive(state->inflight);
        } else if (q->kind == MIK_HTTP_MSG_END) {
            v = mik__end_msg_value(ctx);
            finished = true;
        } else {
            v = mik__error_msg_value(ctx, q->is_cancelled, q->error_message);
            finished = true;
        }
        mik__free_queued_msg(q);
        JSValue promise = MIK_NewResolvedPromise(ctx, 1, &v);
        if (finished) {
            size_t idx = static_cast<size_t>(p - state->pending);
            mik__pending_drop(state, idx);
        }
        return promise;
    }

    /* Slow path: wait. Create a new promise stored on the pending entry. */
    JSValue promise = MIK_InitPromise(ctx, &p->next_promise);
    if (JS_IsException(promise)) {
        /* Not marked active: its rfuncs are unwritten on failure. */
        return JS_EXCEPTION;
    }
    p->next_promise_active = true;
    return promise;
}

void mik__http_consume(JSContext* ctx);

/* pendingCount() — requests JS still waits on, cancelled ones excluded (their
 * task may still be finishing a blocking call such as DNS). Drains the queue
 * first so a request whose task already ended does not count. */
static JSValue mik__http_pending_count(JSContext* ctx, JSValue this_val, int argc,
                                       JSValue* argv) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    if (!mik__http_st(mik_rt)) return JS_NewUint32(ctx, 0);
    mik__http_consume(ctx);
    MIKHttpState* state = mik__http_st(mik_rt);
    uint32_t live = 0;
    for (size_t i = 0; i < state->pending_count; i++) {
        if (!state->pending[i].js_cancelled) live++;
    }
    return JS_NewUint32(ctx, live);
}

/* cancel(id) — signal a pending request to abort */
static JSValue mik__http_cancel(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    if (!mik__http_st(mik_rt)) return JS_UNDEFINED;

    uint32_t id;
    if (JS_ToUint32(ctx, &id, argv[0])) return JS_EXCEPTION;

    MIKHttpState* state = mik__http_st(mik_rt);
    for (size_t i = 0; i < state->pending_count; i++) {
        if (state->pending[i].id == id) {
            if (state->pending[i].cancelled) {
                state->pending[i].cancelled->store(true, std::memory_order_relaxed);
            }
            state->pending[i].js_cancelled = true;
            return JS_UNDEFINED;
        }
    }
    return JS_UNDEFINED;
}

/* ── Module init ───────────────────────────────────────────────────── */

void mik__http_destroy(JSContext* ctx);

/* Returns false after mik__panic_oom; the module load then fails. */
static bool mik__http_ensure_initialized(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    if (mik__http_st(mik_rt)) return true;

    auto* state = mik_new<MIKHttpState>(ctx, "http state");
    if (!state) return false;
    /* Queue depth: enough for HEADERS + CHUNKs + END across all requests. */
    state->result_queue =
        xQueueCreate(MIK_HTTP_MAX_PENDING * 2 + MIK_HTTP_MAX_CHUNKS_INFLIGHT, sizeof(MIKHttpMsg));
    state->inflight =
        xSemaphoreCreateCounting(MIK_HTTP_MAX_CHUNKS_INFLIGHT, MIK_HTTP_MAX_CHUNKS_INFLIGHT);
    if (!state->result_queue || !state->inflight) {
        mik__panic_oom(ctx, "http queue and semaphore");
        return false;
    }
    mik__http_st(mik_rt) = state;
    return true;
}

/* Bring the transport up for a native consumer that never imports the JS
 * module; without it a firmware whose only HTTP user is native would have no
 * state and no loop consumer. Idempotent, and safe either side of a JS import:
 * the loop consumer registration de-duplicates. */
bool mik__http_ensure_native(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    if (!mik_rt) return true;
    if (mik__http_slot < 0) mik__http_slot = MIK_ReserveModuleSlot();
    if (!mik__http_ensure_initialized(ctx)) return false;
    MIK_RegisterLoopConsumer(mik_rt, mik__http_consume, mik__http_destroy);
    return true;
}

static int mik__http_module_init(JSContext* ctx, JSModuleDef* m) {
    if (!mik__http_ensure_initialized(ctx)) return -1;
    JS_SetModuleExport(ctx, m, "request",
                       JS_NewCFunction(ctx, mik__http_request, "request", 2));
    JS_SetModuleExport(ctx, m, "nextMessage",
                       JS_NewCFunction(ctx, mik__http_next_message, "nextMessage", 1));
    JS_SetModuleExport(ctx, m, "cancel", JS_NewCFunction(ctx, mik__http_cancel, "cancel", 1));
    JS_SetModuleExport(ctx, m, "pendingCount",
                       JS_NewCFunction(ctx, mik__http_pending_count, "pendingCount", 0));
    return 0;
}

static JSModuleDef* mik__http_init(JSContext* ctx) {
    if (mik__http_slot < 0) mik__http_slot = MIK_ReserveModuleSlot();

    JSModuleDef* m = JS_NewCModule(ctx, "native:mikro/http", mik__http_module_init);
    if (!m) return nullptr;
    JS_AddModuleExport(ctx, m, "request");
    JS_AddModuleExport(ctx, m, "nextMessage");
    JS_AddModuleExport(ctx, m, "cancel");
    JS_AddModuleExport(ctx, m, "pendingCount");
    return m;
}

/* ── Event loop consumption ────────────────────────────────────────── */

void mik__http_consume(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    if (!mik__http_st(mik_rt)) return;

    MIKHttpState* state = mik__http_st(mik_rt);

    /* Time out native requests before draining, so a request whose deadline
     * passed reports it even when the transport has gone quiet. The socket
     * timeout bounds one read; this bounds the request. */
    int64_t now_us = MIK_GetPlatform()->get_boot_us();
    for (size_t i = 0; i < state->pending_count; i++) {
        MIKHttpPending* p = &state->pending[i];
        if (!p->sink.done || p->deadline_us == 0 || now_us < p->deadline_us) continue;
        MIKHttpNativeSink sink = p->sink;
        /* Stop delivering and let the task's terminal message drop the entry;
         * the sink hears about it once, here. `done` stays set: it marks the
         * entry native, and js_cancelled suppresses the second call. */
        p->sink.headers = nullptr;
        p->sink.data = nullptr;
        p->js_cancelled = true;
        p->deadline_us = 0;
        if (p->cancelled) p->cancelled->store(true, std::memory_order_relaxed);
        sink.done(sink.user_data, 0, "timeout");
    }

    MIKHttpMsg msg;
    while (xQueueReceive(state->result_queue, &msg, 0) == pdTRUE) {
        MIKHttpPending* p = mik__find_pending(state, msg.id);
        if (!p) {
            /* Pending gone — free payloads and drop. */
            if (msg.kind == MIK_HTTP_MSG_CHUNK) {
                xSemaphoreGive(state->inflight);
                free(msg.chunk_data);
            } else if (msg.kind == MIK_HTTP_MSG_ERROR) {
                free(msg.error_message);
            } else if (msg.kind == MIK_HTTP_MSG_HEADERS) {
                mik__http_free_headers(msg.headers, msg.header_count);
            }
            continue;
        }

        if (p->sink.done) {
            /* Native consumer: hand the message over and free the payload here,
             * since nothing is queued for a later JS read. */
            size_t idx = static_cast<size_t>(p - state->pending);
            if (msg.kind == MIK_HTTP_MSG_HEADERS) {
                if (p->sink.headers) p->sink.headers(p->sink.user_data, msg.status);
                mik__http_free_headers(msg.headers, msg.header_count);
            } else if (msg.kind == MIK_HTTP_MSG_CHUNK) {
                if (p->sink.data) p->sink.data(p->sink.user_data, msg.chunk_data, msg.chunk_len);
                xSemaphoreGive(state->inflight);
                free(msg.chunk_data);
            } else {
                const char* error = msg.kind == MIK_HTTP_MSG_ERROR
                                        ? (msg.error_message ? msg.error_message : "HTTP error")
                                        : nullptr;
                /* A cancelled request never calls back, whatever the task ended
                 * up reporting. The consumer cancels on its way out, so calling
                 * `done` here would reach a destroyed object. */
                if (!p->js_cancelled) {
                    MIKHttpNativeSink sink = p->sink;
                    /* Drop first: the callback may start the next request, and
                     * that would reuse this slot. */
                    mik__pending_drop(state, idx);
                    sink.done(sink.user_data, msg.status, error);
                } else {
                    mik__pending_drop(state, idx);
                }
                if (msg.kind == MIK_HTTP_MSG_ERROR) free(msg.error_message);
            }
            continue;
        }

        if (msg.kind == MIK_HTTP_MSG_HEADERS) {
            JSValue v =
                mik__headers_result_ok(ctx, msg.status, msg.headers, msg.header_count);
            mik__http_free_headers(msg.headers, msg.header_count);
            MIK_ResolvePromise(ctx, &p->headers_promise, 1, &v);
            p->headers_resolved = true;
            continue;
        }

        /* ERROR before HEADERS: deliver the failure via headers_promise so
         * callers awaiting `start.headers` don't hang. The pending entry is
         * then dropped; any queued messages for it are freed. */
        if (msg.kind == MIK_HTTP_MSG_ERROR && !p->headers_resolved) {
            const char* name = msg.is_cancelled ? "Aborted" : "Network";
            /* A waiting nextMessage gets the same error, so it does not hang. */
            if (p->next_promise_active) {
                JSValue em = mik__error_msg_value(ctx, msg.is_cancelled, msg.error_message);
                MIK_ResolvePromise(ctx, &p->next_promise, 1, &em);
                p->next_promise_active = false;
            }
            JSValue v = mik__result_err_named(ctx, name, "%s",
                                              msg.error_message ? msg.error_message : "HTTP error");
            free(msg.error_message);
            MIK_ResolvePromise(ctx, &p->headers_promise, 1, &v);
            p->headers_resolved = true;
            size_t idx = static_cast<size_t>(p - state->pending);
            mik__pending_drop(state, idx);
            continue;
        }

        /* CHUNK / END / ERROR: deliver or enqueue. */
        if (p->next_promise_active) {
            size_t idx = static_cast<size_t>(p - state->pending);
            bool finished = false;
            mik__resolve_next(ctx, p, msg.kind, msg.chunk_data, msg.chunk_len, msg.is_cancelled,
                              msg.error_message, &finished);
            if (msg.kind == MIK_HTTP_MSG_CHUNK) {
                xSemaphoreGive(state->inflight);
                free(msg.chunk_data);
            } else if (msg.kind == MIK_HTTP_MSG_ERROR) {
                free(msg.error_message);
            }
            if (finished) mik__pending_drop(state, idx);
        } else if ((msg.kind == MIK_HTTP_MSG_END || msg.kind == MIK_HTTP_MSG_ERROR) &&
                   p->js_cancelled) {
            /* Terminal message for a cancelled request with no JS consumer. */
            if (msg.kind == MIK_HTTP_MSG_ERROR) free(msg.error_message);
            size_t idx = static_cast<size_t>(p - state->pending);
            mik__pending_drop(state, idx);
        } else {
            if (!mik__enqueue_msg(p, msg)) {
                /* Free what the delivery path would; destroy drains the rest. */
                if (msg.kind == MIK_HTTP_MSG_CHUNK) {
                    xSemaphoreGive(state->inflight);
                    free(msg.chunk_data);
                } else if (msg.kind == MIK_HTTP_MSG_ERROR) {
                    free(msg.error_message);
                }
                if (msg.kind == MIK_HTTP_MSG_END || msg.kind == MIK_HTTP_MSG_ERROR) {
                    delete p->cancelled;
                    p->cancelled = nullptr;
                }
                mik__panic_oom(ctx, "http delivery queue entry");
                return;
            }
            /* After a terminal message the task never reads the atomic again. */
            if (msg.kind == MIK_HTTP_MSG_END || msg.kind == MIK_HTTP_MSG_ERROR) {
                delete p->cancelled;
                p->cancelled = nullptr;
            }
        }
    }
}

void mik__http_destroy(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    if (!mik__http_st(mik_rt)) return;

    MIKHttpState* state = mik__http_st(mik_rt);

    /* Signal all pending requests to cancel so background tasks clean up. */
    size_t remaining = 0;
    for (size_t i = 0; i < state->pending_count; i++) {
        if (state->pending[i].cancelled) {
            state->pending[i].cancelled->store(true, std::memory_order_relaxed);
            state->pending[i].js_cancelled = true;
            remaining++;
        }
    }

    /* Drain until every pending task has emitted its END/ERROR message. */
    while (remaining > 0) {
        MIKHttpMsg msg;
        if (xQueueReceive(state->result_queue, &msg, pdMS_TO_TICKS(1000)) != pdTRUE) continue;
        if (msg.kind == MIK_HTTP_MSG_CHUNK) {
            xSemaphoreGive(state->inflight);
            free(msg.chunk_data);
        } else if (msg.kind == MIK_HTTP_MSG_ERROR) {
            free(msg.error_message);
            remaining--;
        } else if (msg.kind == MIK_HTTP_MSG_END) {
            remaining--;
        } else if (msg.kind == MIK_HTTP_MSG_HEADERS) {
            mik__http_free_headers(msg.headers, msg.header_count);
        }
    }

    /* Free promises that were never resolved; MIK_ResolvePromise frees the
     * settled ones. */
    for (size_t i = 0; i < state->pending_count; i++) {
        MIKHttpPending* p = &state->pending[i];
        delete p->cancelled;
        p->cancelled = nullptr;
        MIKHttpQueuedMsg* m = p->queue_head;
        while (m) {
            MIKHttpQueuedMsg* next = m->next;
            mik__free_queued_msg(m);
            m = next;
        }
        if (p->sink.done) continue; /* native pending: no promises to free */
        if (!p->headers_resolved) MIK_FreePromise(ctx, &p->headers_promise);
        if (p->next_promise_active) MIK_FreePromise(ctx, &p->next_promise);
    }

    vQueueDelete(state->result_queue);
    vSemaphoreDelete(state->inflight);
    delete state;
    mik__http_st(mik_rt) = nullptr;
}

MIK_REGISTER_MODULE(http, "native:mikro/http", mik__http_init, mik__http_consume, mik__http_destroy)
