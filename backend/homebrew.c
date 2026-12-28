/* Community PS5 homebrew catalogue from prosperostore.net/api/v1
 * (darkxex/ps5-homebrew-catalog). The list is fetched asynchronously on a
 * dedicated worker thread and cached on disk so the Homebrew tab opens
 * immediately without blocking the single-threaded HTTP daemon. Every download
 * is verified against a pinned GitHub release URL and SHA-256 checksum. */
#include "homebrew.h"
#include "ca.h"
#include "provider_network.h"
#include <ctype.h>
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define HOMEBREW_API_BASE "https://prosperostore.net/api/v1"
#define HOMEBREW_INDEX_LIMIT (4u * 1024u * 1024u)
#define HOMEBREW_DETAIL_LIMIT (512u * 1024u)
#define HOMEBREW_REFRESH_TTL (30 * 60)
#define HOMEBREW_DETAIL_TTL (30 * 60)
#define HOMEBREW_REFRESH_COOLDOWN 15
#define HOMEBREW_DETAIL_RETRY 15
#define HOMEBREW_DETAIL_FORCE_COOLDOWN 15
#define HOMEBREW_DETAIL_CACHE 32
#define HOMEBREW_CACHE_FILE "homebrew-index.json"
#define HOMEBREW_CACHE_TMP "homebrew-index.tmp"

typedef struct {
    char id[64];
    char title_id[16];
    char name[128];
    char version[64];
    char format[12];
    char artifact_url[2048];
    char sha256[65];
    int64_t size;
    cJSON *json; /* Sanitized detail JSON served to the UI. */
    time_t fetched_at;
    time_t failed_at;
    time_t used_at;
    char error[256];
    bool loading;
    bool ready;
} DetailSlot;

static struct {
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    pthread_t thread;
    bool started, stop;
    bool index_pending, index_busy, cached;
    time_t checked_at, updated_at, check_after;
    char error[256];
    cJSON *apps; /* Sanitized array of available homebrew apps. */
    DetailSlot details[HOMEBREW_DETAIL_CACHE];
} hb = {.mutex = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER};

typedef struct {
    char *data;
    size_t size, limit;
} Buffer;

static bool valid_app_id(const char *s) {
    if (!s || !*s) return false;
    size_t n = strlen(s);
    if (n > 63) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!isalnum(c) && c != '_' && c != '-') return false;
    }
    return true;
}

static bool valid_title_id(const char *s) {
    if (!s || strlen(s) != 9) return false;
    for (int i = 0; i < 4; i++)
        if (s[i] < 'A' || s[i] > 'Z') return false;
    for (int i = 4; i < 9; i++)
        if (!isdigit((unsigned char)s[i])) return false;
    return true;
}

static bool valid_sha256(const char *s) {
    if (!s || strlen(s) != 64) return false;
    for (size_t i = 0; i < 64; i++)
        if (!isxdigit((unsigned char)s[i])) return false;
    return true;
}

static void lower_copy(char *out, size_t cap, const char *s) {
    size_t i = 0;
    for (; s && s[i] && i + 1 < cap; i++)
        out[i] = (char)tolower((unsigned char)s[i]);
    if (cap) out[i] = 0;
}

static bool valid_https_url(const char *s, size_t max_len) {
    if (!s || strncmp(s, "https://", 8)) return false;
    size_t n = strlen(s);
    if (n <= 8 || n >= max_len) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c <= 32 || c >= 127 || c == '\\' || c == '#') return false;
    }
    const char *host = s + 8;
    const char *slash = strchr(host, '/');
    return slash && slash > host;
}

static bool valid_github_artifact(const char *s) {
    if (!valid_https_url(s, sizeof ((Release *)0)->url)) return false;
    static const char prefix[] = "https://github.com/";
    if (strncmp(s, prefix, sizeof prefix - 1)) return false;
    const char *owner = s + sizeof prefix - 1;
    const char *s1 = strchr(owner, '/');
    if (!s1 || s1 == owner) return false;
    const char *repo = s1 + 1;
    const char *s2 = strchr(repo, '/');
    if (!s2 || s2 == repo) return false;
    static const char mid[] = "/releases/download/";
    if (strncmp(s2, mid, sizeof mid - 1)) return false;
    const char *tag = s2 + sizeof mid - 1;
    const char *s3 = strchr(tag, '/');
    return s3 && s3 > tag && s3[1] != 0;
}

static bool installable_format(const char *raw, char out[12]) {
    if (!raw || !*raw) return false;
    char lower[16];
    lower_copy(lower, sizeof lower, raw);
    if (!strcmp(lower, "zip") || !strcmp(lower, "ffpfsc") ||
        !strcmp(lower, "exfat") || !strcmp(lower, "pkg")) {
        copy_text(out, 12, lower);
        return true;
    }
    return false;
}

static bool ends_with_nocase(const char *s, const char *suffix) {
    size_t a = strlen(s), b = strlen(suffix);
    return a > b && !strcasecmp(s + a - b, suffix);
}

static size_t utf8_trim_incomplete(const char *out, size_t len) {
    if (!len)
        return 0;
    size_t tail = len;
    while (tail && ((unsigned char)out[tail - 1] & 0xc0) == 0x80)
        tail--;
    if (!tail)
        return 0;
    unsigned char lead = (unsigned char)out[tail - 1];
    if (lead < 0xc0)
        return len;
    size_t need = (lead & 0xe0) == 0xc0 ? 2 : (lead & 0xf0) == 0xe0 ? 3 : 4;
    return len - (tail - 1) < need ? tail - 1 : len;
}

