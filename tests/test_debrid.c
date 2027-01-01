#define ORBIT_TEST_HOOK_IO
#include "test_posix.h"
#include "../backend/debrid.c"
#include <assert.h>

Orbit orbit = {.mutex = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER};
static Release option = {.id = "test", .source = "datanodes", .url = "https://expired.invalid",
                         .browser_url = "https://example.test/a?b=1&c=2"};
static bool enabled = true, save_failed;
static int creates, lists;
static const char *listing = "[]";
static long create_status = 200;

void copy_text(char *dst, size_t cap, const char *src) { snprintf(dst, cap, "%s", src); }
const char *json_text(const cJSON *o, const char *key) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) ? v->valuestring : "";
}
int64_t json_int(const cJSON *o, const char *key) { (void)o; (void)key; return 0; }
void random_hex(char *out, size_t bytes) { (void)out; (void)bytes; abort(); }
int state_save_locked(void) { return save_failed ? -1 : 0; }
bool job_active(const Job *j) { (void)j; return false; }
bool source_enabled_locked(const Release *r) { (void)r; return enabled; }
bool provider_supported(const Release *r) { (void)r; return false; }
bool provider_browser_supported(const Release *r) { return !strcmp(r->source, "datanodes"); }
Release *release_find(const char *id) { return !strcmp(id, option.id) ? &option : NULL; }
bool debrid_transfer_url_allowed(const char *url) { (void)url; abort(); }
curl_socket_t provider_open_socket(void *ctx, curlsocktype purpose, struct curl_sockaddr *addr) {
    (void)ctx; (void)purpose; (void)addr; abort();
}

static CURLcode torbox(CURL *curl) {
    char reply[1024];
    curl->status = 200;
    if (strstr(curl->url, "/webdl/mylist?")) {
        lists++;
        assert(!curl->postfields);
        snprintf(reply, sizeof reply, "{\"success\":true,\"data\":%s}", listing);
    } else {
        assert(strstr(curl->url, "/webdl/createwebdownload"));
        assert(!strcmp(curl->postfields, "link=https%3A%2F%2Fexample.test%2Fa%3Fb%3D1%26c%3D2&as_queued=false"));
        creates++;
        curl->status = create_status;
        strcpy(reply, create_status == 200 ? "{\"success\":true,\"data\":{\"webdownload_id\":99}}" :
               "{\"success\":false,\"error\":\"BAD_TOKEN\",\"detail\":\"private-key\"}");
    }
    assert(curl->write_cb(reply, 1, strlen(reply), curl->write_data) == strlen(reply));
    return CURLE_OK;
}

static void check_add(const char *state, const char *message) {
    char err[256] = "";
    assert(debrid_add("test", err, sizeof err) == 202);
    assert(debrid_add("test", err, sizeof err) == 409);
    assert(debrid.adding && !strcmp(debrid.add_state, "pending"));
    add_to_account();
    cJSON *status = debrid_status();
    const cJSON *add = cJSON_GetObjectItemCaseSensitive(status, "addition");
    assert(!strcmp(json_text(add, "releaseId"), "test"));
    assert(!strcmp(json_text(add, "state"), state));
    assert(!strcmp(json_text(add, "error"), message));
    char *body = cJSON_PrintUnformatted(status);
    assert(body && !strstr(body, "private-key") && !strstr(body, "https://"));
    free(body);
    cJSON_Delete(status);
    assert(!orbit.job_count && !orbit.last_delivery[0] && !debrid.adding);
}

int main(void) {
#ifdef _WIN32
    _putenv_s("ORBIT_TEST_TORBOX_URL", "http://127.0.0.1:7777");
#else
    setenv("ORBIT_TEST_TORBOX_URL", "http://127.0.0.1:7777", 1);
#endif
    test_curl_set_handler(torbox);
    char err[256] = "";
    debrid.started = true;
    assert(debrid_add("test", err, sizeof err) == 409);
    debrid.connected = true;
    strcpy(debrid.key, "private-key");
    strcpy(debrid.account, "account");
    debrid.checked = time(NULL);
    assert(debrid_add("test", err, sizeof err) == 409);
    debrid.hosts[2].available = true;
    assert(debrid_add("unknown", err, sizeof err) == 404);
    enabled = false;
    assert(debrid_add("test", err, sizeof err) == 409);
    enabled = true;
    assert(!lists && !creates);
    check_add("added", "");
    assert(creates == 1 && lists == 1 && orbit.debrid_next_create > time(NULL));
    listing = "[{\"id\":99,\"original_url\":\"https://example.test/a?b=1&c=2\"}]";
    check_add("existing", "");
    listing = "[{\"id\":99,\"original_url\":\"https://example.test/a?b=1&c=2\",\"download_state\":\"failed\"}]";
    check_add("failed", "TorBox could not prepare this file. Check its status in your TorBox account.");
    listing = "[]";
    check_add("failed", "TorBox rate limit reached. Wait before retrying.");
    assert(creates == 1 && lists == 4);
    debrid.add_job.debrid_submitted = false;
    orbit.debrid_next_create = 0;
    save_failed = true;
    check_add("failed", "Could not save the TorBox submission state.");
    assert(creates == 1);
    save_failed = false;
    orbit.debrid_next_create = 0;
    create_status = 401;
    check_add("failed", "TorBox rejected the API key. Reconnect your account.");
    assert(creates == 2);
    puts("TorBox cloud-only submission checks passed.");
    return 0;
}
