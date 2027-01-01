#ifndef ORBIT_TEST_SHIM_CURL_H
#define ORBIT_TEST_SHIM_CURL_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef int64_t curl_off_t;
typedef int curl_socket_t;
typedef enum { CURLSOCKTYPE_IPCXN = 0 } curlsocktype;
struct curl_sockaddr {
    int family;
    int socktype;
    int protocol;
    unsigned int addrlen;
};

typedef enum {
    CURLE_OK = 0,
    CURLE_UNSUPPORTED_PROTOCOL = 1,
    CURLE_FAILED_INIT = 2,
    CURLE_COULDNT_RESOLVE_HOST = 6,
    CURLE_COULDNT_CONNECT = 7,
    CURLE_PARTIAL_FILE = 18,
    CURLE_WRITE_ERROR = 23,
    CURLE_OUT_OF_MEMORY = 27,
    CURLE_OPERATION_TIMEDOUT = 28,
    CURLE_RANGE_ERROR = 33,
    CURLE_SSL_CONNECT_ERROR = 35,
    CURLE_ABORTED_BY_CALLBACK = 42,
    CURLE_GOT_NOTHING = 52,
    CURLE_SEND_ERROR = 55,
    CURLE_RECV_ERROR = 56,
} CURLcode;

struct curl_blob {
    void *data;
    size_t len;
    unsigned int flags;
};

#define CURL_BLOB_NOCOPY 0u
#define CURL_BLOB_COPY 1u
#define CURL_PREREQFUNC_OK 0
#define CURL_PREREQFUNC_ABORT 1
#define CURL_GLOBAL_DEFAULT 0L
#define CURL_READFUNC_ABORT 0x10000000u
#define CURL_SOCKET_BAD (-1)
#define CURLPROXY_SOCKS5 5L
#define CURL_HTTP_VERSION_1_1 2L
#define CURL_IPRESOLVE_V4 1L

struct curl_slist {
    char *data;
    struct curl_slist *next;
};

typedef size_t (*curl_write_callback)(char *ptr, size_t size, size_t nmemb, void *userdata);
typedef int (*curl_xferinfo_callback)(void *clientp, curl_off_t dltotal, curl_off_t dlnow,
                                      curl_off_t ultotal, curl_off_t ulnow);

typedef enum {
    CURLOPT_URL = 10002,
    CURLOPT_POSTFIELDS = 10015,
    CURLOPT_WRITEDATA = 10001,
    CURLOPT_WRITEFUNCTION = 20011,
    CURLOPT_HEADERDATA = 10029,
    CURLOPT_HEADERFUNCTION = 20079,
    CURLOPT_HTTPHEADER = 10023,
    CURLOPT_USERAGENT = 10018,
    CURLOPT_RANGE = 10007,
    CURLOPT_CAINFO_BLOB = 10309,
    CURLOPT_PROTOCOLS_STR = 10318,
    CURLOPT_REDIR_PROTOCOLS_STR = 10319,
    CURLOPT_COOKIE = 10022,
    CURLOPT_REFERER = 10016,
    CURLOPT_SSL_VERIFYPEER = 64,
    CURLOPT_SSL_VERIFYHOST = 81,
    CURLOPT_FOLLOWLOCATION = 52,
    CURLOPT_MAXREDIRS = 68,
    CURLOPT_CONNECTTIMEOUT = 78,
    CURLOPT_TIMEOUT = 13,
    CURLOPT_TIMEOUT_MS = 155,
    CURLOPT_NOSIGNAL = 99,
    CURLOPT_NOBODY = 44,
    CURLOPT_NOPROGRESS = 43,
    CURLOPT_XFERINFOFUNCTION = 20219,
    CURLOPT_XFERINFODATA = 10057,
    CURLOPT_OPENSOCKETFUNCTION = 20163,
    CURLOPT_OPENSOCKETDATA = 10164,
    CURLOPT_TCP_KEEPALIVE = 213,
    CURLOPT_TCP_KEEPIDLE = 214,
    CURLOPT_TCP_KEEPINTVL = 215,
    CURLOPT_BUFFERSIZE = 98,
    CURLOPT_LOW_SPEED_LIMIT = 19,
    CURLOPT_LOW_SPEED_TIME = 20,
    CURLOPT_HTTP_VERSION = 84,
    CURLOPT_IPRESOLVE = 113,
    CURLOPT_ACCEPT_ENCODING = 10102,
    CURLOPT_FAILONERROR = 45,
    CURLOPT_PROXY = 10004,
    CURLOPT_PREREQFUNCTION = 20312,
    CURLOPT_PREREQDATA = 10313,
    CURLOPT_MAXFILESIZE_LARGE = 30117,
} CURLoption;

