/* Catalogue and add-on lists for the browser and TV app. Building one means
 * copying every visible entry and printing up to ~10 MB of JSON; doing that for
 * each request stalled the single HTTP thread (issue 185). Each body is built
 * once (pre-warmed on a background thread at startup), compressed once with
 * fast zlib level 1 for clients that accept gzip, tagged with a strong ETag,
 * and shared by reference until the catalogue, sources, firmware, Kraken Mount
 * or an explicit invalidation changes it. */
#include "orbit.h"
#include "catalog_view.h"
#include "firmware.h"
#include "kraken.h"
#include <ctype.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <zlib.h>

struct CatalogBody {
    atomic_uint refs;
    size_t size;
    unsigned char *data;
};
/* Everything a body depends on. Source settings, firmware and Kraken state are
 * compared directly, so a missed invalidation can't serve a stale list. */
typedef struct {
    unsigned long generation, catalog;
    unsigned revision, enabled, notice_version;
    bool acknowledged, kraken;
    uint32_t firmware;
} ViewKey;
typedef struct {
    bool valid;
    ViewKey key;
    CatalogBody *plain, *gzip; /* Each holds one reference for the cache. */
} View;
static pthread_mutex_t view_mutex = PTHREAD_MUTEX_INITIALIZER; /* After orbit.mutex. */
static View views[CATALOG_VIEW_COUNT];
static atomic_ulong view_generation;
static unsigned long replacements; /* orbit.mutex */

static pthread_mutex_t prewarm_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_t prewarm_thread;
static bool prewarm_started;
static atomic_bool prewarm_stop;

static uint64_t hash_text(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= *p;
        h *= 1099511628211ULL;
    }
    return h;
}
static size_t map_capacity(size_t n) {
    size_t cap = 64;
    while (cap < n * 2 + 1) cap <<= 1;
    return cap;
}
static void today_utc(char out[11]) {
    time_t now = time(NULL);
    struct tm utc;
#ifdef _WIN32
    if (gmtime_s(&utc, &now) != 0) {
        out[0] = 0;
        return;
    }
#else
    if (!gmtime_r(&now, &utc)) {
        out[0] = 0;
        return;
    }
#endif
    snprintf(out, 11, "%04d-%02d-%02d", utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday);
}

void catalog_view_invalidate_locked(void) { atomic_fetch_add(&view_generation, 1); }
void catalog_replaced_locked(void) {
    replacements++;
    catalog_view_invalidate_locked();
}
unsigned long catalog_generation_locked(void) { return replacements; }
const unsigned char *catalog_body_data(const CatalogBody *body) { return body->data; }
size_t catalog_body_size(const CatalogBody *body) { return body->size; }
void catalog_body_release(void *opaque) {
    CatalogBody *body = opaque;
    if (body && atomic_fetch_sub(&body->refs, 1) == 1) {
        free(body->data);
        free(body);
    }
}
static CatalogBody *retain(CatalogBody *body) {
    if (body) atomic_fetch_add(&body->refs, 1);
    return body;
}
/* Takes ownership of data, also when it fails. */
static CatalogBody *body_new(unsigned char *data, size_t size) {
    CatalogBody *body = data ? malloc(sizeof *body) : NULL;
    if (!body) {
        free(data);
        return NULL;
    }
    atomic_init(&body->refs, 1);
    body->size = size;
    body->data = data;
    return body;
}
static void key_locked(ViewKey *key) {
    *key = (ViewKey){.generation = atomic_load(&view_generation),
                     .catalog = replacements,
                     .revision = orbit.catalog_revision,
                     .enabled = orbit.sources.enabled,
                     .notice_version = orbit.sources.notice_version,
                     .acknowledged = orbit.sources.acknowledged_at > 0,
                     .kraken = kraken_active(),
                     .firmware = orbit.firmware};
}
static bool same_key(const ViewKey *a, const ViewKey *b) {
    return a->generation == b->generation && a->catalog == b->catalog &&
           a->revision == b->revision && a->enabled == b->enabled &&
           a->notice_version == b->notice_version && a->acknowledged == b->acknowledged &&
           a->kraken == b->kraken && a->firmware == b->firmware;
}
static void format_etag(CatalogViewKind kind, const ViewKey *k, char *out, size_t cap) {
    if (!out || !cap) return;
    snprintf(out, cap, "\"v%u-r%u-c%lu-g%lu-s%x-n%u-a%u-f%08x-k%u\"",
             (unsigned)kind, k->revision, k->catalog, k->generation,
             k->enabled, k->notice_version, k->acknowledged ? 1u : 0u,
             k->firmware, k->kraken ? 1u : 0u);
}
void catalog_view_etag(CatalogViewKind kind, char *etag, size_t etag_cap) {
    if (!etag || !etag_cap) return;
    etag[0] = 0;
    if ((unsigned)kind >= CATALOG_VIEW_COUNT) return;
    ViewKey key;
    pthread_mutex_lock(&orbit.mutex);
    key_locked(&key);
    pthread_mutex_unlock(&orbit.mutex);
    format_etag(kind, &key, etag, etag_cap);
}

/* The visible flat entries without their private links, with what Orbit's
 * providers and this console make of each. Used for /api/v1/catalog and
 * /api/v1/addons (100% unchanged schema for Native TV App). orbit.mutex held. */
