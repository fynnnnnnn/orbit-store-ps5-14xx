#define ORBIT_TEST_HOOK_IO
#include "test_posix.h"

#include "../backend/orbit.h"
#include "../backend/transfer_writer.c"
#include "../backend/transfer.c"

/* Minimal runtime & environment stubs for backend/transfer.c */
Orbit orbit = {.mutex = PTHREAD_MUTEX_INITIALIZER,
               .changed = PTHREAD_COND_INITIALIZER,
               .state_fd = -1,
               .delete_archives = true,
               .extract_archives = true,
               .download_policy = DOWNLOAD_POLICY_DEFAULT,
               .concurrent_downloads = 1,
               .download_connections = 1};

void copy_text(char *to, size_t cap, const char *s) {
    if (cap) snprintf(to, cap, "%s", s ? s : "");
}
bool orbit_is_stopping(void) { return orbit.stop; }
int state_save_locked(void) { return 0; }
StateSnapshot *state_snapshot_locked(void) { return (StateSnapshot *)malloc(8); }
int state_snapshot_save(StateSnapshot *s) { free(s); return 0; }
bool source_enabled_locked(const Release *r) { (void)r; return true; }
bool storage_rebind_locked(Job *j) { (void)j; return false; }
bool storage_mark_locked(Job *j) { (void)j; return false; }

static char g_storage_dir[512];
static bool g_storage_connected = true;
static int g_extract_calls = 0;
static int g_sync_warnings = 0;
static int g_sync_errors = 0;
static int g_last_sync_errno = 0;