typedef enum {
    CURLINFO_RESPONSE_CODE = 0x200002,
    CURLINFO_EFFECTIVE_URL = 0x100001,
    CURLINFO_CONTENT_LENGTH_DOWNLOAD_T = 0x60000f,
    CURLINFO_SPEED_DOWNLOAD_T = 0x600009,
} CURLINFO;

typedef struct TestCurl {
    char url[2048];
    const char *postfields;
    char range[128];
    long nobody;
    long status;
    curl_write_callback write_cb;
    void *write_data;
    curl_write_callback header_cb;
    void *header_data;
    curl_xferinfo_callback progress_cb;
    void *progress_data;
} CURL;

typedef CURLcode (*TestCurlHandler)(CURL *c);
static TestCurlHandler g_test_curl_handler = NULL;

static inline void test_curl_set_handler(TestCurlHandler fn) { g_test_curl_handler = fn; }

static inline CURL *curl_easy_init(void) { return calloc(1, sizeof(CURL)); }
static inline void curl_easy_cleanup(CURL *c) { free(c); }
static inline void curl_easy_reset(CURL *c) {
    if (c) memset(c, 0, sizeof *c);
}

static inline struct curl_slist *curl_slist_append(struct curl_slist *list, const char *s) {
    struct curl_slist *node = calloc(1, sizeof *node);
    if (!node) return list;
    size_t n = strlen(s) + 1;
    node->data = malloc(n);
    if (!node->data) { free(node); return list; }
    memcpy(node->data, s, n);
    if (!list) return node;
    struct curl_slist *cur = list;
    while (cur->next) cur = cur->next;
    cur->next = node;
    return list;
}

static inline void curl_slist_free_all(struct curl_slist *list) {
    while (list) {
        struct curl_slist *next = list->next;
        free(list->data);
        free(list);
        list = next;
    }
}

static inline CURLcode curl_easy_setopt(CURL *c, CURLoption opt, ...) {
    if (!c) return CURLE_FAILED_INIT;
    va_list ap;
    va_start(ap, opt);
    switch (opt) {
        case CURLOPT_POSTFIELDS:
            c->postfields = va_arg(ap, const char *);
            break;
        case CURLOPT_URL: {
            const char *u = va_arg(ap, const char *);
            snprintf(c->url, sizeof c->url, "%s", u ? u : "");
            break;
        }
        case CURLOPT_RANGE: {
            const char *r = va_arg(ap, const char *);
            snprintf(c->range, sizeof c->range, "%s", r ? r : "");
            break;
        }
        case CURLOPT_NOBODY:
            c->nobody = va_arg(ap, long);
            break;
        case CURLOPT_WRITEFUNCTION:
            c->write_cb = va_arg(ap, curl_write_callback);
            break;
        case CURLOPT_WRITEDATA:
            c->write_data = va_arg(ap, void *);
            break;
        case CURLOPT_HEADERFUNCTION:
            c->header_cb = va_arg(ap, curl_write_callback);
            break;
        case CURLOPT_HEADERDATA:
            c->header_data = va_arg(ap, void *);
            break;
        case CURLOPT_XFERINFOFUNCTION:
            c->progress_cb = va_arg(ap, curl_xferinfo_callback);
            break;
        case CURLOPT_XFERINFODATA:
            c->progress_data = va_arg(ap, void *);
            break;
        default:
            (void)va_arg(ap, void *);
            break;
    }
    va_end(ap);
    return CURLE_OK;
}