static void clean_text_copy(char *out, size_t cap, const char *s) {
    if (!cap) return;
    if (!s) { out[0] = 0; return; }
    size_t j = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p && j + 1 < cap; p++) {
        if (*p < 32 || *p == 127) {
            if (*p == '\n' || *p == '\t') out[j++] = ' ';
            continue;
        }
        out[j++] = (char)*p;
    }
    j = utf8_trim_incomplete(out, j);
    out[j] = 0;
}

static void clean_multiline_copy(char *out, size_t cap, const char *s) {
    if (!cap) return;
    if (!s) { out[0] = 0; return; }
    size_t j = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p && j + 1 < cap; p++) {
        if (*p == '\r') continue;
        if ((*p < 32 && *p != '\n' && *p != '\t') || *p == 127) continue;
        out[j++] = (char)*p;
    }
    j = utf8_trim_incomplete(out, j);
    out[j] = 0;
}

static void make_release_id(const char *app_id, const char *url, char out[24]) {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned len = 0;
    char input[2200];
    snprintf(input, sizeof input, "%s\n%s", app_id, url);
    char hex[17] = "0000000000000000";
    if (EVP_Digest(input, strlen(input), digest, &len, EVP_sha256(), NULL) == 1 && len >= 8)
        for (unsigned i = 0; i < 8; i++) snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    snprintf(out, 24, "hb-%s", hex);
}

static void make_filename(const char *title_id, const char *version, const char *format,
                          char *out, size_t cap) {
    char ver[48];
    size_t j = 0;
    for (const char *p = version && *version ? version : "release"; *p && j + 1 < sizeof ver; p++) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '.' || c == '-' || c == '_') {
            if (c == '.' && j && ver[j - 1] == '.') continue;
            ver[j++] = (char)c;
        } else {
            ver[j++] = '_';
        }
    }
    while (j && (ver[j - 1] == '.' || ver[j - 1] == '_')) j--;
    ver[j] = 0;
    if (!ver[0]) copy_text(ver, sizeof ver, "release");
    snprintf(out, cap, "%s-%s.%s", title_id, ver, format);
}

#ifndef ORBIT_TEST
static bool host_suffix(const char *host, const char *ending) {
    size_t a = strlen(host), b = strlen(ending);
    return a > b && !strcmp(host + a - b, ending);
}
#endif

bool homebrew_transfer_url_allowed(const char *url) {
    if (!url || strlen(url) > 8192) return false;
    CURLU *parsed = curl_url();
    if (!parsed) return false;
    char *host = NULL, *scheme = NULL, *port = NULL, *user = NULL, *password = NULL, *fragment = NULL;
    bool ok = !curl_url_set(parsed, CURLUPART_URL, url, 0) &&
              !curl_url_get(parsed, CURLUPART_SCHEME, &scheme, 0) &&
              !curl_url_get(parsed, CURLUPART_HOST, &host, 0);
    curl_url_get(parsed, CURLUPART_PORT, &port, 0);
    curl_url_get(parsed, CURLUPART_USER, &user, 0);
    curl_url_get(parsed, CURLUPART_PASSWORD, &password, 0);
    curl_url_get(parsed, CURLUPART_FRAGMENT, &fragment, 0);
    ok = ok && host && !user && !password && !fragment;
#ifdef ORBIT_TEST
    ok = ok && !strcmp(scheme, "http") && !strcmp(host, "127.0.0.1");
#else
    ok = ok && !strcmp(scheme, "https") && (!port || !strcmp(port, "443")) &&
         (!strcmp(host, "github.com") ||
          !strcmp(host, "codeload.github.com") ||
          host_suffix(host, ".githubusercontent.com"));
#endif
    curl_free(host); curl_free(scheme); curl_free(port); curl_free(user);
    curl_free(password); curl_free(fragment); curl_url_cleanup(parsed);
    return ok;
}

bool homebrew_release_valid(const Release *r) {
    if (!r || strcmp(r->source, "homebrew")) return false;
    if (strncmp(r->id, "hb-", 3) || strlen(r->id) != 19 ||
        strspn(r->id + 3, "0123456789abcdef") != 16)
        return false;
    if (!valid_title_id(r->title_id) || !r->game_id[0] || !r->title[0] || !utf8_text(r->title))
        return false;
    if (strcmp(r->platform, "ps5") && strcmp(r->platform, "ps4")) return false;
    if (!r->filename[0] || !utf8_text(r->filename) || r->filename[0] == '.' ||
        strlen(r->filename) > 150 || strpbrk(r->filename, "/\\\"*:<>?|") ||
        strstr(r->filename, ".."))
        return false;
    if (r->size < 1 || !valid_sha256(r->sha256)) return false;
#ifdef ORBIT_TEST
    if (strncmp(r->url, "http://127.0.0.1:", 17) && !valid_github_artifact(r->url)) return false;
#else
    if (!valid_github_artifact(r->url)) return false;
#endif
    if (r->browser_url[0] || r->addon_id[0] || r->base_game_id[0] || r->base_title[0] ||
        r->addon_type[0] || r->content_id[0] || r->requirements[0] ||
        r->content_format[0] || r->asset_compression[0] || r->archive_password[0] ||
        r->extracted_size)
        return false;
    if (!strcmp(r->compression, "zip")) {
        return r->archive_unverified && !strcmp(r->format, "Unknown") &&
               ends_with_nocase(r->filename, ".zip");
    }
    if (r->compression[0] || r->archive_unverified) return false;
    if (!strcmp(r->format, "FFPFSC")) return ends_with_nocase(r->filename, ".ffpfsc");
    if (!strcmp(r->format, "exFAT")) return ends_with_nocase(r->filename, ".exfat");
    if (!strcmp(r->format, "PKG")) return ends_with_nocase(r->filename, ".pkg");
    return false;
}