static cJSON *snapshot_flat_locked(bool addons) {
    cJSON *list = addons ? orbit.addons : orbit.catalog, *x;
    cJSON *a = cJSON_CreateArray();
    if (!a) return NULL;
    /* orbit.releases holds the games then the add-ons in feed order: look at
     * the matching slot before searching (tests may reorder slots). */
    size_t slot = addons && orbit.catalog ? (size_t)cJSON_GetArraySize(orbit.catalog) : 0;
    cJSON_ArrayForEach(x, list) {
        const char *id = json_text(x, "id");
        Release *r = slot < orbit.release_count && !strcmp(orbit.releases[slot].id, id)
                         ? &orbit.releases[slot]
                         : release_find(id);
        slot++;
        if (!source_enabled_locked(r)) continue;
        cJSON *entry = cJSON_Duplicate(x, true);
        if (!entry) {
            cJSON_Delete(a);
            return NULL;
        }
        cJSON_DeleteItemFromObjectCaseSensitive(entry, "url");
        cJSON_DeleteItemFromObjectCaseSensitive(entry, "browserUrl");
        cJSON_AddBoolToObject(entry, "browserAvailable", provider_browser_supported(r));
        cJSON_AddBoolToObject(entry, "directAvailable", provider_url_supported(r));
        firmware_describe(entry, orbit.firmware);
        cJSON_AddItemToArray(a, entry);
    }
    return a;
}

/* Grouped representation of visible base games for compact /catalog/index,
 * /catalog/bootstrap, and Discover artwork pre-warming. */
typedef struct {
    const char *game_id;
    const cJSON *first;
    const cJSON **entries;
    const Release **releases;
    size_t count, cap;
    int64_t min_size;
    int new_rank;
    const char *title;
    const char *release_date;
    const char *added_at;
} GameGroup;

typedef struct {
    size_t idx;
    const GameGroup *g;
} GroupRef;

static void free_groups(GameGroup *groups, size_t count) {
    if (!groups) return;
    for (size_t i = 0; i < count; i++) {
        free(groups[i].entries);
        free(groups[i].releases);
    }
    free(groups);
}

static int collect_groups_locked(GameGroup **out_groups, size_t *out_count) {
    *out_groups = NULL;
    *out_count = 0;
    if (!orbit.catalog) return 0;
    int raw_n = cJSON_GetArraySize(orbit.catalog);
    if (raw_n <= 0) return 0;
    size_t cap = map_capacity((size_t)raw_n), mask = cap - 1;
    size_t *slots = calloc(cap, sizeof *slots);
    size_t gcap = 256, gcount = 0;
    GameGroup *groups = calloc(gcap, sizeof *groups);
    if (!slots || !groups) {
        free(slots);
        free(groups);
        return -1;
    }
    size_t slot = 0;
    const cJSON *x;
    cJSON_ArrayForEach(x, orbit.catalog) {
        const char *id = json_text(x, "id");
        const Release *r = slot < orbit.release_count && !strcmp(orbit.releases[slot].id, id)
                               ? &orbit.releases[slot]
                               : release_find(id);
        slot++;
        if (!source_enabled_locked(r) || !r->game_id[0]) continue;
        size_t pos = (size_t)(hash_text(r->game_id) & mask);
        size_t found = 0;
        while (slots[pos]) {
            if (!strcmp(groups[slots[pos] - 1].game_id, r->game_id)) {
                found = slots[pos];
                break;
            }
            pos = (pos + 1) & mask;
        }
        GameGroup *g;
        if (!found) {
            if (gcount == gcap) {
                size_t next_cap = gcap * 2;
                GameGroup *grown = realloc(groups, next_cap * sizeof *groups);
                if (!grown) {
                    free(slots);
                    free_groups(groups, gcount);
                    return -1;
                }
                groups = grown;
                gcap = next_cap;
            }
            g = &groups[gcount++];
            memset(g, 0, sizeof *g);
            g->game_id = r->game_id;
            g->first = x;
            g->min_size = r->size;
            const cJSON *rank = cJSON_GetObjectItemCaseSensitive(x, "newOnOrbitRank");
            if (cJSON_IsNumber(rank) && rank->valueint >= 1 && rank->valueint <= 100 &&
                rank->valuedouble == rank->valueint)
                g->new_rank = rank->valueint;
            g->title = json_text(x, "title");
            g->release_date = json_text(x, "releaseDate");
            g->added_at = json_text(x, "addedAt");
            slots[pos] = gcount;
        } else {
            g = &groups[found - 1];
            if (r->size < g->min_size) g->min_size = r->size;
        }
        if (g->count == g->cap) {
            size_t next_cap = g->cap ? g->cap * 2 : 4;
            const cJSON **ne = realloc(g->entries, next_cap * sizeof *ne);
            if (!ne) {
                free(slots);
                free_groups(groups, gcount);
                return -1;
            }
            g->entries = ne;
            const Release **nr = realloc(g->releases, next_cap * sizeof *nr);
            if (!nr) {
                free(slots);
                free_groups(groups, gcount);
                return -1;
            }
            g->releases = nr;
            g->cap = next_cap;
        }
        g->entries[g->count] = x;
        g->releases[g->count] = r;
        g->count++;
    }
    free(slots);
    *out_groups = groups;
    *out_count = gcount;
    return 0;
}