bool storage_matches(const Job *j) { (void)j; return g_storage_connected; }
int storage_open(const Job *j) { (void)j; return g_storage_connected ? test_open_dir(g_storage_dir) : -1; }
int storage_check_writable(int dir) { (void)dir; return 0; }
bool job_unpack_fits_locked(const Job *j, uint64_t free_bytes, uint64_t bytes) {
    (void)j;
    return free_bytes >= bytes;
}
int job_delete_partial_locked(Job *j, char *error, size_t cap) {
    (void)j; (void)error; (void)cap;
    return 0;
}
int inspect_archive(Extraction *x, int64_t *size, char format[12], char *error, size_t cap) {
    (void)x; (void)error; (void)cap;
    *size = 1024;
    copy_text(format, 12, "PKG");
    return 0;
}
static bool g_extract_sync_unconfirmed = false;
int extract_archive(Extraction *x, char *error, size_t cap) {
    (void)error; (void)cap;
    g_extract_calls++;
    copy_text(x->output, sizeof x->output, "extracted_app");
    if (g_extract_sync_unconfirmed) {
        x->sync_unconfirmed = true;
        x->sync_errno = EIO;
    }
    /* Create a dummy published artifact file in the storage directory. */
    return test_write_file(g_storage_dir, "extracted_app", "ok", 2);
}
int extract_publish_file(int sdir, const char *sname, int ddir, const char *dname) {
    return renameat(sdir, sname, ddir, dname);
}
uint32_t firmware_extracted(int dir, const char *out) { (void)dir; (void)out; return 0; }
bool firmware_backport(int dir, const char *out) { (void)dir; (void)out; return false; }
int debrid_resolve(Job *j, char *url, size_t cap, time_t *retry_at, char *error, size_t err_cap) {
    (void)j; (void)url; (void)cap; (void)retry_at; (void)error; (void)err_cap;
    return -1;
}
void power_download_completed(void) {}
void packages_completed(const Job *j, const char *id, const char *name, bool ok) {
    (void)j; (void)id; (void)name; (void)ok;
}
void diagnostics_event_locked(const char *phase, const Job *j, long status, int code) {
    (void)j; (void)status;
    if (!strcmp(phase, "sync-warning")) { g_sync_warnings++; g_last_sync_errno = code; }
    if (!strcmp(phase, "sync-error")) { g_sync_errors++; g_last_sync_errno = code; }
}
void archive_account_refusal(const char *url, char *error, size_t cap) { (void)url; (void)error; (void)cap; }
bool archive_account_apply(CURL *curl) { (void)curl; return false; }
bool viking_apply_download(CURL *curl, const Release *release) { (void)curl; (void)release; return false; }
bool provider_browser_source(const char *source) { (void)source; return false; }
bool provider_url_supported(const Release *r) { (void)r; return true; }
bool provider_capture_url(const Release *r, const char *candidate) { (void)r; (void)candidate; return false; }
bool provider_disposition_name(const char *url, char *out, size_t cap) { (void)url; (void)out; (void)cap; return false; }
bool provider_content_filename(const char *disp, char *out, size_t cap) { (void)disp; (void)out; (void)cap; return false; }
bool provider_viking_file_server(const char *host, size_t n) { (void)host; (void)n; return false; }
bool provider_transfer_url_allowed(const char *url) { (void)url; return true; }
bool debrid_transfer_url_allowed(const char *url) { (void)url; return true; }
bool homebrew_transfer_url_allowed(const char *url) { (void)url; return true; }
bool link_url_allowed(const char *url) { (void)url; return true; }
bool job_active(const Job *j) { (void)j; return false; }
bool storage_hold_conflict_locked(const Job *j) { (void)j; return false; }
bool job_paths_overlap(const Job *a, const Job *b) { (void)a; (void)b; return false; }
bool notify_wanted_locked(unsigned event) { (void)event; return false; }
void release_download_title(const Release *r, char *out, size_t cap) { copy_text(out, cap, r->title); }
void notify_download(const char *title, bool finished) { (void)title; (void)finished; }
pthread_mutex_t extraction_mutex = PTHREAD_MUTEX_INITIALIZER;
curl_socket_t provider_open_socket(void *clientp, curlsocktype purpose, struct curl_sockaddr *address) {
    (void)clientp; (void)purpose; (void)address;
    return CURL_SOCKET_BAD;
}

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static void sha256_hex(const void *data, size_t len, char out[65]) {
    unsigned char digest[32] = {0};
    unsigned dlen = 0;
    CHECK(EVP_Digest(data, len, digest, &dlen, EVP_sha256(), NULL) == 1 && dlen == 32);
    for (unsigned i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", digest[i]);
}

static const unsigned char *g_http_payload = NULL;
static size_t g_http_payload_len = 0;

static CURLcode mock_transfer_http(CURL *c) {
    bool is_range_probe = !strcmp(c->range, "0-0");
    c->status = is_range_probe ? 206 : 200;
    if (c->header_cb) {
        char h1[160];
        if (is_range_probe) {
            snprintf(h1, sizeof h1, "HTTP/1.1 206 Partial Content\r\n");
            c->header_cb(h1, 1, strlen(h1), c->header_data);
            snprintf(h1, sizeof h1, "Content-Range: bytes 0-0/%zu\r\n", g_http_payload_len);
            c->header_cb(h1, 1, strlen(h1), c->header_data);
            snprintf(h1, sizeof h1, "Content-Length: 1\r\n");
            c->header_cb(h1, 1, strlen(h1), c->header_data);
        } else {
            snprintf(h1, sizeof h1, "HTTP/1.1 200 OK\r\n");
            c->header_cb(h1, 1, strlen(h1), c->header_data);
            snprintf(h1, sizeof h1, "Content-Length: %zu\r\n", g_http_payload_len);
            c->header_cb(h1, 1, strlen(h1), c->header_data);
        }
        snprintf(h1, sizeof h1, "ETag: \"test-etag-1\"\r\n");
        c->header_cb(h1, 1, strlen(h1), c->header_data);
        snprintf(h1, sizeof h1, "\r\n");
        c->header_cb(h1, 1, strlen(h1), c->header_data);
    }
    if (!c->nobody && c->write_cb && g_http_payload && g_http_payload_len) {
        size_t want = is_range_probe ? 1 : g_http_payload_len;
        size_t sent = c->write_cb((char *)g_http_payload, 1, want, c->write_data);
        if (sent != want) return CURLE_WRITE_ERROR;
    }
    return CURLE_OK;
}

static void init_job(Job *j, const char *id, const char *filename, const char *compression,
                     const void *payload, size_t len) {
    memset(j, 0, sizeof *j);
    copy_text(j->id, sizeof j->id, id);
    copy_text(j->release_id, sizeof j->release_id, "hb-1");
    copy_text(j->storage_id, sizeof j->storage_id, "usb0");
    copy_text(j->root, sizeof j->root, g_storage_dir);
    copy_text(j->filename, sizeof j->filename, filename);
    copy_text(j->status, sizeof j->status, "downloading");
    j->total = (int64_t)len;
    j->transfer_connections = 1;
    copy_text(j->release.id, sizeof j->release.id, "hb-1");
    copy_text(j->release.title, sizeof j->release.title, "Test Package");
    copy_text(j->release.title_id, sizeof j->release.title_id, "PPSA12345");
    copy_text(j->release.filename, sizeof j->release.filename, filename);
    copy_text(j->release.url, sizeof j->release.url, "http://127.0.0.1:19090/file.bin");
    copy_text(j->release.source, sizeof j->release.source, "homebrew");
    copy_text(j->release.platform, sizeof j->release.platform, "ps5");
    copy_text(j->release.compression, sizeof j->release.compression, compression);
    j->release.size = (int64_t)len;
    sha256_hex(payload, len, j->release.sha256);
}

static void test_archive_retry_reverify(void) {
    CHECK(test_make_tempdir(g_storage_dir, sizeof g_storage_dir, "xfer_retry") == 0);
    g_storage_connected = true;

    unsigned char good_archive[8192];
    for (size_t i = 0; i < sizeof good_archive; i++) good_archive[i] = (unsigned char)(i * 31u + 7u);
    unsigned char bad_archive[8192];
    memcpy(bad_archive, good_archive, sizeof bad_archive);
    bad_archive[4096] ^= 0xff; /* Same size, 1-byte bitflip! */

    /* Case A: Corrupted archive with identical size MUST fail SHA-256 and NOT extract! */
    test_fault_reset();
    g_extract_calls = 0;
    CHECK(test_write_file(g_storage_dir, "app.zip.part", bad_archive, sizeof bad_archive) == 0);
    Job j;
    init_job(&j, "j-corrupt", "app.zip", "zip", good_archive, sizeof good_archive);
    j.archive_ready = true;
    copy_text(j.verification, sizeof j.verification, "sha256"); /* Stale status must be cleared! */

    run_job(&j);
    CHECK(g_extract_calls == 0);
    CHECK(!strcmp(j.status, "error"));
    CHECK(strcmp(j.verification, "sha256") != 0);
    CHECK(strstr(j.error, "Checksum verification failed") != NULL);
    CHECK(test_file_exists(g_storage_dir, "app.zip.part"));

    /* Case B: Paused job preserves archive_ready and does not extract. */
    init_job(&j, "j-paused", "app.zip", "zip", good_archive, sizeof good_archive);
    j.archive_ready = true;
    j.pause = true;
    run_job(&j);
    CHECK(g_extract_calls == 0);
    CHECK(!strcmp(j.status, "paused"));
    CHECK(j.archive_ready == true);

    /* Case C: Intact archive passes SHA-256 re-verification and extracts cleanly. */
    CHECK(test_write_file(g_storage_dir, "app.zip.part", good_archive, sizeof good_archive) == 0);
    init_job(&j, "j-ok", "app.zip", "zip", good_archive, sizeof good_archive);
    j.archive_ready = true;
    run_job(&j);
    CHECK(g_extract_calls == 1);
    CHECK(!strcmp(j.status, "complete"));
    CHECK(!strcmp(j.verification, "sha256"));
    CHECK(j.archive_ready == false);

    test_rmdir_tree(g_storage_dir);
    puts("[PASS] transfer: archive retry re-verifies SHA-256, blocks corrupt archives, preserves pause");
}

static void test_full_disk_error(void) {
    CHECK(test_make_tempdir(g_storage_dir, sizeof g_storage_dir, "xfer_full") == 0);
    g_storage_connected = true;
    test_curl_set_handler(mock_transfer_http);

    unsigned char payload[4096];
    memset(payload, 0x5A, sizeof payload);
    g_http_payload = payload;
    g_http_payload_len = sizeof payload;

    /* Case A: fstatvfs reports 0 free bytes -> clear error before transfer starts. */
    test_fault_reset();
    test_fault_statvfs(true, 1024); /* Less than payload + 16 MiB headroom */
    Job j;
    init_job(&j, "j-full-vfs", "full.pkg", "", payload, sizeof payload);
    run_job(&j);
    CHECK(!strcmp(j.status, "error"));
    CHECK(!strcmp(j.error, "Not enough free space to finish this download."));
    CHECK(!test_file_exists(g_storage_dir, "full.pkg"));

    /* Case B: ENOSPC during pre-publish file fsync -> clear message, never published! */
    test_fault_reset();
    CHECK(test_write_file(g_storage_dir, "full2.pkg.part", payload, sizeof payload) == 0);
    init_job(&j, "j-full-sync", "full2.pkg", "", payload, sizeof payload);
    j.segmented = true;
    j.range_count = 1;
    j.range_received[0] = (int64_t)sizeof payload;
    j.received = (int64_t)sizeof payload;
    copy_text(j.etag, sizeof j.etag, "\"test-etag-1\"");
    test_fault_fsync(false, true, ENOSPC, 1);

    run_job(&j);
    CHECK(!strcmp(j.status, "error"));
    CHECK(!strcmp(j.error, "Not enough free space to finish this download."));
    CHECK(!test_file_exists(g_storage_dir, "full2.pkg"));

    test_rmdir_tree(g_storage_dir);
    puts("[PASS] transfer: full disk produces understandable error without publishing");
}

static void test_usb_disconnect_and_fsync(void) {
    CHECK(test_make_tempdir(g_storage_dir, sizeof g_storage_dir, "xfer_usb") == 0);
    g_storage_connected = true;
    test_curl_set_handler(mock_transfer_http);

    unsigned char payload[4096];
    for (size_t i = 0; i < sizeof payload; i++) payload[i] = (unsigned char)(i ^ 0xA5u);
    g_http_payload = payload;
    g_http_payload_len = sizeof payload;

    /* Case 1: USB disconnected (EIO) during pre-publish file fsync -> NO false success! */
    test_fault_reset();
    g_sync_errors = 0;
    CHECK(test_write_file(g_storage_dir, "usb1.pkg.part", payload, sizeof payload) == 0);
    Job j;
    init_job(&j, "j-usb-eio", "usb1.pkg", "", payload, sizeof payload);
    j.segmented = true;
    j.range_count = 1;
    j.range_received[0] = (int64_t)sizeof payload;
    j.received = (int64_t)sizeof payload;
    copy_text(j.etag, sizeof j.etag, "\"test-etag-1\"");
    test_fault_fsync(false, true, EIO, 1);

    run_job(&j);
    CHECK(!strcmp(j.status, "error"));
    CHECK(!strcmp(j.error, "Could not flush the completed file to storage."));
    CHECK(g_sync_errors == 1 && g_last_sync_errno == EIO);
    CHECK(!test_file_exists(g_storage_dir, "usb1.pkg"));

    /* Case 2: Post-publish directory fsync returns EIO -> file preserved, verification="unconfirmed". */
    test_fault_reset();
    g_sync_warnings = 0;
    CHECK(test_write_file(g_storage_dir, "usb2.pkg.part", payload, sizeof payload) == 0);
    init_job(&j, "j-dir-eio", "usb2.pkg", "", payload, sizeof payload);
    j.segmented = true;
    j.range_count = 1;
    j.range_received[0] = (int64_t)sizeof payload;
    j.received = (int64_t)sizeof payload;
    copy_text(j.etag, sizeof j.etag, "\"test-etag-1\"");
    test_fault_fsync(true, false, EIO, 1);

    run_job(&j);
    CHECK(!strcmp(j.status, "complete"));
    CHECK(!strcmp(j.verification, "unconfirmed"));
    CHECK(strstr(j.error, "drive sync could not be confirmed") != NULL);
    CHECK(g_sync_warnings == 1 && g_last_sync_errno == EIO);
    CHECK(test_file_exists(g_storage_dir, "usb2.pkg"));

    /* Case 3: Post-publish directory fsync returns EINVAL (PS5 exFAT) -> NOT blocked, stays "sha256". */
    test_fault_reset();
    g_sync_warnings = 0;
    CHECK(test_write_file(g_storage_dir, "usb3.pkg.part", payload, sizeof payload) == 0);
    init_job(&j, "j-exfat", "usb3.pkg", "", payload, sizeof payload);
    j.segmented = true;
    j.range_count = 1;
    j.range_received[0] = (int64_t)sizeof payload;
    j.received = (int64_t)sizeof payload;
    copy_text(j.etag, sizeof j.etag, "\"test-etag-1\"");
    test_fault_fsync(true, false, EINVAL, 1);

    run_job(&j);
    CHECK(!strcmp(j.status, "complete"));
    CHECK(!strcmp(j.verification, "sha256"));
    CHECK(j.error[0] == '\0');
    CHECK(g_sync_warnings == 0);
    CHECK(test_file_exists(g_storage_dir, "usb3.pkg"));

    /* Case 4: EINTR on fsync retries transparently and succeeds. */
    test_fault_reset();
    CHECK(test_write_file(g_storage_dir, "usb4.pkg.part", payload, sizeof payload) == 0);
    init_job(&j, "j-eintr", "usb4.pkg", "", payload, sizeof payload);
    j.segmented = true;
    j.range_count = 1;
    j.range_received[0] = (int64_t)sizeof payload;
    j.received = (int64_t)sizeof payload;
    copy_text(j.etag, sizeof j.etag, "\"test-etag-1\"");
    test_fault_fsync(false, false, EINTR, 1);

    run_job(&j);
    CHECK(!strcmp(j.status, "complete"));
    CHECK(!strcmp(j.verification, "sha256"));
    CHECK(g_test_faults.fsync_calls >= 3); /* 1 EINTR + retry + dir fsync */

    /* Case 5: Post-extraction directory fsync EIO -> extracted files preserved, verification="unconfirmed". */
    test_fault_reset();
    g_sync_warnings = 0;
    g_extract_calls = 0;
    CHECK(test_write_file(g_storage_dir, "usb5.zip.part", payload, sizeof payload) == 0);
    init_job(&j, "j-ext-eio", "usb5.zip", "zip", payload, sizeof payload);
    j.archive_ready = true;
    test_fault_fsync(true, false, EIO, 1);

    run_job(&j);
    CHECK(g_extract_calls == 1);
    CHECK(!strcmp(j.status, "complete"));
    CHECK(!strcmp(j.verification, "unconfirmed"));
    CHECK(g_sync_warnings == 1);
    CHECK(test_file_exists(g_storage_dir, "extracted_app"));

    /* Case 6: extract_archive reports post-publish directory sync failure -> kept + unconfirmed! */
    test_fault_reset();
    g_sync_warnings = 0;
    g_extract_calls = 0;
    g_extract_sync_unconfirmed = true;
    CHECK(test_write_file(g_storage_dir, "usb6.zip.part", payload, sizeof payload) == 0);
    init_job(&j, "j-ext-pub-eio", "usb6.zip", "zip", payload, sizeof payload);
    j.archive_ready = true;

    run_job(&j);
    g_extract_sync_unconfirmed = false;
    CHECK(g_extract_calls == 1);
    CHECK(!strcmp(j.status, "complete"));
    CHECK(!strcmp(j.verification, "unconfirmed"));
    CHECK(g_sync_warnings == 1 && g_last_sync_errno == EIO);
    CHECK(test_file_exists(g_storage_dir, "extracted_app"));

    /* Case 7: Shared fs_sync.h helper classifies exFAT directory errors vs file errors properly. */
    int dfd = test_open_dir(g_storage_dir);
    CHECK(dfd >= 0);
    int sync_err = 0;
    test_fault_reset();
    test_fault_fsync(true, false, EINVAL, 1);
    CHECK(orbit_sync_fd(dfd, true, &sync_err) == ORBIT_SYNC_UNSUPPORTED);
    test_fault_fsync(true, false, EOPNOTSUPP, 1);
    CHECK(!orbit_sync_dir_failed(dfd, &sync_err));
    test_fault_fsync(true, false, EIO, 1);
    CHECK(orbit_sync_dir_failed(dfd, &sync_err) && sync_err == EIO);
    test_fault_fsync(false, false, EINVAL, 1);
    CHECK(orbit_sync_file_failed(dfd, &sync_err) && sync_err == EINVAL); /* Never ignored for regular files! */
    test_close_dir(dfd);

    test_rmdir_tree(g_storage_dir);
    puts("[PASS] transfer: USB disconnect, exFAT unsupported dir fsync, EINTR retry and unconfirmed status");
}

int main(void) {
    test_archive_retry_reverify();
    test_full_disk_error();
    test_usb_disconnect_and_fsync();
    puts("ALL TRANSFER REGRESSION TESTS PASSED");
    return 0;
}
