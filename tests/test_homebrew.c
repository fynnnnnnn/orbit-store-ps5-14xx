#define ORBIT_TEST_HOOK_IO
#include "test_posix.h"

#include "../backend/orbit.h"
#include "../backend/homebrew.c"

/* Minimal runtime stubs for backend/homebrew.c */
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
int64_t json_int(const cJSON *o, const char *k) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(v) ? (int64_t)v->valuedouble : 0;
}
bool orbit_is_stopping(void) { return false; }
bool utf8_text(const char *s) { return s && *s; }

static Release g_last_created_release;
static int g_created_jobs = 0;

int job_create_homebrew_locked(const Release *release, const char *storage_id,
                               char *error, size_t cap, Job **result) {
    (void)storage_id; (void)error; (void)cap;
    g_last_created_release = *release;
    g_created_jobs++;
    static Job fake;
    memset(&fake, 0, sizeof fake);
    snprintf(fake.id, sizeof fake.id, "hb-job-%d", g_created_jobs);
    if (result) *result = &fake;
    return 201;
}

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

/* Dynamic mock HTTP fixture server for prosperostore.net API */
static pthread_mutex_t g_mock_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_index_version = 1;
static int g_fail_detail_count = 0;
static char g_override_sha[128] = "";

static CURLcode mock_homebrew_http(CURL *c) {
    char body[4096];
    pthread_mutex_lock(&g_mock_lock);
    int ver = g_index_version;
    bool fail_now = g_fail_detail_count > 0;
    if (fail_now) g_fail_detail_count--;
    char sha_override[128];
    copy_text(sha_override, sizeof sha_override, g_override_sha);
    pthread_mutex_unlock(&g_mock_lock);

    if (strstr(c->url, "/index.json")) {
        c->status = 200;
        snprintf(body, sizeof body,
                 "{\"apps\":["
                 "{\"id\":\"app-000\",\"titleid\":\"PPSA10000\",\"status\":\"available\","
                 "\"format\":\"zip\",\"name\":\"Demo App v%d\",\"version\":\"1.0.%d\","
                 "\"size\":4096,\"released\":\"2026-12-28T00:00:00Z\"}"
                 "]}", ver, ver);
    } else if (strstr(c->url, "/apps/")) {
        if (fail_now) {
            c->status = 500;
            return CURLE_OK;
        }
        const char *slash = strrchr(c->url, '/');
        char id[64] = "app-000";
        if (slash) {
            copy_text(id, sizeof id, slash + 1);
            char *dot = strstr(id, ".json");
            if (dot) *dot = 0;
        }
        unsigned idx = 0;
        if (!strncmp(id, "app-", 4)) idx = (unsigned)atoi(id + 4);
        const char *default_sha =
            "0123456789ABCDEF0123456789abcdef0123456789ABCDEF0123456789abcdef";
        const char *sha = sha_override[0] ? sha_override : default_sha;
        c->status = 200;
        snprintf(body, sizeof body,
                 "{\"id\":\"%s\",\"titleid\":\"PPSA%05u\",\"status\":\"available\","
                 "\"name\":\"Homebrew %s\",\"version\":\"1.%d.%u\",\"author\":\"tester\","
                 "\"license\":\"MIT\",\"kind\":\"app\",\"category\":\"utilities\","
                 "\"format\":\"zip\",\"size\":4096,"
                 "\"sha256\":\"%s\","
                 "\"artifact_url\":\"https://github.com/test/repo/releases/download/v%d/%s.zip\","
                 "\"description\":\"Line 1\\nGr\xc3\xbc\xc3\x9f" "e \xe2\x82\xac \xf0\x9f\x8e\xae\","
                 "\"release_notes\":\"Notes\\n\xc3\xa4\xc3\xb6\xc3\xbc\"}",
                 id, 10000u + (idx % 80000u), id, ver, idx, sha, ver, id);
    } else {
        c->status = 404;
        return CURLE_OK;
    }

    if (c->write_cb) {
        size_t len = strlen(body);
        size_t handled = c->write_cb(body, 1, len, c->write_data);
        if (handled != len) return CURLE_WRITE_ERROR;
    }
    return CURLE_OK;
}

static cJSON *wait_detail(const char *id, bool force, int *code_out, char *err, size_t err_cap) {
    for (int tries = 0; tries < 200; tries++) {
        int code = 0;
        cJSON *res = homebrew_detail(id, tries == 0 && force, &code, err, err_cap);
        if (code == 202) {
            cJSON_Delete(res);
            struct timespec ts = {.tv_sec = 0, .tv_nsec = 5000000L};
            nanosleep(&ts, NULL);
            continue;
        }
        *code_out = code;
        return res;
    }
    CHECK(!"Timed out waiting for homebrew_detail");
    return NULL;
}