static bool stopping(void) {
    pthread_mutex_lock(&hb.mutex);
    bool s = hb.stop;
    pthread_mutex_unlock(&hb.mutex);
    return s || orbit_is_stopping();
}

static size_t collect(char *data, size_t a, size_t b, void *ctx) {
    Buffer *buf = ctx;
    if (a && b > SIZE_MAX / a) return 0;
    size_t n = a * b;
    if (n > buf->limit - buf->size || stopping()) return 0;
    char *next = realloc(buf->data, buf->size + n + 1);
    if (!next) return 0;
    buf->data = next;
    memcpy(next + buf->size, data, n);
    buf->size += n;
    next[buf->size] = 0;
    return n;
}

static int progress(void *ctx, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d) {
    (void)ctx; (void)a; (void)b; (void)c; (void)d;
    return stopping();
}

static int fetch_json(CURL *curl, const char *url, size_t limit, cJSON **out,
                      char *error, size_t cap) {
    *out = NULL;
    if (!curl) {
        copy_text(error, cap, "Could not initialize network client.");
        return -1;
    }
    Buffer buf = {.limit = limit};
    curl_easy_reset(curl);
    struct curl_blob ca = {(void *)orbit_ca, sizeof orbit_ca - 1, CURL_BLOB_NOCOPY};
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_CAINFO_BLOB, &ca);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
#ifdef ORBIT_TEST
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http");
#else
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl, CURLOPT_OPENSOCKETFUNCTION, provider_open_socket);
#endif
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Orbit-Store/" ORBIT_VERSION);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    struct curl_slist *hdrs = curl_slist_append(NULL, "Accept: application/json");
    if (hdrs) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    CURLcode code = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    if (hdrs) curl_slist_free_all(hdrs);
    if (code != CURLE_OK || status != 200 || !buf.data) {
        if (status)
            snprintf(error, cap, "Could not reach prosperostore.net (HTTP %ld).", status);
        else
            snprintf(error, cap, "Could not reach prosperostore.net (%s).", curl_easy_strerror(code));
        free(buf.data);
        return -1;
    }
    cJSON *parsed = cJSON_ParseWithLength(buf.data, buf.size);
    free(buf.data);
    if (!cJSON_IsObject(parsed)) {
        cJSON_Delete(parsed);
        copy_text(error, cap, "prosperostore.net returned invalid JSON.");
        return -1;
    }
    *out = parsed;
    return 0;
}

typedef struct {
    cJSON *obj;
    const char *sort_date;
} SortApp;

static int compare_apps(const void *a, const void *b) {
    const SortApp *x = a, *y = b;
    int cmp = strcmp(y->sort_date, x->sort_date);
    if (cmp) return cmp;
    return strcasecmp(json_text(x->obj, "name"), json_text(y->obj, "name"));
}

static cJSON *sanitize_index(const cJSON *raw, bool from_cache) {
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(raw, "apps");
    if (!cJSON_IsArray(list)) return NULL;
    int total = cJSON_GetArraySize(list);
    if (total <= 0 || total > 4096) return NULL;
    SortApp *items = calloc((size_t)total, sizeof *items);
    if (!items) return NULL;
    size_t count = 0;
    const cJSON *x;
    cJSON_ArrayForEach(x, list) {
        if (!cJSON_IsObject(x)) continue;
        const char *id = json_text(x, "id");
        const char *tid = json_text(x, from_cache ? "titleId" : "titleid");
        const char *status = from_cache ? "available" : json_text(x, "status");
        const char *raw_fmt = json_text(x, "format");
        char fmt[12];
        if (strcmp(status, "available") || !valid_app_id(id) || !valid_title_id(tid) ||
            !installable_format(raw_fmt, fmt))
            continue;
        bool dup = false;
        for (size_t i = 0; i < count; i++)
            if (!strcmp(json_text(items[i].obj, "id"), id)) { dup = true; break; }
        if (dup) continue;
        char name[128], desc[512], author[96], version[64], kind[24], category[48];
        char released[40], updated[40], added[40], sandbox[24];
        clean_text_copy(name, sizeof name, json_text(x, "name"));
        if (!name[0]) copy_text(name, sizeof name, tid);
        clean_text_copy(desc, sizeof desc, json_text(x, "description"));
        clean_text_copy(author, sizeof author, json_text(x, "author"));
        clean_text_copy(version, sizeof version, json_text(x, "version"));
        clean_text_copy(kind, sizeof kind, json_text(x, "kind"));
        clean_text_copy(category, sizeof category, json_text(x, "category"));
        clean_text_copy(released, sizeof released, json_text(x, "released"));
        clean_text_copy(updated, sizeof updated, json_text(x, "updated"));
        clean_text_copy(added, sizeof added, json_text(x, "added"));
        clean_text_copy(sandbox, sizeof sandbox, json_text(x, "sandbox"));
        const char *icon = json_text(x, from_cache ? "icon" : "icon_small");
        const char *backdrop = json_text(x, "backdrop");
        int64_t size = json_int(x, from_cache ? "sizeBytes" : "size");
        int64_t downloads = json_int(x, "downloads");
        if (size < 0) size = 0;
        if (downloads < 0) downloads = 0;
        cJSON *o = cJSON_CreateObject();
        if (!o) continue;
        cJSON_AddStringToObject(o, "id", id);
        cJSON_AddStringToObject(o, "titleId", tid);
        cJSON_AddStringToObject(o, "name", name);
        cJSON_AddStringToObject(o, "kind", kind[0] ? kind : "app");
        cJSON_AddStringToObject(o, "category", category);
        cJSON_AddStringToObject(o, "description", desc);
        cJSON_AddStringToObject(o, "author", author);
        cJSON_AddStringToObject(o, "version", version);
        cJSON_AddStringToObject(o, "format", fmt);
        cJSON_AddNumberToObject(o, "sizeBytes", (double)size);
        cJSON_AddStringToObject(o, "released", released);
        cJSON_AddStringToObject(o, "updated", updated);
        cJSON_AddStringToObject(o, "added", added);
        if (valid_https_url(icon, 512)) cJSON_AddStringToObject(o, "icon", icon);
        if (valid_https_url(backdrop, 512)) cJSON_AddStringToObject(o, "backdrop", backdrop);
        cJSON_AddStringToObject(o, "sandbox", sandbox);
        cJSON_AddNumberToObject(o, "downloads", (double)downloads);
        const char *d = json_text(o, "released");
        if (!*d) d = json_text(o, "updated");
        if (!*d) d = json_text(o, "added");
        items[count++] = (SortApp){.obj = o, .sort_date = d};
    }
    if (!count) {
        free(items);
        return NULL;
    }
    qsort(items, count, sizeof *items, compare_apps);
    cJSON *out = cJSON_CreateArray();
    for (size_t i = 0; i < count; i++) {
        if (out) cJSON_AddItemToArray(out, items[i].obj);
        else cJSON_Delete(items[i].obj);
    }
    free(items);
    return out;
}

