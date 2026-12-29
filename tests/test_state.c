#define ORBIT_TEST_HOOK_IO
#include "test_posix.h"

#include "../backend/state_file.c"
#include "../backend/state.c"

/* Minimal stubs for non-state symbols referenced by backend/state.c */
const char *notify_event_name(unsigned index) {
    static const char *names[] = {
        "downloadFinished", "downloadFailed", "installFinished", "installFailed", "updateAvailable"
    };
    return index < 5 ? names[index] : NULL;
}
void firmware_describe_download(cJSON *o, const Job *j, uint32_t fw) { (void)o; (void)j; (void)fw; }
bool firmware_known(uint32_t fw) { return fw > 0; }
bool job_can_refresh_link(const Job *j) { (void)j; return false; }
bool job_can_replace_link(const Job *j) { (void)j; return false; }
bool job_active(const Job *j) {
    return !strcmp(j->status, "downloading") || !strcmp(j->status, "verifying") ||
           !strcmp(j->status, "extracting") || !strcmp(j->status, "inspecting");
}
void link_host(const char *url, char *out, size_t cap) { (void)url; copy_text(out, cap, "example.test"); }
void release_download_title(const Release *r, char *out, size_t cap) { copy_text(out, cap, r->title); }
cJSON *packages_for_download(const char *id) { (void)id; return cJSON_CreateNull(); }
cJSON *favorites_json_locked(void) { return cJSON_CreateArray(); }
cJSON *saved_filters_json_locked(void) { return cJSON_CreateArray(); }
void saved_filters_load_locked(const cJSON *saved) { (void)saved; }
bool source_enabled_locked(const Release *r) { (void)r; return true; }
cJSON *release_json(const Release *r) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", r->id);
    cJSON_AddStringToObject(o, "title", r->title);
    cJSON_AddStringToObject(o, "titleId", r->title_id);
    cJSON_AddStringToObject(o, "format", r->format);
    cJSON_AddStringToObject(o, "filename", r->filename);
    cJSON_AddStringToObject(o, "url", r->url);
    cJSON_AddStringToObject(o, "sha256", r->sha256);
    cJSON_AddStringToObject(o, "source", r->source);
    cJSON_AddStringToObject(o, "platform", r->platform);
    cJSON_AddStringToObject(o, "compression", r->compression);
    cJSON_AddNumberToObject(o, "size", (double)r->size);
    return o;
}
int release_parse(const cJSON *o, Release *r, bool saved) {
    (void)saved;
    memset(r, 0, sizeof *r);
    if (!cJSON_IsObject(o)) return -1;
    copy_text(r->id, sizeof r->id, json_text(o, "id"));
    copy_text(r->title, sizeof r->title, json_text(o, "title"));
    copy_text(r->title_id, sizeof r->title_id, json_text(o, "titleId"));
    copy_text(r->format, sizeof r->format, json_text(o, "format"));
    copy_text(r->filename, sizeof r->filename, json_text(o, "filename"));
    copy_text(r->url, sizeof r->url, json_text(o, "url"));
    copy_text(r->sha256, sizeof r->sha256, json_text(o, "sha256"));
    copy_text(r->source, sizeof r->source, json_text(o, "source"));
    copy_text(r->platform, sizeof r->platform, json_text(o, "platform"));
    copy_text(r->compression, sizeof r->compression, json_text(o, "compression"));
    r->size = json_int(o, "size");
    return r->id[0] && r->filename[0] && r->size > 0 ? 0 : -1;
}

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static void reset_state_env(const char *dir) {
    test_fault_reset();
    state_file_reset_for_test();
    snapshot_generation = 0;
    outcome_generation = 0;
    orbit.state_failed = false;
    orbit.queue_backup_created = false;
    state_reset_defaults();
    if (orbit.state_fd >= 0) test_close_dir(orbit.state_fd);
    orbit.state_fd = test_open_dir(dir);
    CHECK(orbit.state_fd >= 0);
}

static void populate_sample_job(const char *id, const char *title) {
    orbit.job_count = 1;
    Job *j = &orbit.jobs[0];
    memset(j, 0, sizeof *j);
    copy_text(j->id, sizeof j->id, id);
    copy_text(j->release_id, sizeof j->release_id, "rel-1");
    copy_text(j->storage_id, sizeof j->storage_id, "internal");
    copy_text(j->root, sizeof j->root, "/data");
    copy_text(j->filename, sizeof j->filename, "sample.zip");
    copy_text(j->status, sizeof j->status, "paused");
    j->total = 4096;
    j->order = 1;
    copy_text(j->release.id, sizeof j->release.id, "rel-1");
    copy_text(j->release.title, sizeof j->release.title, title);
    copy_text(j->release.title_id, sizeof j->release.title_id, "PPSA99999");
    copy_text(j->release.format, sizeof j->release.format, "PKG");
    copy_text(j->release.filename, sizeof j->release.filename, "sample.zip");
    copy_text(j->release.url, sizeof j->release.url, "https://github.com/test/app/releases/download/v1/sample.zip");
    copy_text(j->release.source, sizeof j->release.source, "homebrew");
    copy_text(j->release.platform, sizeof j->release.platform, "ps5");
    copy_text(j->release.compression, sizeof j->release.compression, "zip");
    j->release.size = 4096;
}