static int cmp_title(const char *a, const char *b) {
    int c = strcasecmp(a, b);
    return c ? c : strcmp(a, b);
}
static int cmp_pinned(const void *pa, const void *pb) {
    const GroupRef *a = pa, *b = pb;
    if (a->g->new_rank != b->g->new_rank) return a->g->new_rank - b->g->new_rank;
    return cmp_title(a->g->title, b->g->title);
}
static int cmp_latest(const void *pa, const void *pb) {
    const GroupRef *a = pa, *b = pb;
    int c = strcmp(b->g->release_date, a->g->release_date);
    return c ? c : cmp_title(a->g->title, b->g->title);
}
static int cmp_added(const void *pa, const void *pb) {
    const GroupRef *a = pa, *b = pb;
    int c = strcmp(b->g->added_at, a->g->added_at);
    if (c) return c;
    c = strcmp(b->g->release_date, a->g->release_date);
    return c ? c : cmp_title(a->g->title, b->g->title);
}
static int cmp_largest(const void *pa, const void *pb) {
    const GroupRef *a = pa, *b = pb;
    if (a->g->min_size != b->g->min_size) return b->g->min_size > a->g->min_size ? 1 : -1;
    return cmp_title(a->g->title, b->g->title);
}

/* Selects Discover's initial visible slice (pinned New on Orbit + Latest releases
 * + recently added + top largest All games) in priority order, deduplicated. */
static int select_discover_order(const GameGroup *groups, size_t count,
                                 size_t **out_order, size_t *out_n) {
    *out_order = NULL;
    *out_n = 0;
    if (!count) return 0;
    bool *picked = calloc(count, sizeof *picked);
    bool *is_pinned = calloc(count, sizeof *is_pinned);
    bool *is_latest = calloc(count, sizeof *is_latest);
    GroupRef *refs = malloc(count * sizeof *refs);
    size_t max_out = count < 140 ? count : 140;
    size_t *order = malloc(max_out * sizeof *order);
    if (!picked || !is_pinned || !is_latest || !refs || !order) {
        free(picked); free(is_pinned); free(is_latest); free(refs); free(order);
        return -1;
    }
    size_t n_out = 0;
    /* 1. Pinned newOnOrbitRank (1..100), top 40. */
    size_t rc = 0;
    for (size_t i = 0; i < count; i++)
        if (groups[i].new_rank > 0) refs[rc++] = (GroupRef){i, &groups[i]};
    if (rc > 1) qsort(refs, rc, sizeof *refs, cmp_pinned);
    for (size_t i = 0; i < rc && i < 40; i++) {
        size_t idx = refs[i].idx;
        is_pinned[idx] = true;
        if (!picked[idx] && n_out < max_out) {
            picked[idx] = true;
            order[n_out++] = idx;
        }
    }
    /* 2. Latest releases (non-pinned, releaseDate <= today), top 20. */
    char today[11];
    today_utc(today);
    rc = 0;
    for (size_t i = 0; i < count; i++)
        if (!is_pinned[i] && groups[i].release_date[0] &&
            (!today[0] || strcmp(groups[i].release_date, today) <= 0))
            refs[rc++] = (GroupRef){i, &groups[i]};
    if (rc > 1) qsort(refs, rc, sizeof *refs, cmp_latest);
    size_t latest_cap = rc < 20 ? rc : 20;
    for (size_t i = 0; i < latest_cap; i++) is_latest[refs[i].idx] = true;
    /* 3. Recently added (non-latest, non-pinned, with addedAt), up to 40. */
    size_t added_rc = 0;
    GroupRef *added_refs = malloc(count * sizeof *added_refs);
    if (added_refs) {
        for (size_t i = 0; i < count; i++)
            if (!is_latest[i] && !is_pinned[i] && groups[i].added_at[0])
                added_refs[added_rc++] = (GroupRef){i, &groups[i]};
        if (added_rc > 1) qsort(added_refs, added_rc, sizeof *added_refs, cmp_added);
        for (size_t i = 0; i < added_rc && i < 40; i++) {
            size_t idx = added_refs[i].idx;
            if (!picked[idx] && n_out < max_out) {
                picked[idx] = true;
                order[n_out++] = idx;
            }
        }
        free(added_refs);
    }
    /* Append Latest releases after New on Orbit so covers warm in visual row order. */
    for (size_t i = 0; i < latest_cap; i++) {
        size_t idx = refs[i].idx;
        if (!picked[idx] && n_out < max_out) {
            picked[idx] = true;
            order[n_out++] = idx;
        }
    }
    /* 4. Top 36 largest games (Discover "All games" initial viewport). */
    rc = 0;
    for (size_t i = 0; i < count; i++) refs[rc++] = (GroupRef){i, &groups[i]};
    if (rc > 1) qsort(refs, rc, sizeof *refs, cmp_largest);
    for (size_t i = 0; i < rc && i < 36; i++) {
        size_t idx = refs[i].idx;
        if (!picked[idx] && n_out < max_out) {
            picked[idx] = true;
            order[n_out++] = idx;
        }
    }
    free(picked); free(is_pinned); free(is_latest); free(refs);
    *out_order = order;
    *out_n = n_out;
    return 0;
}