static void save_cache(const cJSON *apps, time_t updated_at) {
    if (orbit.state_fd < 0 || !apps) return;
    cJSON *root = cJSON_CreateObject();
    if (!root) return;
    cJSON_AddNumberToObject(root, "updatedAt", (double)updated_at);
    cJSON_AddItemToObject(root, "apps", cJSON_Duplicate(apps, true));
    char *text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!text) return;
    size_t len = strlen(text);
    int fd = openat(orbit.state_fd, HOMEBREW_CACHE_TMP, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0 && errno == EEXIST) {
        struct stat st;
        if (!fstatat(orbit.state_fd, HOMEBREW_CACHE_TMP, &st, AT_SYMLINK_NOFOLLOW) &&
            S_ISREG(st.st_mode) && !unlinkat(orbit.state_fd, HOMEBREW_CACHE_TMP, 0))
            fd = openat(orbit.state_fd, HOMEBREW_CACHE_TMP, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    }
    if (fd >= 0) {
        size_t pos = 0;
        while (pos < len) {
            ssize_t n = write(fd, text + pos, len - pos);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            pos += (size_t)n;
        }
        int rc = pos == len ? fsync(fd) : -1;
        if (close(fd)) rc = -1;
        if (!rc) rc = renameat(orbit.state_fd, HOMEBREW_CACHE_TMP, orbit.state_fd, HOMEBREW_CACHE_FILE);
        if (rc) unlinkat(orbit.state_fd, HOMEBREW_CACHE_TMP, 0);
        else fsync(orbit.state_fd);
    }
    free(text);
}

void homebrew_load_cache(void) {
    if (orbit.state_fd < 0) return;
    int fd = openat(orbit.state_fd, HOMEBREW_CACHE_FILE, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return;
    struct stat st;
    char *data = NULL;
    size_t n = 0;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0 &&
        (size_t)st.st_size <= HOMEBREW_INDEX_LIMIT) {
        data = calloc((size_t)st.st_size + 1, 1);
        if (data) {
            while (n < (size_t)st.st_size) {
                ssize_t got = read(fd, data + n, (size_t)st.st_size - n);
                if (got < 0 && errno == EINTR) continue;
                if (got <= 0) break;
                n += (size_t)got;
            }
        }
    }
    close(fd);
    if (data && n == (size_t)st.st_size) {
        cJSON *parsed = cJSON_ParseWithLength(data, n);
        cJSON *apps = cJSON_IsObject(parsed) ? sanitize_index(parsed, true) : NULL;
        time_t updated = cJSON_IsObject(parsed) ? (time_t)json_int(parsed, "updatedAt") : 0;
        cJSON_Delete(parsed);
        if (apps) {
            pthread_mutex_lock(&hb.mutex);
            cJSON_Delete(hb.apps);
            hb.apps = apps;
            hb.cached = true;
            hb.updated_at = updated;
            pthread_mutex_unlock(&hb.mutex);
        }
    }
    free(data);
}

static DetailSlot *find_detail_locked(const char *id) {
    for (size_t i = 0; i < HOMEBREW_DETAIL_CACHE; i++)
        if (hb.details[i].id[0] && !strcmp(hb.details[i].id, id))
            return &hb.details[i];
    return NULL;
}