static void wait_index_idle(void) {
    for (int tries = 0; tries < 200; tries++) {
        pthread_mutex_lock(&hb.mutex);
        bool busy = hb.index_busy || hb.index_pending;
        pthread_mutex_unlock(&hb.mutex);
        if (!busy) return;
        struct timespec ts = {.tv_sec = 0, .tv_nsec = 5000000L};
        nanosleep(&ts, NULL);
    }
    CHECK(!"Timed out waiting for index worker");
}

static bool is_valid_utf8(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        if (*p < 0x80) { p++; continue; }
        int need = 0;
        if ((*p & 0xe0) == 0xc0 && *p >= 0xc2) need = 1;
        else if ((*p & 0xf0) == 0xe0) need = 2;
        else if ((*p & 0xf8) == 0xf0 && *p <= 0xf4) need = 3;
        else return false;
        p++;
        for (int i = 0; i < need; i++, p++) {
            if ((*p & 0xc0) != 0x80) return false;
        }
    }
    return true;
}

static void test_utf8_boundaries(void) {
    /* 2-byte (ä = C3 A4), 3-byte (€ = E2 82 AC), 4-byte (🎮 = F0 9F 8E AE) */
    const char *samples[] = {
        "abc\xc3\xa4\xc3\xb6\xc3\xbcxyz",
        "price \xe2\x82\xac\xe2\x82\xac end",
        "play \xf0\x9f\x8e\xae\xf0\x9f\x8e\xae!",
        "line1\n\xc3\xa4\xe2\x82\xac\xf0\x9f\x8e\xae\nline3",
    };
    for (size_t s = 0; s < sizeof(samples) / sizeof(samples[0]); s++) {
        for (size_t cap = 1; cap <= 32; cap++) {
            char single[64], multi[64];
            memset(single, 0xAA, sizeof single);
            memset(multi, 0xAA, sizeof multi);
            clean_text_copy(single, cap, samples[s]);
            clean_multiline_copy(multi, cap, samples[s]);
            CHECK(strlen(single) < cap);
            CHECK(strlen(multi) < cap);
            CHECK(is_valid_utf8(single));
            CHECK(is_valid_utf8(multi));
        }
    }
    /* Exact-fit complete multi-byte character must NOT be stripped. */
    char exact[5];
    clean_text_copy(exact, sizeof exact, "ab\xc3\xa4");
    CHECK(!strcmp(exact, "ab\xc3\xa4"));
    clean_multiline_copy(exact, sizeof exact, "a\n\xc3\xa4");
    CHECK(!strcmp(exact, "a\n\xc3\xa4"));

    /* Truncated mid-sequence in multiline description must drop incomplete trailing bytes. */
    char cut_multi[6];
    clean_multiline_copy(cut_multi, sizeof cut_multi, "a\n\xf0\x9f\x8e\xae"); /* cap=6 -> max 5 bytes: 'a','\n',F0,9F,8E -> trimmed to "a\n" */
    CHECK(!strcmp(cut_multi, "a\n"));
    CHECK(is_valid_utf8(cut_multi));

    puts("[PASS] homebrew: UTF-8 boundary handling in single-line and multiline text");
}

static void test_sha256_validation(void) {
    char err[256] = "";
    int code = 0;

    /* 63-char SHA-256 -> rejected */
    pthread_mutex_lock(&g_mock_lock);
    copy_text(g_override_sha, sizeof g_override_sha,
              "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcde");
    CHECK(strlen(g_override_sha) == 63);
    pthread_mutex_unlock(&g_mock_lock);
    cJSON *res = wait_detail("app-601", true, &code, err, sizeof err);
    CHECK(res == NULL && code == 502);
    CHECK(!strcmp(err, "Invalid homebrew SHA-256 checksum."));

    /* 65-char SHA-256 -> rejected (NOT truncated to 64!) */
    pthread_mutex_lock(&g_mock_lock);
    copy_text(g_override_sha, sizeof g_override_sha,
              "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef0");
    CHECK(strlen(g_override_sha) == 65);
    pthread_mutex_unlock(&g_mock_lock);
    res = wait_detail("app-602", true, &code, err, sizeof err);
    CHECK(res == NULL && code == 502);
    CHECK(!strcmp(err, "Invalid homebrew SHA-256 checksum."));

    /* 64-char valid hex (mixed case) -> accepted and normalized to lowercase */
    pthread_mutex_lock(&g_mock_lock);
    copy_text(g_override_sha, sizeof g_override_sha,
              "AABBCCDDEEFF00112233445566778899aabbccddeeff00112233445566778899");
    CHECK(strlen(g_override_sha) == 64);
    pthread_mutex_unlock(&g_mock_lock);
    res = wait_detail("app-603", true, &code, err, sizeof err);
    CHECK(res != NULL && code == 200);
    CHECK(!strcmp(json_text(res, "sha256"),
                  "aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899"));
    cJSON_Delete(res);

    pthread_mutex_lock(&g_mock_lock);
    g_override_sha[0] = 0;
    pthread_mutex_unlock(&g_mock_lock);

    puts("[PASS] homebrew: SHA-256 length validation (63 rejected, 64 accepted, 65 rejected)");
}