static void add_opt_str(cJSON *o, const char *key, const char *val) {
    if (val && *val) cJSON_AddStringToObject(o, key, val);
}

static void add_deduped_tags(cJSON *dst, const cJSON *const *entries, size_t count) {
    const char *seen[16];
    size_t n_seen = 0;
    for (size_t i = 0; i < count; i++) {
        const cJSON *tags = cJSON_GetObjectItemCaseSensitive(entries[i], "tags"), *tag;
        if (!cJSON_IsArray(tags)) continue;
        cJSON_ArrayForEach(tag, tags) {
            if (!cJSON_IsString(tag) || !*tag->valuestring) continue;
            bool dup = false;
            for (size_t k = 0; k < n_seen; k++)
                if (!strcmp(seen[k], tag->valuestring)) { dup = true; break; }
            if (!dup && n_seen < sizeof seen / sizeof seen[0]) seen[n_seen++] = tag->valuestring;
        }
    }
    if (!n_seen) return;
    cJSON *arr = cJSON_AddArrayToObject(dst, "tags");
    if (!arr) return;
    for (size_t k = 0; k < n_seen; k++)
        cJSON_AddItemToArray(arr, cJSON_CreateString(seen[k]));
}

static void add_compact_insights(cJSON *dst, const cJSON *first) {
    const cJSON *ins = cJSON_GetObjectItemCaseSensitive(first, "insights");
    if (!cJSON_IsObject(ins)) return;
    const cJSON *mc = cJSON_GetObjectItemCaseSensitive(ins, "metacritic");
    const cJSON *mc_score = cJSON_IsObject(mc) ? cJSON_GetObjectItemCaseSensitive(mc, "score") : NULL;
    const cJSON *hltb = cJSON_GetObjectItemCaseSensitive(ins, "howLongToBeat");
    const cJSON *m_main = cJSON_IsObject(hltb) ? cJSON_GetObjectItemCaseSensitive(hltb, "mainMinutes") : NULL;
    const cJSON *m_ext = cJSON_IsObject(hltb) ? cJSON_GetObjectItemCaseSensitive(hltb, "extrasMinutes") : NULL;
    const cJSON *m_comp = cJSON_IsObject(hltb) ? cJSON_GetObjectItemCaseSensitive(hltb, "completionistMinutes") : NULL;
    bool has_mc = cJSON_IsNumber(mc_score);
    bool has_hltb = cJSON_IsNumber(m_main) || cJSON_IsNumber(m_ext) || cJSON_IsNumber(m_comp);
    if (!has_mc && !has_hltb) return;
    cJSON *out = cJSON_AddObjectToObject(dst, "insights");
    if (!out) return;
    if (has_mc) {
        cJSON *m = cJSON_AddObjectToObject(out, "metacritic");
        if (m) cJSON_AddNumberToObject(m, "score", mc_score->valuedouble);
    }
    if (has_hltb) {
        cJSON *h = cJSON_AddObjectToObject(out, "howLongToBeat");
        if (h) {
            if (cJSON_IsNumber(m_main)) cJSON_AddNumberToObject(h, "mainMinutes", m_main->valuedouble);
            if (cJSON_IsNumber(m_ext)) cJSON_AddNumberToObject(h, "extrasMinutes", m_ext->valuedouble);
            if (cJSON_IsNumber(m_comp)) cJSON_AddNumberToObject(h, "completionistMinutes", m_comp->valuedouble);
        }
    }
}

static cJSON *build_compact_release(const cJSON *x, const Release *r, uint32_t firmware) {
    cJSON *ro = cJSON_CreateObject();
    if (!ro) return NULL;
    cJSON_AddStringToObject(ro, "id", r->id);
    cJSON_AddStringToObject(ro, "titleId", r->title_id);
    cJSON_AddNumberToObject(ro, "sizeBytes", (double)r->size);
    cJSON_AddStringToObject(ro, "sourceId", r->source);
    cJSON_AddStringToObject(ro, "provider", json_text(x, "provider"));
    cJSON_AddStringToObject(ro, "format", r->format);
    cJSON_AddStringToObject(ro, "filename", r->filename);
    add_opt_str(ro, "contentFormat", r->content_format);
    add_opt_str(ro, "assetCompression", r->asset_compression);
    add_opt_str(ro, "compression", r->compression);
    const cJSON *extracted = cJSON_GetObjectItemCaseSensitive(x, "extractedBytes");
    if (cJSON_IsNumber(extracted))
        cJSON_AddNumberToObject(ro, "extractedBytes", extracted->valuedouble);
    add_opt_str(ro, "archiveContents", json_text(x, "archiveContents"));
    add_opt_str(ro, "region", json_text(x, "region"));
    add_opt_str(ro, "version", json_text(x, "version"));
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(x, "consoleVerified")))
        cJSON_AddTrueToObject(ro, "consoleVerified");
    if (provider_browser_supported(r))
        cJSON_AddTrueToObject(ro, "browserAvailable");
    if (provider_url_supported(r))
        cJSON_AddTrueToObject(ro, "directAvailable");
    /* firmware_describe() reads "platform", "format" and "filename"; temporarily
     * attach platform so PS5 package / requiredFirmware rules match identically. */
    cJSON_AddStringToObject(ro, "platform", r->platform);
    firmware_describe(ro, firmware);
    cJSON_DeleteItemFromObjectCaseSensitive(ro, "platform");
    return ro;
}