static DetailSlot *alloc_detail_locked(const char *id) {
    DetailSlot *slot = find_detail_locked(id);
    if (slot) return slot;
    for (size_t i = 0; i < HOMEBREW_DETAIL_CACHE; i++)
        if (!hb.details[i].id[0]) {
            copy_text(hb.details[i].id, sizeof hb.details[i].id, id);
            return &hb.details[i];
        }
    DetailSlot *oldest = NULL;
    for (size_t i = 0; i < HOMEBREW_DETAIL_CACHE; i++)
        if (!hb.details[i].loading && (!oldest || hb.details[i].used_at < oldest->used_at))
            oldest = &hb.details[i];
    if (!oldest) return NULL;
    cJSON_Delete(oldest->json);
    memset(oldest, 0, sizeof *oldest);
    copy_text(oldest->id, sizeof oldest->id, id);
    return oldest;
}

static void fetch_index_worker(CURL *curl) {
    char url[256], error[256] = "";
#ifdef ORBIT_TEST
    const char *base = getenv("ORBIT_TEST_HOMEBREW_URL");
    if (!base || strncmp(base, "http://127.0.0.1:", 17)) return;
    snprintf(url, sizeof url, "%s/index.json", base);
#else
    snprintf(url, sizeof url, "%s/index.json", HOMEBREW_API_BASE);
#endif
    cJSON *raw = NULL;
    cJSON *apps = NULL;
    if (!fetch_json(curl, url, HOMEBREW_INDEX_LIMIT, &raw, error, sizeof error)) {
        apps = sanitize_index(raw, false);
        cJSON_Delete(raw);
        if (!apps)
            copy_text(error, sizeof error, "The homebrew catalogue did not list any compatible apps.");
    }
    time_t now = time(NULL);
    if (apps) save_cache(apps, now);
    pthread_mutex_lock(&hb.mutex);
    hb.checked_at = now;
    hb.check_after = now + HOMEBREW_REFRESH_COOLDOWN;
    if (apps) {
        cJSON_Delete(hb.apps);
        hb.apps = apps;
        hb.cached = true;
        hb.updated_at = now;
        hb.error[0] = 0;
        /* Invalidate cached details and download metadata so stale artifacts cannot be queued. */
        for (size_t i = 0; i < HOMEBREW_DETAIL_CACHE; i++) {
            DetailSlot *slot = &hb.details[i];
            if (!slot->loading) {
                slot->fetched_at = 0;
                slot->failed_at = 0;
                slot->ready = false;
                slot->artifact_url[0] = '\0';
                slot->sha256[0] = '\0';
                slot->size = 0;
                slot->error[0] = '\0';
            }
        }
    } else {
        copy_text(hb.error, sizeof hb.error, error);
    }
    hb.index_busy = false;
    pthread_mutex_unlock(&hb.mutex);
}