static void test_size_limit_enforcement(void) {
    char dir[512];
    CHECK(test_make_tempdir(dir, sizeof dir, "state_limit") == 0);
    reset_state_env(dir);

    copy_text(orbit.preferred_storage, sizeof orbit.preferred_storage, "usb0");
    populate_sample_job("job-good", "Good Queue");
    CHECK(state_save_locked() == 0);
    CHECK(test_file_exists(dir, "state.json"));
    CHECK(test_file_exists(dir, "state.json.bak"));

    size_t before_len = 0;
    char *before = test_read_file(dir, "state.json", &before_len);
    CHECK(before != NULL && before_len > 10);

    /* Reject payload exceeding ORBIT_STATE_MAX_BYTES without clobbering prior state. */
    size_t oversized_len = ORBIT_STATE_MAX_BYTES + 1;
    char *oversized = malloc(oversized_len + 1);
    CHECK(oversized != NULL);
    memset(oversized, ' ', oversized_len);
    oversized[0] = '{';
    oversized[oversized_len - 1] = '}';
    oversized[oversized_len] = '\0';

    errno = 0;
    CHECK(state_file_write(orbit.state_fd, 999, oversized, oversized_len) == -1);
    CHECK(errno == EFBIG);

    /* Truncated JSON must also be rejected before writing. */
    const char *truncated = "{\"schema\":8,\"jobs\":[";
    errno = 0;
    CHECK(state_file_write(orbit.state_fd, 1000, truncated, strlen(truncated)) == -1);
    CHECK(errno == EINVAL);

    size_t after_len = 0;
    char *after = test_read_file(dir, "state.json", &after_len);
    CHECK(after != NULL && after_len == before_len && memcmp(before, after, before_len) == 0);
    free(before);
    free(after);

    /* Oversized state.json on disk is rejected and recovered from state.json.bak. */
    CHECK(test_write_file(dir, "state.json", oversized, oversized_len) == 0);
    free(oversized);

    state_reset_defaults();
    CHECK(state_load() == 0);
    CHECK(!strcmp(orbit.preferred_storage, "usb0"));
    CHECK(orbit.job_count == 1 && !strcmp(orbit.jobs[0].id, "job-good"));
    CHECK(test_count_files_prefix(dir, "state.corrupt-") == 1);

    test_close_dir(orbit.state_fd);
    orbit.state_fd = -1;
    test_rmdir_tree(dir);
    puts("[PASS] state: size limit enforced on save and load, previous state preserved");
}

static void test_corrupt_state_recovery(void) {
    char dir[512];
    CHECK(test_make_tempdir(dir, sizeof dir, "state_corrupt") == 0);
    reset_state_env(dir);

    copy_text(orbit.preferred_storage, sizeof orbit.preferred_storage, "internal");
    populate_sample_job("job-backup", "Backup Queue");
    CHECK(state_save_locked() == 0);

    /* Case 1: truncated JSON -> recovered from state.json.bak, corrupt preserved. */
    const char *bad_truncated = "{\"schema\":8,\"jobs\":[{\"id\":\"broken\"";
    CHECK(test_write_file(dir, "state.json", bad_truncated, strlen(bad_truncated)) == 0);
    state_reset_defaults();
    CHECK(state_load() == 0);
    CHECK(orbit.job_count == 1 && !strcmp(orbit.jobs[0].id, "job-backup"));
    CHECK(test_count_files_prefix(dir, "state.corrupt-") == 1);

    /* Case 2: trailing garbage / embedded NUL -> rejected and recovered from backup. */
    const char bad_nul[] = "{\"schema\":8,\"jobs\":[]}\0GARBAGE";
    CHECK(test_write_file(dir, "state.json", bad_nul, sizeof(bad_nul) - 1) == 0);
    state_reset_defaults();
    CHECK(state_load() == 0);
    CHECK(orbit.job_count == 1 && !strcmp(orbit.jobs[0].id, "job-backup"));
    CHECK(test_count_files_prefix(dir, "state.corrupt-") == 2);

    /* Case 3: both state.json and state.json.bak corrupt -> return -1, never overwrite! */
    const char *unrecoverable = "{\"schema\":999,\"jobs\":\"broken\"}";
    CHECK(test_write_file(dir, "state.json", unrecoverable, strlen(unrecoverable)) == 0);
    CHECK(test_write_file(dir, "state.json.bak", "{corrupt", 8) == 0);
    state_reset_defaults();
    CHECK(state_load() == -1);
    CHECK(orbit.job_count == 0);

    size_t intact_len = 0;
    char *intact = test_read_file(dir, "state.json", &intact_len);
    CHECK(intact != NULL && intact_len == strlen(unrecoverable) &&
          !memcmp(intact, unrecoverable, intact_len));
    free(intact);

    test_close_dir(orbit.state_fd);
    orbit.state_fd = -1;
    test_rmdir_tree(dir);
    puts("[PASS] state: corrupted state.json recovers from backup and never clobbers on total failure");
}