static cJSON *build_compact_game(const GameGroup *g, uint32_t firmware) {
    cJSON *go = cJSON_CreateObject();
    if (!go) return NULL;
    cJSON_AddStringToObject(go, "id", g->game_id);
    cJSON_AddStringToObject(go, "platform", g->releases[0]->platform[0] ? g->releases[0]->platform : "ps5");
    cJSON_AddStringToObject(go, "title", g->title);
    add_opt_str(go, "genre", json_text(g->first, "genre"));
    add_opt_str(go, "tagline", json_text(g->first, "tagline"));
    cJSON_AddStringToObject(go, "cover", json_text(g->first, "cover"));
    cJSON_AddStringToObject(go, "hero", json_text(g->first, "hero"));
    add_opt_str(go, "coverFallback", json_text(g->first, "coverFallback"));
    add_opt_str(go, "heroFallback", json_text(g->first, "heroFallback"));
    cJSON_AddStringToObject(go, "artworkLayout", json_text(g->first, "artworkLayout"));
    add_opt_str(go, "releaseDate", g->release_date);
    add_opt_str(go, "addedAt", g->added_at);
    if (g->new_rank > 0) cJSON_AddNumberToObject(go, "newOnOrbitRank", g->new_rank);
    add_deduped_tags(go, g->entries, g->count);
    add_compact_insights(go, g->first);
    cJSON *rels = cJSON_AddArrayToObject(go, "releases");
    cJSON **compat = malloc(g->count * sizeof *compat);
    cJSON **incompat = malloc(g->count * sizeof *incompat);
    if (!rels || !compat || !incompat) {
        free(compat);
        free(incompat);
        cJSON_Delete(go);
        return NULL;
    }
    size_t nc = 0, ni = 0;
    bool ok = true;
    for (size_t i = 0; i < g->count; i++) {
        cJSON *ro = build_compact_release(g->entries[i], g->releases[i], firmware);
        if (!ro) { ok = false; break; }
        if (cJSON_GetObjectItemCaseSensitive(ro, "firmwareIssue")) incompat[ni++] = ro;
        else compat[nc++] = ro;
    }
    if (!ok) {
        for (size_t i = 0; i < nc; i++) cJSON_Delete(compat[i]);
        for (size_t i = 0; i < ni; i++) cJSON_Delete(incompat[i]);
        free(compat);
        free(incompat);
        cJSON_Delete(go);
        return NULL;
    }
    for (size_t i = 0; i < nc; i++) cJSON_AddItemToArray(rels, compat[i]);
    for (size_t i = 0; i < ni; i++) cJSON_AddItemToArray(rels, incompat[i]);
    free(compat);
    free(incompat);
    return go;
}

static cJSON *snapshot_compact_locked(bool bootstrap_only) {
    GameGroup *groups = NULL;
    size_t count = 0;
    if (collect_groups_locked(&groups, &count)) return NULL;
    size_t *order = NULL;
    size_t out_n = count;
    if (bootstrap_only) {
        if (select_discover_order(groups, count, &order, &out_n)) {
            free_groups(groups, count);
            return NULL;
        }
    }
    cJSON *root = cJSON_CreateObject();
    cJSON *arr = root ? cJSON_AddArrayToObject(root, "games") : NULL;
    if (!root || !arr) {
        cJSON_Delete(root);
        free(order);
        free_groups(groups, count);
        return NULL;
    }
    cJSON_AddNumberToObject(root, "revision", (double)orbit.catalog_revision);
    cJSON_AddNumberToObject(root, "totalGames", (double)count);
    for (size_t i = 0; i < out_n; i++) {
        size_t idx = bootstrap_only ? order[i] : i;
        cJSON *go = build_compact_game(&groups[idx], orbit.firmware);
        if (!go) {
            cJSON_Delete(root);
            free(order);
            free_groups(groups, count);
            return NULL;
        }
        cJSON_AddItemToArray(arr, go);
    }
    free(order);
    free_groups(groups, count);
    return root;
}

static cJSON *snapshot_kind_locked(CatalogViewKind kind) {
    switch (kind) {
    case CATALOG_VIEW_GAMES:     return snapshot_flat_locked(false);
    case CATALOG_VIEW_ADDONS:    return snapshot_flat_locked(true);
    case CATALOG_VIEW_INDEX:     return snapshot_compact_locked(false);
    case CATALOG_VIEW_BOOTSTRAP: return snapshot_compact_locked(true);
    default:                     return NULL;
    }
}