static void fetch_detail_worker(CURL *curl, const char *id) {
    char url[256], error[256] = "";
#ifdef ORBIT_TEST
    const char *base = getenv("ORBIT_TEST_HOMEBREW_URL");
    if (!base || strncmp(base, "http://127.0.0.1:", 17)) {
        copy_text(error, sizeof error, "Homebrew API unavailable.");
        goto fail;
    }
    snprintf(url, sizeof url, "%s/apps/%s.json", base, id);
#else
    snprintf(url, sizeof url, "%s/apps/%s.json", HOMEBREW_API_BASE, id);
#endif
    cJSON *raw = NULL;
    if (fetch_json(curl, url, HOMEBREW_DETAIL_LIMIT, &raw, error, sizeof error))
        goto fail;
    const char *status = json_text(raw, "status");
    const char *tid = json_text(raw, "titleid");
    const char *artifact = json_text(raw, "artifact_url");
    const char *raw_sha = json_text(raw, "sha256");
    const char *raw_fmt = json_text(raw, "format");
    int64_t size = json_int(raw, "size");
    char fmt[12], sha[65];
    if (!valid_sha256(raw_sha)) {
        cJSON_Delete(raw);
        copy_text(error, sizeof error, "Invalid homebrew SHA-256 checksum.");
        goto fail;
    }
    lower_copy(sha, sizeof sha, raw_sha);

    /* Confirm title ID agrees with the index entry when present. */
    char expected_tid[16] = "";
    pthread_mutex_lock(&hb.mutex);
    const cJSON *entry;
    cJSON_ArrayForEach(entry, hb.apps) {
        if (!strcmp(json_text(entry, "id"), id)) {
            copy_text(expected_tid, sizeof expected_tid, json_text(entry, "titleId"));
            break;
        }
    }
    pthread_mutex_unlock(&hb.mutex);

    bool valid = !strcmp(status, "available") && valid_title_id(tid) &&
                 (!expected_tid[0] || !strcmp(tid, expected_tid)) &&
                 installable_format(raw_fmt, fmt) && valid_sha256(sha) && size >= 1 &&
#ifdef ORBIT_TEST
                 (!strncmp(artifact, "http://127.0.0.1:", 17) || valid_github_artifact(artifact));
#else
                 valid_github_artifact(artifact);
#endif
    if (!valid) {
        cJSON_Delete(raw);
        copy_text(error, sizeof error,
                  "This homebrew release does not provide a verified GitHub download.");
        goto fail;
    }

    char name[128], version[64], author[96], license[64], kind[24], category[48];
    char released[40], updated[40], artifact_name[160], desc[4096], notes[8192];
    clean_text_copy(name, sizeof name, json_text(raw, "name"));
    if (!name[0]) copy_text(name, sizeof name, tid);
    clean_text_copy(version, sizeof version, json_text(raw, "version"));
    clean_text_copy(author, sizeof author, json_text(raw, "author"));
    clean_text_copy(license, sizeof license, json_text(raw, "license"));
    clean_text_copy(kind, sizeof kind, json_text(raw, "kind"));
    clean_text_copy(category, sizeof category, json_text(raw, "category"));
    clean_text_copy(released, sizeof released, json_text(raw, "released"));
    clean_text_copy(updated, sizeof updated, json_text(raw, "updated"));
    clean_text_copy(artifact_name, sizeof artifact_name, json_text(raw, "artifact_name"));
    clean_multiline_copy(desc, sizeof desc, json_text(raw, "description"));
    clean_multiline_copy(notes, sizeof notes, json_text(raw, "release_notes"));
    const char *icon = json_text(raw, "icon");
    if (!valid_https_url(icon, 512)) icon = json_text(raw, "icon_small");
    const char *backdrop = json_text(raw, "backdrop");
    const char *source_repo = json_text(raw, "source_repo");
    const char *page = json_text(raw, "page");
    const cJSON *safety = cJSON_GetObjectItemCaseSensitive(raw, "safety");
    char sandbox[24] = "";
    clean_text_copy(sandbox, sizeof sandbox,
                    cJSON_IsObject(safety) ? json_text(safety, "sandbox") : json_text(raw, "sandbox"));
    bool has_network = cJSON_IsObject(safety) &&
                       cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(safety, "network"));
    int64_t helpers = cJSON_IsObject(safety) ? json_int(safety, "helpers") : 0;

    cJSON *detail = cJSON_CreateObject();
    if (!detail) {
        cJSON_Delete(raw);
        copy_text(error, sizeof error, "Orbit is short of memory.");
        goto fail;
    }
    cJSON_AddStringToObject(detail, "id", id);
    cJSON_AddStringToObject(detail, "titleId", tid);
    cJSON_AddStringToObject(detail, "name", name);
    cJSON_AddStringToObject(detail, "kind", kind[0] ? kind : "app");
    cJSON_AddStringToObject(detail, "category", category);
    cJSON_AddStringToObject(detail, "author", author);
    cJSON_AddStringToObject(detail, "version", version);
    cJSON_AddStringToObject(detail, "license", license);
    cJSON_AddStringToObject(detail, "description", desc);
    cJSON_AddStringToObject(detail, "releaseNotes", notes);
    cJSON_AddStringToObject(detail, "format", fmt);
    cJSON_AddStringToObject(detail, "artifactName", artifact_name);
    cJSON_AddNumberToObject(detail, "sizeBytes", (double)size);
    cJSON_AddStringToObject(detail, "sha256", sha);
    cJSON_AddStringToObject(detail, "released", released);
    cJSON_AddStringToObject(detail, "updated", updated);
    cJSON_AddStringToObject(detail, "sandbox", sandbox);
    cJSON_AddBoolToObject(detail, "network", has_network);
    cJSON_AddNumberToObject(detail, "helpers", (double)(helpers > 0 ? helpers : 0));
    cJSON_AddBoolToObject(detail, "downloadReady", true);
    if (valid_https_url(icon, 512)) cJSON_AddStringToObject(detail, "icon", icon);
    if (valid_https_url(backdrop, 512)) cJSON_AddStringToObject(detail, "backdrop", backdrop);
    if (valid_https_url(source_repo, 512)) cJSON_AddStringToObject(detail, "sourceRepo", source_repo);
    if (valid_https_url(page, 512)) cJSON_AddStringToObject(detail, "page", page);

    char tid_copy[sizeof ((DetailSlot *)0)->title_id];
    char artifact_copy[sizeof ((DetailSlot *)0)->artifact_url];
    copy_text(tid_copy, sizeof tid_copy, tid);
    copy_text(artifact_copy, sizeof artifact_copy, artifact);
    cJSON_Delete(raw);

    time_t now = time(NULL);
    pthread_mutex_lock(&hb.mutex);
    DetailSlot *ready_slot = find_detail_locked(id);
    if (ready_slot) {
        copy_text(ready_slot->title_id, sizeof ready_slot->title_id, tid_copy);
        copy_text(ready_slot->name, sizeof ready_slot->name, name);
        copy_text(ready_slot->version, sizeof ready_slot->version, version);
        copy_text(ready_slot->format, sizeof ready_slot->format, fmt);
        copy_text(ready_slot->artifact_url, sizeof ready_slot->artifact_url, artifact_copy);
        copy_text(ready_slot->sha256, sizeof ready_slot->sha256, sha);
        ready_slot->size = size;
        cJSON_Delete(ready_slot->json);
        ready_slot->json = detail;
        ready_slot->fetched_at = now;
        ready_slot->used_at = now;
        ready_slot->failed_at = 0;
        ready_slot->error[0] = 0;
        ready_slot->ready = true;
        ready_slot->loading = false;
    } else {
        cJSON_Delete(detail);
    }
    pthread_mutex_unlock(&hb.mutex);
    return;

fail:
    pthread_mutex_lock(&hb.mutex);
    DetailSlot *failed_slot = find_detail_locked(id);
    if (failed_slot) {
        failed_slot->loading = false;
        failed_slot->ready = false;
        failed_slot->fetched_at = 0;
        failed_slot->artifact_url[0] = '\0';
        failed_slot->sha256[0] = '\0';
        failed_slot->size = 0;
        failed_slot->failed_at = time(NULL);
        copy_text(failed_slot->error, sizeof failed_slot->error, error);
    }
    pthread_mutex_unlock(&hb.mutex);
}