static inline CURLcode curl_easy_perform(CURL *c) {
    if (!c) return CURLE_FAILED_INIT;
    if (!g_test_curl_handler) {
        c->status = 500;
        return CURLE_COULDNT_CONNECT;
    }
    return g_test_curl_handler(c);
}

static inline CURLcode curl_easy_getinfo(CURL *c, CURLINFO info, ...) {
    if (!c) return CURLE_FAILED_INIT;
    va_list ap;
    va_start(ap, info);
    if (info == CURLINFO_RESPONSE_CODE) {
        long *out = va_arg(ap, long *);
        if (out) *out = c->status;
    } else if (info == CURLINFO_EFFECTIVE_URL) {
        const char **out = va_arg(ap, const char **);
        if (out) *out = c->url;
    } else if (info == CURLINFO_CONTENT_LENGTH_DOWNLOAD_T || info == CURLINFO_SPEED_DOWNLOAD_T) {
        curl_off_t *out = va_arg(ap, curl_off_t *);
        if (out) *out = 0;
    }
    va_end(ap);
    return CURLE_OK;
}

static inline const char *curl_easy_strerror(CURLcode code) {
    switch (code) {
        case CURLE_OK: return "No error";
        case CURLE_COULDNT_CONNECT: return "Couldn't connect to server";
        case CURLE_OPERATION_TIMEDOUT: return "Timeout was reached";
        case CURLE_WRITE_ERROR: return "Failed writing received data";
        case CURLE_ABORTED_BY_CALLBACK: return "Operation aborted by callback";
        default: return "Transfer error";
    }
}

/* Mock multi API stubs for unused code paths in transfer.c */
typedef struct TestCurlM { int dummy; } CURLM;
typedef enum { CURLM_OK = 0 } CURLMcode;
typedef enum { CURLMSG_NONE = 0, CURLMSG_DONE = 1 } CURLMSG;
typedef struct {
    CURLMSG msg;
    CURL *easy_handle;
    union { void *whatever; CURLcode result; } data;
} CURLMsg;
typedef enum {
    CURLMOPT_PIPELINING = 3,
    CURLMOPT_MAX_HOST_CONNECTIONS = 7,
    CURLMOPT_MAX_TOTAL_CONNECTIONS = 13,
} CURLMoption;
static inline CURLM *curl_multi_init(void) { return calloc(1, sizeof(CURLM)); }
static inline CURLMcode curl_multi_cleanup(CURLM *m) { free(m); return CURLM_OK; }
static inline CURLMcode curl_multi_add_handle(CURLM *m, CURL *e) { (void)m; (void)e; return CURLM_OK; }
static inline CURLMcode curl_multi_remove_handle(CURLM *m, CURL *e) { (void)m; (void)e; return CURLM_OK; }
static inline CURLMcode curl_multi_perform(CURLM *m, int *running) { (void)m; if (running) *running = 0; return CURLM_OK; }
static inline CURLMcode curl_multi_poll(CURLM *m, void *ufds, unsigned n, int ms, int *numfds) {
    (void)m; (void)ufds; (void)n; (void)ms; if (numfds) *numfds = 0; return CURLM_OK;
}
static inline CURLMsg *curl_multi_info_read(CURLM *m, int *msgs) { (void)m; if (msgs) *msgs = 0; return NULL; }
static inline CURLMcode curl_multi_setopt(CURLM *m, CURLMoption o, ...) { (void)m; (void)o; return CURLM_OK; }
static inline CURLcode curl_global_init(long flags) { (void)flags; return CURLE_OK; }

typedef enum {
    CURLUPART_URL = 0,
    CURLUPART_SCHEME = 1,
    CURLUPART_USER = 2,
    CURLUPART_PASSWORD = 3,
    CURLUPART_HOST = 5,
    CURLUPART_PORT = 6,
    CURLUPART_PATH = 7,
    CURLUPART_QUERY = 8,
    CURLUPART_FRAGMENT = 9,
} CURLUPart;