static void test_repeated_detail_loads(void) {
    char err[256] = "";
    int code = 0;

    /* Initial fetch succeeds; cached hits work repeatedly. */
    for (int i = 0; i < 10; i++) {
        cJSON *d = wait_detail("app-000", false, &code, err, sizeof err);
        CHECK(d != NULL && code == 200);
        CHECK(!strcmp(json_text(d, "titleId"), "PPSA10000"));
        cJSON_Delete(d);
    }

    /* Immediate force refresh within cooldown MUST be rate-limited (429). */
    cJSON *limited = homebrew_detail("app-000", true, &code, err, sizeof err);
    CHECK(limited == NULL && code == 429);
    CHECK(!strcmp(err, "Please wait a moment before refreshing Homebrew again."));

    /* Once cooldown elapses, forced reload works cleanly across many rounds. */
    for (int i = 0; i < 8; i++) {
        pthread_mutex_lock(&hb.mutex);
        DetailSlot *s = find_detail_locked("app-000");
        CHECK(s != NULL);
        s->fetched_at = time(NULL) - HOMEBREW_DETAIL_FORCE_COOLDOWN - 2;
        pthread_mutex_unlock(&hb.mutex);
        cJSON *d = wait_detail("app-000", true, &code, err, sizeof err);
        CHECK(d != NULL && code == 200);
        cJSON_Delete(d);
    }

    /* Failed forced reload must clear stale ready metadata and enforce force cooldown. */
    pthread_mutex_lock(&hb.mutex);
    DetailSlot *slot = find_detail_locked("app-000");
    CHECK(slot != NULL);
    slot->fetched_at = time(NULL) - HOMEBREW_DETAIL_FORCE_COOLDOWN - 2;
    pthread_mutex_unlock(&hb.mutex);

    pthread_mutex_lock(&g_mock_lock);
    g_fail_detail_count = 1;
    pthread_mutex_unlock(&g_mock_lock);
    cJSON *failed = wait_detail("app-000", true, &code, err, sizeof err);
    CHECK(failed == NULL && code == 502);

    /* Immediate force refresh after failure is ALSO rate-limited (429). */
    limited = homebrew_detail("app-000", true, &code, err, sizeof err);
    CHECK(limited == NULL && code == 429);

    char job_id[32] = "";
    CHECK(homebrew_download("app-000", "internal", err, sizeof err, job_id, sizeof job_id) == 409);

    /* After failure cooldown elapses, forced reload recovers cleanly. */
    pthread_mutex_lock(&hb.mutex);
    slot = find_detail_locked("app-000");
    CHECK(slot != NULL);
    slot->failed_at = time(NULL) - HOMEBREW_DETAIL_FORCE_COOLDOWN - 2;
    pthread_mutex_unlock(&hb.mutex);

    cJSON *ok = wait_detail("app-000", true, &code, err, sizeof err);
    CHECK(ok != NULL && code == 200);
    cJSON_Delete(ok);

    puts("[PASS] homebrew: repeated detail loads, force cooldown (429) and failure recovery clean");
}

static void test_100_detail_switches(void) {
    char err[256] = "";
    int code = 0;

    for (int i = 0; i < 100; i++) {
        char id[32], expected_tid[16];
        snprintf(id, sizeof id, "app-%03d", i);
        snprintf(expected_tid, sizeof expected_tid, "PPSA%05u", 10000u + (unsigned)i);
        cJSON *d = wait_detail(id, false, &code, err, sizeof err);
        CHECK(d != NULL && code == 200);
        CHECK(!strcmp(json_text(d, "id"), id));
        CHECK(!strcmp(json_text(d, "titleId"), expected_tid));
        cJSON_Delete(d);
    }

    /* Verify cache stays bounded to HOMEBREW_DETAIL_CACHE (32) with valid non-corrupt slots. */
    pthread_mutex_lock(&hb.mutex);
    int populated = 0;
    for (size_t i = 0; i < HOMEBREW_DETAIL_CACHE; i++) {
        if (hb.details[i].id[0]) {
            populated++;
            CHECK(!hb.details[i].loading);
            if (hb.details[i].ready) {
                CHECK(hb.details[i].json != NULL);
                CHECK(valid_sha256(hb.details[i].sha256));
                CHECK(hb.details[i].artifact_url[0] != '\0');
            }
        }
    }
    pthread_mutex_unlock(&hb.mutex);
    CHECK(populated == HOMEBREW_DETAIL_CACHE);

    puts("[PASS] homebrew: 100 detail switches keep 32-slot LRU cache consistent");
}