static void *worker(void *unused) {
    (void)unused;
    CURL *curl = curl_easy_init();
    pthread_mutex_lock(&hb.mutex);
    while (!hb.stop) {
        char detail_id[64] = "";
        for (size_t i = 0; i < HOMEBREW_DETAIL_CACHE; i++) {
            if (hb.details[i].loading) {
                copy_text(detail_id, sizeof detail_id, hb.details[i].id);
                break;
            }
        }
        if (detail_id[0]) {
            pthread_mutex_unlock(&hb.mutex);
            if (!curl) curl = curl_easy_init();
            fetch_detail_worker(curl, detail_id);
            pthread_mutex_lock(&hb.mutex);
            continue;
        }
        if (hb.index_pending) {
            hb.index_pending = false;
            hb.index_busy = true;
            pthread_mutex_unlock(&hb.mutex);
            if (!curl) curl = curl_easy_init();
            fetch_index_worker(curl);
            pthread_mutex_lock(&hb.mutex);
            continue;
        }
        pthread_cond_wait(&hb.changed, &hb.mutex);
    }
    pthread_mutex_unlock(&hb.mutex);
    if (curl) curl_easy_cleanup(curl);
    return NULL;
}

static bool api_enabled(void) {
#ifdef ORBIT_TEST
    const char *url = getenv("ORBIT_TEST_HOMEBREW_URL");
    return url && !strncmp(url, "http://127.0.0.1:", 17);
#else
    return !orbit.desktop;
#endif
}

int homebrew_start(void) {
    if (!api_enabled()) return 0;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr)) return -1;
    int rc = pthread_attr_setstacksize(&attr, ORBIT_THREAD_STACK);
    pthread_mutex_lock(&hb.mutex);
    hb.stop = false;
    if (!rc) rc = pthread_create(&hb.thread, &attr, worker, NULL);
    hb.started = rc == 0;
    pthread_mutex_unlock(&hb.mutex);
    pthread_attr_destroy(&attr);
    return rc ? -1 : 0;
}

void homebrew_stop(void) {
    pthread_mutex_lock(&hb.mutex);
    bool started = hb.started;
    hb.stop = true;
    pthread_cond_broadcast(&hb.changed);
    pthread_mutex_unlock(&hb.mutex);
    if (started) pthread_join(hb.thread, NULL);
    pthread_mutex_lock(&hb.mutex);
    cJSON_Delete(hb.apps);
    hb.apps = NULL;
    for (size_t i = 0; i < HOMEBREW_DETAIL_CACHE; i++) {
        cJSON_Delete(hb.details[i].json);
        memset(&hb.details[i], 0, sizeof hb.details[i]);
    }
    hb.started = false;
    pthread_mutex_unlock(&hb.mutex);
}

cJSON *homebrew_list_json(bool auto_refresh) {
    cJSON *o = cJSON_CreateObject();
    time_t now = time(NULL);
    pthread_mutex_lock(&hb.mutex);
    if (auto_refresh && hb.started && !hb.stop && !hb.index_busy && !hb.index_pending &&
        now >= hb.check_after && (!hb.checked_at || now - hb.checked_at >= HOMEBREW_REFRESH_TTL)) {
        hb.index_pending = true;
        pthread_cond_signal(&hb.changed);
    }
    cJSON_AddBoolToObject(o, "available", hb.started);
    cJSON_AddBoolToObject(o, "busy", hb.index_busy || hb.index_pending);
    cJSON_AddBoolToObject(o, "cached", hb.cached);
    cJSON_AddStringToObject(o, "source", "prosperostore.net");
    cJSON_AddNumberToObject(o, "updatedAt", (double)hb.updated_at);
    cJSON_AddNumberToObject(o, "checkedAt", (double)hb.checked_at);
    cJSON_AddNumberToObject(o, "checkAfter", (double)hb.check_after);
    cJSON_AddStringToObject(o, "error", hb.error);
    cJSON_AddItemToObject(o, "apps", hb.apps ? cJSON_Duplicate(hb.apps, true) : cJSON_CreateArray());
    pthread_mutex_unlock(&hb.mutex);
    return o;
}

int homebrew_refresh(char *error, size_t cap) {
    int code = 202;
    time_t now = time(NULL);
    pthread_mutex_lock(&hb.mutex);
    if (!hb.started || hb.stop || orbit_is_stopping()) {
        code = 409;
        copy_text(error, cap, "Homebrew refresh is available while Orbit is running on your PS5.");
    } else if (hb.index_busy || hb.index_pending) {
        code = 202;
    } else if (now < hb.check_after) {
        code = 429;
        copy_text(error, cap, "Please wait a moment before refreshing Homebrew again.");
    } else {
        hb.index_pending = true;
        hb.error[0] = 0;
        pthread_cond_signal(&hb.changed);
    }
    pthread_mutex_unlock(&hb.mutex);
    return code;
}