static CatalogBody *compress_body(const CatalogBody *plain) {
    if (plain->size > UINT_MAX / 2) return NULL;
    z_stream z = {0};
    /* 15 + 16: gzip wrapper. Level 1 is ~4x faster than level 6 on PS5 CPU
     * while staying within ~10% compressed size over loopback/LAN. */
    if (deflateInit2(&z, 1, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) return NULL;
    uLong bound = deflateBound(&z, (uLong)plain->size);
    unsigned char *out = bound <= UINT_MAX ? malloc(bound) : NULL;
    int rc = Z_MEM_ERROR;
    if (out) {
        z.next_in = plain->data;
        z.avail_in = (uInt)plain->size;
        z.next_out = out;
        z.avail_out = (uInt)bound;
        rc = deflate(&z, Z_FINISH);
    }
    size_t size = (size_t)z.total_out;
    deflateEnd(&z);
    if (rc != Z_STREAM_END) {
        free(out);
        return NULL;
    }
    unsigned char *fitted = realloc(out, size ? size : 1);
    return body_new(fitted ? fitted : out, size);
}

/* Keeps a body built for key, unless that key's body is already cached. */
static void keep_plain(View *view, const ViewKey *key, CatalogBody *plain) {
    pthread_mutex_lock(&view_mutex);
    if (!view->valid || !same_key(&view->key, key) || !view->plain) {
        catalog_body_release(view->plain);
        catalog_body_release(view->gzip);
        *view = (View){.valid = true, .key = *key, .plain = retain(plain)};
    }
    pthread_mutex_unlock(&view_mutex);
}
static void keep_gzip(View *view, const ViewKey *key, const CatalogBody *plain, CatalogBody *gzip) {
    pthread_mutex_lock(&view_mutex);
    if (view->valid && same_key(&view->key, key) && view->plain == plain && !view->gzip)
        view->gzip = retain(gzip);
    pthread_mutex_unlock(&view_mutex);
}

CatalogBody *catalog_view_get_kind(CatalogViewKind kind, bool *gzip, char *etag, size_t etag_cap) {
    if (etag && etag_cap) etag[0] = 0;
    if ((unsigned)kind >= CATALOG_VIEW_COUNT) return NULL;
    bool want_gzip = gzip && *gzip;
    View *view = &views[kind];
    ViewKey key;
    CatalogBody *found = NULL, *plain = NULL;
    cJSON *snapshot = NULL;
    pthread_mutex_lock(&orbit.mutex);
    key_locked(&key);
    pthread_mutex_lock(&view_mutex);
    if (view->valid && same_key(&view->key, &key)) {
        found = retain(want_gzip ? view->gzip : view->plain);
        if (!found) plain = retain(view->plain);
    }
    pthread_mutex_unlock(&view_mutex);
    if (!found && !plain) snapshot = snapshot_kind_locked(kind);
    pthread_mutex_unlock(&orbit.mutex);
    format_etag(kind, &key, etag, etag_cap);
    if (found) return found;
    if (!plain) {
        /* Printing and compressing happen without orbit.mutex: downloads and
         * other requests carry on while the snapshot is serialised. */
        char *text = snapshot ? cJSON_PrintUnformatted(snapshot) : NULL;
        cJSON_Delete(snapshot);
        plain = text ? body_new((unsigned char *)text, strlen(text)) : NULL;
        if (!plain) return NULL;
        keep_plain(view, &key, plain);
    }
    if (!want_gzip) return plain;
    CatalogBody *packed = compress_body(plain);
    if (!packed) {
        if (gzip) *gzip = false;
        return plain;
    }
    keep_gzip(view, &key, plain, packed);
    catalog_body_release(plain);
    return packed;
}

CatalogBody *catalog_view_get(bool addons, bool *gzip) {
    return catalog_view_get_kind(addons ? CATALOG_VIEW_ADDONS : CATALOG_VIEW_GAMES, gzip, NULL, 0);
}

static bool valid_game_id(const char *id) {
    if (!id || !*id) return false;
    size_t n = strlen(id);
    if (n > 63 || !strcmp(id, ".") || !strcmp(id, "..")) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)id[i];
        if (!isalnum(c) && c != '-' && c != '_' && c != '.') return false;
    }
    return true;
}

static void copy_nullable_str(cJSON *dst, const cJSON *src, const char *key) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(src, key);
    if (cJSON_IsString(v) && *v->valuestring) cJSON_AddStringToObject(dst, key, v->valuestring);
    else cJSON_AddNullToObject(dst, key);
}

static void copy_opt_field(cJSON *dst, const cJSON *src, const char *key) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(src, key);
    if (v && !cJSON_IsNull(v)) {
        cJSON *dup = cJSON_Duplicate(v, true);
        if (dup) cJSON_AddItemToObject(dst, key, dup);
    }
}

