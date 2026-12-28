#define ORBIT_TEST_HOOK_IO
#include "test_posix.h"

#include <openssl/evp.h>
#include "../backend/orbit.h"
#include "../backend/art.c"

Orbit orbit = {.mutex = PTHREAD_MUTEX_INITIALIZER,
               .changed = PTHREAD_COND_INITIALIZER,
               .state_fd = -1};

void copy_text(char *to, size_t cap, const char *s) {
    if (cap) snprintf(to, cap, "%s", s ? s : "");
}
const char *json_text(const cJSON *o, const char *k) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) ? v->valuestring : "";
}
bool orbit_is_stopping(void) { return false; }
Release *release_find(const char *id) { (void)id; return NULL; }
bool source_enabled_locked(const Release *r) { (void)r; return true; }
unsigned long catalog_generation_locked(void) { return 1; }

void art_disk_open(const char *state_dir) { (void)state_dir; }
void art_disk_close(void) {}
bool art_disk_load(const char *url, unsigned char **data, size_t *size) {
    (void)url; (void)data; (void)size;
    return false;
}
void art_disk_save(const char *url, const unsigned char *data, size_t size) {
    (void)url; (void)data; (void)size;
}
void art_disk_key(const char *text, char out[65]) {
    unsigned char digest[32] = {0};
    unsigned len = 0;
    if (EVP_Digest(text, strlen(text), digest, &len, EVP_sha256(), NULL) == 1 && len == 32) {
        for (unsigned i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", digest[i]);
    } else {
        out[0] = 0;
    }
}

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static pthread_mutex_t g_art_http_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_broken_cover_ok = false;

/* Minimal valid PNG signature + padding (> 16 bytes for art.c sniff()). */
static const unsigned char g_sample_png[24] = {
    0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n',
    0x00, 0x00, 0x00, 0x0d, 'I', 'H', 'D', 'R',
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
};

static CURLcode mock_art_http(CURL *c) {
    pthread_mutex_lock(&g_art_http_lock);
    bool broken_ok = g_broken_cover_ok;
    pthread_mutex_unlock(&g_art_http_lock);

    if (strstr(c->url, "broken.png") && !broken_ok) {
        c->status = 500;
        return CURLE_OK;
    }
    c->status = 200;
    if (c->write_cb) {
        size_t handled = c->write_cb((char *)g_sample_png, 1, sizeof g_sample_png, c->write_data);
        if (handled != sizeof g_sample_png) return CURLE_WRITE_ERROR;
    }
    return CURLE_OK;
}

static int wait_art_request(const char *url, unsigned char **data, size_t *size, char mime[16]) {
    char urls[2][2300] = {{0}};
    copy_text(urls[0], sizeof urls[0], url);
    for (int tries = 0; tries < 200; tries++) {
        int code = request_art(urls, 1, true, data, size, mime, 16);
        if (code != 202) return code;
        struct timespec ts = {.tv_sec = 0, .tv_nsec = 2000000L};
        nanosleep(&ts, NULL);
    }
    CHECK(!"Timed out waiting for art worker (stuck ART_PENDING slot!)");
    return 503;
}

static void test_failed_slot_reuse(void) {
    test_curl_set_handler(mock_art_http);
    CHECK(art_start() == 0);

    const char *broken_url = "https://images.example.test/broken.png";
    const char *good_url = "https://images.example.test/good.png";

    /* Trigger initial failure -> occupies 1 slot as ART_FAILED. */
    unsigned char *data = NULL;
    size_t size = 0;
    char mime[16] = "";
    CHECK(wait_art_request(broken_url, &data, &size, mime) == 502);
    CHECK(data == NULL);

    /* Expire the FAILED slot and retry 300 times (> ART_ENTRIES = 256).
     * Before the fix, each retry leaked a duplicate permanently-PENDING slot until all 256 filled! */
    for (int round = 0; round < 300; round++) {
        pthread_mutex_lock(&art.mutex);
        int non_empty = 0;
        for (size_t i = 0; i < ART_ENTRIES; i++) {
            if (art.entries[i].state != ART_EMPTY) {
                non_empty++;
                CHECK(art.entries[i].state == ART_FAILED);
                art.entries[i].failed_at = time(NULL) - ART_RETRY_FAILED - 5;
            }
        }
        CHECK(non_empty == 1);
        pthread_mutex_unlock(&art.mutex);

        CHECK(wait_art_request(broken_url, &data, &size, mime) == 502);
        CHECK(data == NULL);
    }

    /* Other covers must still load cleanly with 200 (never 503). */
    CHECK(wait_art_request(good_url, &data, &size, mime) == 200);
    CHECK(data != NULL && size == sizeof g_sample_png && !strcmp(mime, "image/png"));
    free(data);
    data = NULL;

    /* Once the broken cover recovers, its reused slot transitions cleanly to ART_READY. */
    pthread_mutex_lock(&g_art_http_lock);
    g_broken_cover_ok = true;
    pthread_mutex_unlock(&g_art_http_lock);
    pthread_mutex_lock(&art.mutex);
    for (size_t i = 0; i < ART_ENTRIES; i++) {
        if (art.entries[i].state == ART_FAILED)
            art.entries[i].failed_at = time(NULL) - ART_RETRY_FAILED - 5;
    }
    pthread_mutex_unlock(&art.mutex);

    CHECK(wait_art_request(broken_url, &data, &size, mime) == 200);
    CHECK(data != NULL && size == sizeof g_sample_png && !strcmp(mime, "image/png"));
    free(data);

    /* Confirm exactly 2 slots used (broken_url + good_url), zero stuck PENDING slots. */
    pthread_mutex_lock(&art.mutex);
    int ready = 0, pending = 0;
    for (size_t i = 0; i < ART_ENTRIES; i++) {
        if (art.entries[i].state == ART_READY) ready++;
        if (art.entries[i].state == ART_PENDING) pending++;
    }
    pthread_mutex_unlock(&art.mutex);
    CHECK(ready == 2 && pending == 0);

    art_stop();
    puts("[PASS] art: expired failed slot reused in place across 300 retries without exhausting cache");
}

int main(void) {
    test_failed_slot_reuse();
    puts("ALL ARTWORK REGRESSION TESTS PASSED");
    return 0;
}