cJSON *homebrew_detail(const char *id, bool force, int *code, char *error, size_t cap) {
    *code = 400;
    if (!valid_app_id(id)) {
        copy_text(error, cap, "Unknown homebrew app.");
        return NULL;
    }
    time_t now = time(NULL);
    pthread_mutex_lock(&hb.mutex);
    DetailSlot *slot = find_detail_locked(id);
    if (slot && slot->ready && slot->json && !force &&
        slot->fetched_at > 0 && now >= slot->fetched_at &&
        now - slot->fetched_at < HOMEBREW_DETAIL_TTL) {
        slot->used_at = now;
        cJSON *copy = cJSON_Duplicate(slot->json, true);
        pthread_mutex_unlock(&hb.mutex);
        *code = copy ? 200 : 503;
        if (!copy) copy_text(error, cap, "Orbit is short of memory.");
        return copy;
    }
    if (slot && slot->loading) {
        slot->used_at = now;
        pthread_mutex_unlock(&hb.mutex);
        *code = 202;
        cJSON *pending = cJSON_CreateObject();
        cJSON_AddBoolToObject(pending, "loading", true);
        cJSON_AddStringToObject(pending, "id", id);
        return pending;
    }
    if (force && slot &&
        ((slot->fetched_at > 0 && now >= slot->fetched_at &&
          now - slot->fetched_at < HOMEBREW_DETAIL_FORCE_COOLDOWN) ||
         (slot->failed_at > 0 && now >= slot->failed_at &&
          now - slot->failed_at < HOMEBREW_DETAIL_FORCE_COOLDOWN))) {
        copy_text(error, cap, "Please wait a moment before refreshing Homebrew again.");
        pthread_mutex_unlock(&hb.mutex);
        *code = 429;
        return NULL;
    }
    if (!force && slot && slot->failed_at > 0 && now - slot->failed_at < HOMEBREW_DETAIL_RETRY) {
        copy_text(error, cap, slot->error[0] ? slot->error : "Could not load homebrew details.");
        pthread_mutex_unlock(&hb.mutex);
        *code = 502;
        return NULL;
    }
    if (!hb.started || hb.stop || orbit_is_stopping()) {
        if (slot && slot->ready && slot->json) {
            cJSON *copy = cJSON_Duplicate(slot->json, true);
            pthread_mutex_unlock(&hb.mutex);
            *code = copy ? 200 : 503;
            return copy;
        }
        pthread_mutex_unlock(&hb.mutex);
        *code = 409;
        copy_text(error, cap, "Homebrew details are available while Orbit is running on your PS5.");
        return NULL;
    }
    slot = alloc_detail_locked(id);
    if (!slot) {
        pthread_mutex_unlock(&hb.mutex);
        *code = 503;
        copy_text(error, cap, "Homebrew details are busy. Try again shortly.");
        return NULL;
    }
    slot->loading = true;
    slot->used_at = now;
    slot->error[0] = 0;
    pthread_cond_signal(&hb.changed);
    pthread_mutex_unlock(&hb.mutex);
    *code = 202;
    cJSON *pending = cJSON_CreateObject();
    cJSON_AddBoolToObject(pending, "loading", true);
    cJSON_AddStringToObject(pending, "id", id);
    return pending;
}

int homebrew_download(const char *id, const char *storage_id, char *error, size_t cap,
                      char *job_id, size_t job_cap) {
    if (job_cap) job_id[0] = 0;
    if (!valid_app_id(id) || !storage_id || !*storage_id) {
        copy_text(error, cap, "Choose a homebrew app and destination drive.");
        return 400;
    }
    Release r = {0};
    time_t now = time(NULL);
    pthread_mutex_lock(&hb.mutex);
    DetailSlot *slot = find_detail_locked(id);
    bool ready = slot &&
                 slot->ready &&
                 !slot->loading &&
                 slot->artifact_url[0] &&
                 slot->fetched_at > 0 &&
                 now >= slot->fetched_at &&
                 now - slot->fetched_at < HOMEBREW_DETAIL_TTL;
    if (ready) {
        make_release_id(slot->id, slot->artifact_url, r.id);
        copy_text(r.title, sizeof r.title, slot->name);
        copy_text(r.title_id, sizeof r.title_id, slot->title_id);
        snprintf(r.game_id, sizeof r.game_id, "hb-%s", slot->id);
        copy_text(r.platform, sizeof r.platform,
                  !strncmp(slot->title_id, "CUSA", 4) ? "ps4" : "ps5");
        copy_text(r.source, sizeof r.source, "homebrew");
        copy_text(r.url, sizeof r.url, slot->artifact_url);
        copy_text(r.sha256, sizeof r.sha256, slot->sha256);
        r.size = slot->size;
        make_filename(slot->title_id, slot->version, slot->format, r.filename, sizeof r.filename);
        if (!strcmp(slot->format, "zip")) {
            copy_text(r.compression, sizeof r.compression, "zip");
            copy_text(r.format, sizeof r.format, "Unknown");
            r.archive_unverified = true;
        } else if (!strcmp(slot->format, "ffpfsc")) {
            copy_text(r.format, sizeof r.format, "FFPFSC");
        } else if (!strcmp(slot->format, "exfat")) {
            copy_text(r.format, sizeof r.format, "exFAT");
        } else if (!strcmp(slot->format, "pkg")) {
            copy_text(r.format, sizeof r.format, "PKG");
        }
        slot->used_at = now;
    }
    pthread_mutex_unlock(&hb.mutex);
    if (!ready) {
        copy_text(error, cap, "Open the homebrew app details first so its verified release loads.");
        return 409;
    }
    Job *job = NULL;
    pthread_mutex_lock(&orbit.mutex);
    int code = job_create_homebrew_locked(&r, storage_id, error, cap, &job);
    if (code == 201 && job && job_cap)
        copy_text(job_id, job_cap, job->id);
    pthread_mutex_unlock(&orbit.mutex);
    return code;
}