CatalogBody *catalog_view_get_game(const char *game_id, bool *gzip, char *etag, size_t etag_cap,
                                   int *http_status) {
    if (etag && etag_cap) etag[0] = 0;
    if (http_status) *http_status = 404;
    if (!valid_game_id(game_id)) return NULL;

    bool want_gzip = gzip && *gzip;
    ViewKey key;
    cJSON *detail = NULL;
    int status = 404;

    pthread_mutex_lock(&orbit.mutex);
    key_locked(&key);
    if (etag && etag_cap) {
        uint64_t gh = hash_text(game_id);
        snprintf(etag, etag_cap, "\"game-%08lx-r%u-c%lu-g%lu-s%x-n%u-a%u-f%08x-k%u\"",
                 (unsigned long)(gh & 0xffffffffUL), key.revision, key.catalog, key.generation,
                 key.enabled, key.notice_version, key.acknowledged ? 1u : 0u,
                 key.firmware, key.kraken ? 1u : 0u);
    }
    const cJSON **entries = NULL;
    const Release **releases = NULL;
    size_t count = 0, cap = 0;
    bool is_addon = false;
    bool oom = false;

    for (unsigned group = 0; group < 2 && !count && !oom; group++) {
        cJSON *list = group ? orbit.addons : orbit.catalog;
        if (!list) continue;
        size_t slot = group && orbit.catalog ? (size_t)cJSON_GetArraySize(orbit.catalog) : 0;
        const cJSON *x;
        cJSON_ArrayForEach(x, list) {
            const char *id = json_text(x, "id");
            const Release *r = slot < orbit.release_count && !strcmp(orbit.releases[slot].id, id)
                                   ? &orbit.releases[slot]
                                   : release_find(id);
            slot++;
            if (!source_enabled_locked(r) || strcmp(r->game_id, game_id)) continue;
            if (count == cap) {
                size_t next_cap = cap ? cap * 2 : 8;
                const cJSON **ne = realloc(entries, next_cap * sizeof *ne);
                if (!ne) { oom = true; break; }
                entries = ne;
                const Release **nr = realloc(releases, next_cap * sizeof *nr);
                if (!nr) { oom = true; break; }
                releases = nr;
                cap = next_cap;
            }
            entries[count] = x;
            releases[count] = r;
            count++;
        }
        if (count) is_addon = group == 1;
    }

    /* Count distinct enabled add-ons targeting this base game (for Details CTA). */
    size_t addon_count = 0;
    if (count && !is_addon && orbit.addons && !oom) {
        size_t slot = orbit.catalog ? (size_t)cJSON_GetArraySize(orbit.catalog) : 0;
        const char **seen_addons = NULL;
        size_t seen_cap = 0;
        const cJSON *x;
        cJSON_ArrayForEach(x, orbit.addons) {
            const char *id = json_text(x, "id");
            const Release *r = slot < orbit.release_count && !strcmp(orbit.releases[slot].id, id)
                                   ? &orbit.releases[slot]
                                   : release_find(id);
            slot++;
            if (!source_enabled_locked(r) || !r->addon_id[0] || strcmp(r->base_game_id, game_id))
                continue;
            bool dup = false;
            for (size_t k = 0; k < addon_count; k++)
                if (!strcmp(seen_addons[k], r->addon_id)) { dup = true; break; }
            if (!dup) {
                if (addon_count == seen_cap) {
                    size_t next_cap = seen_cap ? seen_cap * 2 : 8;
                    const char **grown = realloc(seen_addons, next_cap * sizeof *grown);
                    if (!grown) break;
                    seen_addons = grown;
                    seen_cap = next_cap;
                }
                seen_addons[addon_count++] = r->addon_id;
            }
        }
        free(seen_addons);
    }

    if (oom) {
        status = 503;
    } else if (count) {
        const cJSON *first = entries[0];
        const Release *r0 = releases[0];
        detail = cJSON_CreateObject();
        cJSON *rels = detail ? cJSON_AddArrayToObject(detail, "releases") : NULL;
        cJSON **compat = detail ? malloc(count * sizeof *compat) : NULL;
        cJSON **incompat = detail ? malloc(count * sizeof *incompat) : NULL;
        if (!detail || !rels || !compat || !incompat) {
            cJSON_Delete(detail);
            detail = NULL;
            free(compat);
            free(incompat);
            status = 503;
        } else {
            cJSON_AddStringToObject(detail, "id", game_id);
            cJSON_AddStringToObject(detail, "platform", r0->platform[0] ? r0->platform : "ps5");
            cJSON_AddStringToObject(detail, "title", json_text(first, "title"));
            copy_nullable_str(detail, first, "genre");
            copy_nullable_str(detail, first, "tagline");
            copy_nullable_str(detail, first, "description");
            copy_nullable_str(detail, first, "publisher");
            cJSON_AddStringToObject(detail, "cover", json_text(first, "cover"));
            cJSON_AddStringToObject(detail, "hero", json_text(first, "hero"));
            add_opt_str(detail, "coverFallback", json_text(first, "coverFallback"));
            add_opt_str(detail, "heroFallback", json_text(first, "heroFallback"));
            cJSON_AddStringToObject(detail, "artworkLayout", json_text(first, "artworkLayout"));
            copy_nullable_str(detail, first, "releaseDate");
            copy_nullable_str(detail, first, "addedAt");
            copy_opt_field(detail, first, "newOnOrbitRank");
            copy_opt_field(detail, first, "insights");
            add_deduped_tags(detail, entries, count);
            if (is_addon) {
                add_opt_str(detail, "addonId", r0->addon_id);
                add_opt_str(detail, "baseGameId", r0->base_game_id);
                add_opt_str(detail, "baseGameTitle", r0->base_title);
                add_opt_str(detail, "addonType", r0->addon_type);
                add_opt_str(detail, "contentId", r0->content_id);
                copy_opt_field(detail, first, "requirements");
                copy_opt_field(detail, first, "contents");
            } else {
                cJSON_AddNumberToObject(detail, "addonCount", (double)addon_count);
            }
            size_t nc = 0, ni = 0;
            bool ok = true;
            for (size_t i = 0; i < count; i++) {
                cJSON *e = cJSON_Duplicate(entries[i], true);
                if (!e) { ok = false; break; }
                cJSON_DeleteItemFromObjectCaseSensitive(e, "url");
                cJSON_DeleteItemFromObjectCaseSensitive(e, "browserUrl");
                cJSON_AddBoolToObject(e, "browserAvailable", provider_browser_supported(releases[i]));
                cJSON_AddBoolToObject(e, "directAvailable", provider_url_supported(releases[i]));
                firmware_describe(e, orbit.firmware);
                if (cJSON_GetObjectItemCaseSensitive(e, "firmwareIssue")) incompat[ni++] = e;
                else compat[nc++] = e;
            }
            if (!ok) {
                for (size_t i = 0; i < nc; i++) cJSON_Delete(compat[i]);
                for (size_t i = 0; i < ni; i++) cJSON_Delete(incompat[i]);
                cJSON_Delete(detail);
                detail = NULL;
                status = 503;
            } else {
                for (size_t i = 0; i < nc; i++) cJSON_AddItemToArray(rels, compat[i]);
                for (size_t i = 0; i < ni; i++) cJSON_AddItemToArray(rels, incompat[i]);
                status = 200;
            }
            free(compat);
            free(incompat);
        }
    }
    free(entries);
    free(releases);
    pthread_mutex_unlock(&orbit.mutex);

    if (!detail) {
        if (http_status) *http_status = status;
        return NULL;
    }
    char *text = cJSON_PrintUnformatted(detail);
    cJSON_Delete(detail);
    CatalogBody *plain = text ? body_new((unsigned char *)text, strlen(text)) : NULL;
    if (!plain) {
        if (http_status) *http_status = 503;
        return NULL;
    }
    if (http_status) *http_status = 200;
    if (!want_gzip) return plain;
    CatalogBody *packed = compress_body(plain);
    if (!packed) {
        if (gzip) *gzip = false;
        return plain;
    }
    catalog_body_release(plain);
    return packed;
}

