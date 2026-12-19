/* A small HTTP/1.1 server on lwIP sockets, with the part of ESP-IDF's
 * esp_http_server API that native:mikro/http_server uses, so the RP2 module
 * stays a close diff of the ESP one. One task serves every connection, one
 * request at a time, with the limits and timeouts of HTTPD_DEFAULT_CONFIG(). */
#pragma once

#include <cstddef>
#include <cstdint>

enum httpd_method_t {
    HTTP_DELETE,
    HTTP_GET,
    HTTP_HEAD,
    HTTP_POST,
    HTTP_PUT,
    HTTP_OPTIONS,
    HTTP_PATCH,
};

enum httpd_err_code_t {
    HTTPD_400_BAD_REQUEST,
    HTTPD_404_NOT_FOUND,
    HTTPD_405_METHOD_NOT_ALLOWED,
    HTTPD_408_REQ_TIMEOUT,
    HTTPD_411_LENGTH_REQUIRED,
    HTTPD_414_URI_TOO_LONG,
    HTTPD_431_REQ_HDR_FIELDS_TOO_LARGE,
    HTTPD_500_INTERNAL_SERVER_ERROR,
    HTTPD_505_VERSION_NOT_SUPPORTED,
};

/* httpd_req_recv() results besides a byte count. */
#define HTTPD_SOCK_ERR_FAIL -1
#define HTTPD_SOCK_ERR_TIMEOUT -3

typedef struct httpd_data* httpd_handle_t;

struct httpd_req_t {
    httpd_handle_t handle;
    int method;       /* httpd_method_t */
    const char* uri;  /* path plus query string */
    size_t content_len;
    void* user_ctx;
};

typedef void (*httpd_handler_t)(httpd_req_t* req);

struct httpd_config_t {
    uint16_t server_port;
    httpd_handler_t handler; /* every request, whatever the method and URI */
    void* user_ctx;
};

/* Binds the port and starts the server task. Returns 0 or an errno value. */
int httpd_start(httpd_handle_t* handle, const httpd_config_t* config);

/* Closes every connection and the port, and waits for the task to end. */
void httpd_stop(httpd_handle_t handle);

/* Reads up to buf_len body bytes: a count, 0 at the end of the body, or
 * HTTPD_SOCK_ERR_TIMEOUT / HTTPD_SOCK_ERR_FAIL. */
int httpd_req_recv(httpd_req_t* r, char* buf, size_t buf_len);

/* Request headers, by case-insensitive name, until the response starts. */
size_t httpd_req_get_hdr_value_len(httpd_req_t* r, const char* field);
int httpd_req_get_hdr_value_str(httpd_req_t* r, const char* field, char* val, size_t val_size);

/* Status ("200 OK") and headers are kept by pointer until the first send. */
void httpd_resp_set_status(httpd_req_t* r, const char* status);
void httpd_resp_set_hdr(httpd_req_t* r, const char* field, const char* value);

/* Each returns 0, or -1 once the connection has failed. */
int httpd_resp_send(httpd_req_t* r, const char* buf, size_t buf_len);
int httpd_resp_send_chunk(httpd_req_t* r, const char* buf, size_t buf_len); /* 0 ends */
void httpd_resp_send_err(httpd_req_t* r, httpd_err_code_t error, const char* usr_msg);