static void test_full_disk_preserves_state(void) {
    char dir[512];
    CHECK(test_make_tempdir(dir, sizeof dir, "state_enospc") == 0);
    reset_state_env(dir);

    populate_sample_job("job-v1", "Version 1");
    CHECK(state_save_locked() == 0);

    /* Simulate full disk (ENOSPC) on write(). */
    test_fault_write(ENOSPC, 1);
    populate_sample_job("job-v2", "Version 2");
    CHECK(state_save_locked() == -1);
    CHECK(orbit.state_failed == true);
    CHECK(!test_file_exists(dir, "state.tmp"));

    /* Previous durable state.json must still contain job-v1. */
    test_fault_reset();
    state_reset_defaults();
    CHECK(state_load() == 0);
    CHECK(orbit.job_count == 1 && !strcmp(orbit.jobs[0].id, "job-v1"));

    /* Generation ordering: older generation must not overwrite newer snapshot. */
    const char *newer = "{\"schema\":8,\"preferredStorage\":\"newer\",\"jobs\":[]}";
    const char *older = "{\"schema\":8,\"preferredStorage\":\"older\",\"jobs\":[]}";
    CHECK(state_file_write(orbit.state_fd, 50, newer, strlen(newer)) == 0);
    CHECK(state_file_write(orbit.state_fd, 40, older, strlen(older)) == 0);
    state_reset_defaults();
    CHECK(state_load() == 0);
    CHECK(!strcmp(orbit.preferred_storage, "newer"));

    /* Checkpoint writes update state.json every time while throttling state.json.bak fsyncs. */
    const char *cp1 = "{\"schema\":8,\"preferredStorage\":\"cp1\",\"jobs\":[]}";
    const char *cp2 = "{\"schema\":8,\"preferredStorage\":\"cp2\",\"jobs\":[]}";
    CHECK(state_file_write_checkpoint(orbit.state_fd, 60, cp1, strlen(cp1)) == 0);
    int fsyncs_before = g_test_faults.fsync_calls;
    CHECK(state_file_write_checkpoint(orbit.state_fd, 61, cp2, strlen(cp2)) == 0);
    int fsyncs_delta = g_test_faults.fsync_calls - fsyncs_before;
    CHECK(fsyncs_delta == 2); /* Only state.tmp + dir fsync; state.json.bak throttled! */
    state_reset_defaults();
    CHECK(state_load() == 0);
    CHECK(!strcmp(orbit.preferred_storage, "cp2"));

    test_close_dir(orbit.state_fd);
    orbit.state_fd = -1;
    test_rmdir_tree(dir);
    puts("[PASS] state: ENOSPC preserves previous durable state and generation ordering holds");
}

typedef struct {
    int dirfd;
    int worker_id;
} WriterArg;

static void *concurrent_state_writer(void *arg) {
    WriterArg *w = arg;
    for (int i = 0; i < 20; i++) {
        char buf[128];
        uint64_t gen = (uint64_t)(100 + w->worker_id * 20 + i);
        int n = snprintf(buf, sizeof buf, "{\"schema\":8,\"preferredStorage\":\"w%d-%d\",\"jobs\":[]}",
                         w->worker_id, i);
        CHECK(state_file_write(w->dirfd, gen, buf, (size_t)n) == 0);
    }
    return NULL;
}

static void test_concurrent_saves(void) {
    char dir[512];
    CHECK(test_make_tempdir(dir, sizeof dir, "state_mt") == 0);
    reset_state_env(dir);

    pthread_t threads[4];
    WriterArg args[4];
    for (int i = 0; i < 4; i++) {
        args[i].dirfd = orbit.state_fd;
        args[i].worker_id = i;
        CHECK(pthread_create(&threads[i], NULL, concurrent_state_writer, &args[i]) == 0);
    }
    for (int i = 0; i < 4; i++)
        pthread_join(threads[i], NULL);

    /* Final state must be valid and reflect the highest generation (worker 3, i=19). */
    state_reset_defaults();
    CHECK(state_load() == 0);
    CHECK(!strcmp(orbit.preferred_storage, "w3-19"));

    test_close_dir(orbit.state_fd);
    orbit.state_fd = -1;
    test_rmdir_tree(dir);
    puts("[PASS] state: concurrent saves remain atomic and monotonic");
}

int main(void) {
    test_size_limit_enforcement();
    test_corrupt_state_recovery();
    test_full_disk_preserves_state();
    test_concurrent_saves();
    puts("ALL STATE REGRESSION TESTS PASSED");
    return 0;
}