static void test_cache_invalidation_and_ttl(void) {
    char err[256] = "", job_id[32] = "";
    int code = 0;

    /* Load detail and confirm download succeeds while fresh. */
    pthread_mutex_lock(&hb.mutex);
    DetailSlot *pre = find_detail_locked("app-000");
    if (pre) { pre->fetched_at = 0; pre->failed_at = 0; }
    pthread_mutex_unlock(&hb.mutex);
    cJSON *d = wait_detail("app-000", true, &code, err, sizeof err);
    CHECK(d != NULL && code == 200);
    cJSON_Delete(d);
    CHECK(homebrew_download("app-000", "internal", err, sizeof err, job_id, sizeof job_id) == 201);
    CHECK(strstr(g_last_created_release.url, "/v1/app-000.zip") != NULL);

    /* Refresh index (bumps version to v2) -> must wipe stale download metadata completely. */
    pthread_mutex_lock(&g_mock_lock);
    g_index_version = 2;
    pthread_mutex_unlock(&g_mock_lock);

    pthread_mutex_lock(&hb.mutex);
    hb.check_after = 0;
    pthread_mutex_unlock(&hb.mutex);
    CHECK(homebrew_refresh(err, sizeof err) == 202);
    wait_index_idle();

    /* Stale download MUST be rejected (409) and slot fields MUST be cleared. */
    CHECK(homebrew_download("app-000", "internal", err, sizeof err, job_id, sizeof job_id) == 409);
    pthread_mutex_lock(&hb.mutex);
    DetailSlot *slot = find_detail_locked("app-000");
    CHECK(slot != NULL);
    CHECK(!slot->ready);
    CHECK(slot->fetched_at == 0);
    CHECK(slot->artifact_url[0] == '\0');
    CHECK(slot->sha256[0] == '\0');
    CHECK(slot->size == 0);
    pthread_mutex_unlock(&hb.mutex);

    /* Reloading detail fetches v2 and allows download again. */
    d = wait_detail("app-000", false, &code, err, sizeof err);
    CHECK(d != NULL && code == 200);
    cJSON_Delete(d);
    CHECK(homebrew_download("app-000", "internal", err, sizeof err, job_id, sizeof job_id) == 201);
    CHECK(strstr(g_last_created_release.url, "/v2/app-000.zip") != NULL);

    /* Expired detail (older than HOMEBREW_DETAIL_TTL) MUST also be rejected (409). */
    pthread_mutex_lock(&hb.mutex);
    slot = find_detail_locked("app-000");
    CHECK(slot != NULL);
    slot->fetched_at = time(NULL) - HOMEBREW_DETAIL_TTL - 10;
    pthread_mutex_unlock(&hb.mutex);
    CHECK(homebrew_download("app-000", "internal", err, sizeof err, job_id, sizeof job_id) == 409);

    puts("[PASS] homebrew: index refresh and TTL expiration prevent stale downloads");
}

int main(void) {
    char dir[512];
    CHECK(test_make_tempdir(dir, sizeof dir, "homebrew") == 0);
    orbit.state_fd = test_open_dir(dir);
    CHECK(orbit.state_fd >= 0);

    test_utf8_boundaries();

#ifdef _WIN32
    _putenv("ORBIT_TEST_HOMEBREW_URL=http://127.0.0.1:18080");
#else
    setenv("ORBIT_TEST_HOMEBREW_URL", "http://127.0.0.1:18080", 1);
#endif
    test_curl_set_handler(mock_homebrew_http);
    CHECK(homebrew_start() == 0);

    test_sha256_validation();
    test_repeated_detail_loads();
    test_100_detail_switches();
    test_cache_invalidation_and_ttl();

    homebrew_stop();
    test_close_dir(orbit.state_fd);
    orbit.state_fd = -1;
    test_rmdir_tree(dir);
    puts("ALL HOMEBREW REGRESSION TESTS PASSED");
    return 0;
}