size_t catalog_view_discover_covers(char urls[][2][2048], size_t max_games) {
    if (!urls || !max_games) return 0;
    size_t written = 0;
    pthread_mutex_lock(&orbit.mutex);
    GameGroup *groups = NULL;
    size_t count = 0;
    size_t *order = NULL;
    size_t n_order = 0;
    if (!collect_groups_locked(&groups, &count) &&
        !select_discover_order(groups, count, &order, &n_order)) {
        for (size_t i = 0; i < n_order && written < max_games; i++) {
            const cJSON *first = groups[order[i]].first;
            const char *cover = json_text(first, "cover");
            const char *fb = json_text(first, "coverFallback");
            if (strncmp(cover, "https://", 8) || strlen(cover) >= 2048) continue;
            copy_text(urls[written][0], 2048, cover);
            if (!strncmp(fb, "https://", 8) && strlen(fb) < 2048 && strcmp(fb, cover))
                copy_text(urls[written][1], 2048, fb);
            else
                urls[written][1][0] = 0;
            written++;
        }
    }
    free(order);
    free_groups(groups, count);
    pthread_mutex_unlock(&orbit.mutex);
    return written;
}

void catalog_view_prewarm(void) {
    static const CatalogViewKind order[] = {
        CATALOG_VIEW_BOOTSTRAP,
        CATALOG_VIEW_INDEX,
        CATALOG_VIEW_GAMES,
    };
    for (int pass = 0; pass < 2; pass++) {
        ViewKey before, after;
        pthread_mutex_lock(&orbit.mutex);
        key_locked(&before);
        pthread_mutex_unlock(&orbit.mutex);
        for (size_t i = 0; i < sizeof order / sizeof order[0]; i++) {
            if (atomic_load(&prewarm_stop) || orbit_is_stopping()) return;
            bool gz = true;
            CatalogBody *body = catalog_view_get_kind(order[i], &gz, NULL, 0);
            catalog_body_release(body);
        }
        pthread_mutex_lock(&orbit.mutex);
        key_locked(&after);
        pthread_mutex_unlock(&orbit.mutex);
        if (same_key(&before, &after)) break;
    }
}

static void *prewarm_worker(void *unused) {
    (void)unused;
    catalog_view_prewarm();
    return NULL;
}

void catalog_view_prewarm_start(void) {
    pthread_mutex_lock(&prewarm_mutex);
    if (prewarm_started) {
        pthread_mutex_unlock(&prewarm_mutex);
        return;
    }
    atomic_store(&prewarm_stop, false);
    pthread_attr_t attr;
    if (!pthread_attr_init(&attr)) {
        int rc = pthread_attr_setstacksize(&attr, ORBIT_THREAD_STACK);
        if (!rc) rc = pthread_create(&prewarm_thread, &attr, prewarm_worker, NULL);
        if (!rc) prewarm_started = true;
        pthread_attr_destroy(&attr);
    }
    pthread_mutex_unlock(&prewarm_mutex);
}

void catalog_view_clear(void) {
    atomic_store(&prewarm_stop, true);
    pthread_mutex_lock(&prewarm_mutex);
    bool join = prewarm_started;
    pthread_t t = prewarm_thread;
    prewarm_started = false;
    pthread_mutex_unlock(&prewarm_mutex);
    if (join) pthread_join(t, NULL);

    pthread_mutex_lock(&view_mutex);
    for (size_t i = 0; i < sizeof views / sizeof views[0]; i++) {
        catalog_body_release(views[i].plain);
        catalog_body_release(views[i].gzip);
        views[i] = (View){0};
    }
    pthread_mutex_unlock(&view_mutex);
}