typedef enum { CURLUE_OK = 0, CURLUE_BAD_HANDLE = 1, CURLUE_NO_PART = 2 } CURLUcode;

typedef struct {
    char scheme[16];
    char host[256];
    char port[16];
    char path[1024];
} CURLU;

static inline CURLU *curl_url(void) { return calloc(1, sizeof(CURLU)); }
static inline void curl_url_cleanup(CURLU *u) { free(u); }
static inline void curl_free(void *p) { free(p); }
static inline char *curl_easy_escape(CURL *c, const char *s, int length) {
    (void)c;
    size_t n = length > 0 ? (size_t)length : strlen(s);
    char *out = malloc(3 * n + 1);
    if (!out) return NULL;
    size_t pos = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (strchr("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.~", ch))
            out[pos++] = (char)ch;
        else {
            snprintf(out + pos, 4, "%%%02X", (unsigned)ch);
            pos += 3;
        }
    }
    out[pos] = 0;
    return out;
}
static inline char *curl_easy_unescape(CURL *c, const char *s, int inlen, int *outlen) {
    (void)c;
    size_t n = inlen > 0 ? (size_t)inlen : strlen(s);
    char *copy = malloc(n + 1);
    if (!copy) return NULL;
    memcpy(copy, s, n);
    copy[n] = 0;
    if (outlen) *outlen = (int)n;
    return copy;
}
static inline time_t curl_getdate(const char *p, const time_t *unused) {
    (void)unused;
    return (p && *p) ? (time_t)1700000000 : (time_t)-1;
}

static inline CURLUcode curl_url_set(CURLU *u, CURLUPart part, const char *val, unsigned flags) {
    (void)flags;
    if (!u || part != CURLUPART_URL || !val) return CURLUE_BAD_HANDLE;
    const char *sep = strstr(val, "://");
    if (!sep) return CURLUE_BAD_HANDLE;
    size_t slen = (size_t)(sep - val);
    if (slen >= sizeof u->scheme) return CURLUE_BAD_HANDLE;
    memcpy(u->scheme, val, slen);
    u->scheme[slen] = 0;
    const char *host = sep + 3;
    const char *slash = strchr(host, '/');
    const char *colon = strchr(host, ':');
    const char *host_end = slash ? slash : host + strlen(host);
    if (colon && colon < host_end) {
        size_t hlen = (size_t)(colon - host);
        if (hlen >= sizeof u->host) return CURLUE_BAD_HANDLE;
        memcpy(u->host, host, hlen);
        u->host[hlen] = 0;
        size_t plen = (size_t)(host_end - (colon + 1));
        if (plen >= sizeof u->port) return CURLUE_BAD_HANDLE;
        memcpy(u->port, colon + 1, plen);
        u->port[plen] = 0;
    } else {
        size_t hlen = (size_t)(host_end - host);
        if (hlen >= sizeof u->host) return CURLUE_BAD_HANDLE;
        memcpy(u->host, host, hlen);
        u->host[hlen] = 0;
        u->port[0] = 0;
    }
    snprintf(u->path, sizeof u->path, "%s", slash ? slash : "/");
    return CURLUE_OK;
}

static inline CURLUcode curl_url_get(CURLU *u, CURLUPart part, char **out, unsigned flags) {
    (void)flags;
    if (!u || !out) return CURLUE_BAD_HANDLE;
    const char *src = NULL;
    if (part == CURLUPART_SCHEME && u->scheme[0]) src = u->scheme;
    else if (part == CURLUPART_HOST && u->host[0]) src = u->host;
    else if (part == CURLUPART_PORT && u->port[0]) src = u->port;
    else if (part == CURLUPART_PATH && u->path[0]) src = u->path;
    if (!src) { *out = NULL; return CURLUE_NO_PART; }
    size_t n = strlen(src) + 1;
    *out = malloc(n);
    if (!*out) return CURLUE_BAD_HANDLE;
    memcpy(*out, src, n);
    return CURLUE_OK;
}

#endif
