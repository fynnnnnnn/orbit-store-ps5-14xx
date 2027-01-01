/* A fixed metadata feed updates the catalogue independently of the application ELF. */
#include "catalog.h"
#include "catalog_crypto.h"
#include "catalog_view.h"
#include "ca.h"
#include "orbit.h"
#include "homebrew.h"
#include "links.h"
#include <ctype.h>
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <openssl/crypto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

/* v8 keeps add-ons separate from the unchanged base-game catalogue response. */
#define CATALOG_URL "https://raw.githubusercontent.com/S0niSucks/orbit-store-ps5/main/catalogue-v8.enc"
#define CATALOG_FEED_VERSION 8
#define CATALOG_LIMIT (CATALOG_SEAL_LIMIT + CATALOG_SEAL_OVERHEAD)
#define CHECK_INTERVAL (6 * 60 * 60)
static struct {
    pthread_cond_t changed;
    pthread_t thread;
    bool started, stop, pending, busy, cached;
    unsigned feed_version;
    size_t game_count, addon_count;
    time_t checked, updated, check_after, next_check;
    char error[256];
} refresh = {.changed = PTHREAD_COND_INITIALIZER}; /* Protected by orbit.mutex. */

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

/* Feed generations have different compatible rows at the same global revision.
 * Missing metadata is allowed only for caches written by older applications. */
static bool feed_version(const cJSON *feed, bool cache, unsigned *version) {
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(feed, "feedVersion");
    if (!value && cache) { *version = 0; return true; }
    if (!cJSON_IsNumber(value) || !isfinite(value->valuedouble) ||
        value->valuedouble < 1 || value->valuedouble > CATALOG_FEED_VERSION ||
        floor(value->valuedouble) != value->valuedouble ||
        (!cache && value->valuedouble != CATALOG_FEED_VERSION)) return false;
    *version = (unsigned)value->valuedouble;
    return true;
}

static bool text_field(const cJSON *o, const char *key, char *out, size_t cap, bool required) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    if (!required && (!v || cJSON_IsNull(v))) {
        out[0] = 0;
        return true;
    }
    if (!cJSON_IsString(v) || strlen(v->valuestring) >= cap || (required && !*v->valuestring))
        return false;
    for (const unsigned char *p = (const void *)v->valuestring; *p; p++)
        if (*p < 32 || *p == 127)
            return false;
    copy_text(out, cap, v->valuestring);
    return true;
}
/* Optional display metadata in the existing v8 rows; never a download path. */
static bool insights_valid(const cJSON *entry, const char *platform) {
    const cJSON *meta=cJSON_GetObjectItemCaseSensitive(entry,"insights");if(!meta || cJSON_IsNull(meta))return true;
    if(!cJSON_IsObject(meta))return false;
    const char *names[]={"metacritic","howLongToBeat"};
    for(unsigned i=0;i<2;++i){
        const cJSON *r=cJSON_GetObjectItemCaseSensitive(meta,names[i]);if(!r)continue;
        const char *url=json_text(r,"url"),*date=json_text(r,"checkedAt");
        if(!cJSON_IsObject(r) || strlen(url)>512 || strlen(date)!=10 || date[4]!='-' || date[7]!='-')return false;
        const char *base=i?"https://howlongtobeat.com/game/":"https://www.metacritic.com/game/";
        const char *other=i?"https://www.howlongtobeat.com/game/":"https://metacritic.com/game/";
        if((strncmp(url,base,strlen(base)) && strncmp(url,other,strlen(other))) || strpbrk(url,"?#\\\r\n"))return false;
        if(!i){const cJSON *score=cJSON_GetObjectItemCaseSensitive(r,"score");if(!cJSON_IsNumber(score)||!isfinite(score->valuedouble)||score->valuedouble<0||score->valuedouble>100||floor(score->valuedouble)!=score->valuedouble||strcmp(json_text(r,"platform"),platform))return false;}
        else {const char *times[]={"mainMinutes","extrasMinutes","completionistMinutes"};int known=0,last=0;
            if(!*json_text(r,"edition") || strlen(json_text(r,"edition"))>128)return false;
            for(unsigned j=0;j<3;++j){const cJSON *v=cJSON_GetObjectItemCaseSensitive(r,times[j]);if(!v||cJSON_IsNull(v))continue;
                if(!cJSON_IsNumber(v)||!isfinite(v->valuedouble)||v->valuedouble<1||v->valuedouble>600000||floor(v->valuedouble)!=v->valuedouble||v->valuedouble<last)return false;
                last=v->valueint;known++;}if(!known)return false;}
    }
    return true;
}
static bool identifier(const char *id) {
    if (!*id)
        return false;
    for (; *id; id++)
        if (!isalnum((unsigned char)*id) && *id != '-' && *id != '_' && *id != '.')
            return false;
    return true;
}
/* Display and installation context is never a transfer path or proof of compatibility. */
int release_context_parse(const cJSON *x, Release *r) {
    if (!x || cJSON_IsNull(x)) return 0;
    if (!cJSON_IsObject(x)) return -1;
#define FIELD(k, f) if (!text_field(x, k, r->f, sizeof r->f, false)) return -1
    FIELD("title", title); FIELD("titleId", title_id); FIELD("platform", platform);
    FIELD("gameId", game_id); FIELD("format", format);
    FIELD("contentFormat", content_format);
    FIELD("assetCompression", asset_compression);
    FIELD("addonId", addon_id); FIELD("baseGameId", base_game_id);
    FIELD("baseGameTitle", base_title); FIELD("addonType", addon_type); FIELD("contentId", content_id);
#undef FIELD
    const cJSON *requirements = cJSON_GetObjectItemCaseSensitive(x, "requirements");
    if (r->addon_id[0]) {
        if (!identifier(r->addon_id) || strcmp(r->addon_id, r->game_id) ||
            !identifier(r->base_game_id) || !strcmp(r->base_game_id, r->game_id) || !r->base_title[0] ||
            (strcmp(r->addon_type, "expansion") && strcmp(r->addon_type, "content-pack") &&
             strcmp(r->addon_type, "activation") && strcmp(r->addon_type, "bundle")) ||
            (strcmp(r->format, "PKG") && strcmp(r->format, "FPKG") && strcmp(r->format, "Unknown")) ||
            !cJSON_IsObject(requirements)) return -1;
        if (r->content_id[0]) {
            if ((strlen(r->content_id) < 21 || strlen(r->content_id) > 36) || r->content_id[6] != '-' || r->content_id[16] != '_' ||
                r->content_id[19] != '-' || strncmp(r->content_id + 7, r->title_id, 9)) return -1;
            for (const char *p = r->content_id; *p; p++)
                if (!(*p >= 'A' && *p <= 'Z') && !isdigit((unsigned char)*p) && *p != '_' && *p != '-') return -1;
        }
        const cJSON *tids = cJSON_GetObjectItemCaseSensitive(requirements, "titleIds");
        const cJSON *tid = cJSON_GetArrayItem(tids, 0);
        char edition[256], minimum[32], notes[1024];
        if (!cJSON_IsArray(tids) || cJSON_GetArraySize(tids) != 1 || !cJSON_IsString(tid) ||
            strcmp(tid->valuestring, r->title_id) ||
            !text_field(requirements, "edition", edition, sizeof edition, false) ||
            !text_field(requirements, "minimumVersion", minimum, sizeof minimum, false) ||
            !text_field(requirements, "notes", notes, sizeof notes, false)) return -1;
        char *encoded = cJSON_PrintUnformatted(requirements);
        if (!encoded) return -1;
        bool fits = strlen(encoded) < sizeof r->requirements;
        if (fits) copy_text(r->requirements, sizeof r->requirements, encoded);
        free(encoded);
        if (!fits) return -1;
    } else if (r->base_game_id[0] || r->base_title[0] || r->addon_type[0] || r->content_id[0] || requirements) return -1;
    return 0;
}
cJSON *release_context_json(const Release *r) {
    cJSON *o = cJSON_CreateObject();
#define FIELD(k, f) cJSON_AddStringToObject(o, k, r->f)
    FIELD("title", title); FIELD("titleId", title_id); FIELD("platform", platform);
    FIELD("gameId", game_id); FIELD("format", format);
    if (r->content_format[0]) { FIELD("contentFormat", content_format); }
    if (r->asset_compression[0]) { FIELD("assetCompression", asset_compression); }
    if (r->addon_id[0]) {
        FIELD("addonId", addon_id); FIELD("baseGameId", base_game_id); FIELD("baseGameTitle", base_title);
        FIELD("addonType", addon_type); FIELD("contentId", content_id);
        cJSON_AddItemToObject(o, "requirements", cJSON_Parse(r->requirements));
    }
#undef FIELD
    return o;
}
int release_parse(const cJSON *x, Release *r, bool diagnostic) {
    memset(r, 0, sizeof *r);
    if (!cJSON_IsObject(x))
        return -1;
#define FIELD(k, f, required) if (!text_field(x, k, r->f, sizeof r->f, required)) return -1
    FIELD("id", id, true);
    FIELD("title", title, true);
    FIELD("titleId", title_id, false);
    FIELD("platform", platform, false);
    FIELD("gameId", game_id, false);
    FIELD("filename", filename, true);
    FIELD("url", url, true);
    FIELD("sha256", sha256, false);
    FIELD("sourceId", source, false);
    FIELD("format", format, false);
    FIELD("contentFormat", content_format, false);
    FIELD("assetCompression", asset_compression, false);
    FIELD("browserUrl", browser_url, false);
    FIELD("compression", compression, false);
    FIELD("archivePassword", archive_password, false);
    FIELD("addonId", addon_id, false);
    FIELD("baseGameId", base_game_id, false);
    FIELD("baseGameTitle", base_title, false);
    FIELD("addonType", addon_type, false);
    FIELD("contentId", content_id, false);
#undef FIELD
    const cJSON *size = cJSON_GetObjectItemCaseSensitive(x, "sizeBytes");
    if (!identifier(r->id) || !cJSON_IsNumber(size) || !isfinite(size->valuedouble) ||
        size->valuedouble < 1 || size->valuedouble > 9007199254740991.0 ||
        floor(size->valuedouble) != size->valuedouble || strchr(r->filename, '/') ||
        strchr(r->filename, '\\') || strstr(r->filename, ".."))
        return -1;
    r->size = (int64_t)size->valuedouble;
    /* A download from a link the user pasted: only ever from the saved queue. */
    if (!strcmp(r->source, "link")) {
        const cJSON *contents = cJSON_GetObjectItemCaseSensitive(x, "archiveContents");
        const cJSON *extracted = cJSON_GetObjectItemCaseSensitive(x, "extractedBytes");
        r->archive_unverified = cJSON_IsString(contents) && !strcmp(contents->valuestring, "unverified");
        if ((contents && !r->archive_unverified) || (extracted && !cJSON_IsNull(extracted)) ||
            cJSON_GetObjectItemCaseSensitive(x, "requirements")) return -1;
        return diagnostic && link_release_valid(r) ? 0 : -1;
    }
    /* A community homebrew release from prosperostore.net: only ever from the saved queue. */
    if (!strcmp(r->source, "homebrew")) {
        const cJSON *contents = cJSON_GetObjectItemCaseSensitive(x, "archiveContents");
        const cJSON *extracted = cJSON_GetObjectItemCaseSensitive(x, "extractedBytes");
        r->archive_unverified = cJSON_IsString(contents) && !strcmp(contents->valuestring, "unverified");
        if ((contents && !r->archive_unverified) || (extracted && !cJSON_IsNull(extracted)) ||
            cJSON_GetObjectItemCaseSensitive(x, "requirements")) return -1;
        return diagnostic && homebrew_release_valid(r) ? 0 : -1;
    }
    if (*r->sha256) {
        if (strlen(r->sha256) != 64)
            return -1;
        for (const char *p = r->sha256; *p; p++)
            if (!isxdigit((unsigned char)*p))
                return -1;
    }
    /* A compressed option names its archive type and the total size of the
     * files inside, which space checks reserve alongside the archive. */
    const cJSON *contents = cJSON_GetObjectItemCaseSensitive(x, "archiveContents");
    r->archive_unverified = cJSON_IsString(contents) && !strcmp(contents->valuestring, "unverified");
    if ((contents && !r->archive_unverified) ||
        (r->archive_unverified != !strcmp(r->format, "Unknown")) ||
        (r->archive_unverified && !*r->compression)) return -1;
    if (r->content_format[0] && (strcmp(r->content_format, "LZ4") ||
        strncmp(r->title_id, "PPSA", 4) || r->addon_id[0] || !r->compression[0] ||
        (strcmp(r->format, "Unknown") && strcmp(r->format, "Game folder")))) return -1;
    /* Older v8 readers ignore this additive field and keep the game-folder
     * identity. Extending contentFormat would make those readers reject feeds. */
    if (r->asset_compression[0] && (strcmp(r->asset_compression, "ZSTD") ||
        r->content_format[0] || strncmp(r->title_id, "PPSA", 4) || r->addon_id[0] ||
        !r->compression[0] || (strcmp(r->format, "Unknown") && strcmp(r->format, "Game folder")))) return -1;
    const cJSON *extracted = cJSON_GetObjectItemCaseSensitive(x, "extractedBytes");
    if (*r->compression) {
        const char *suffix = !strcmp(r->compression, "zip") ? ".zip"
                             : !strcmp(r->compression, "7z") ? ".7z"
                             : !strcmp(r->compression, "rar") ? ".rar" : NULL;
        size_t length = strlen(r->filename), k = suffix ? strlen(suffix) : 0;
        /* Preserve a provider's .7z name when the actual decoder is RAR.
         * Extraction continues to require RAR data. */
        if (suffix && !strcmp(r->compression, "rar") && length > 3 &&
            !strcasecmp(r->filename + length - 3, ".7z")) {
            suffix = ".7z";
            k = 3;
        }
        if (!suffix || length <= k || strcasecmp(r->filename + length - k, suffix) ||
            (r->archive_unverified ? extracted && !cJSON_IsNull(extracted) :
             !cJSON_IsNumber(extracted) || !isfinite(extracted->valuedouble) ||
             extracted->valuedouble < 1 || extracted->valuedouble > 9007199254740991.0 ||
             floor(extracted->valuedouble) != extracted->valuedouble))
            return -1;
        r->extracted_size = r->archive_unverified ? 0 : (int64_t)extracted->valuedouble;
    } else if ((extracted && !cJSON_IsNull(extracted)) || *r->archive_password)
        return -1;
    if (!strcmp(r->id, "orbit-network-check"))
        return diagnostic && r->size == 1084 &&
            !strcmp(r->filename, "Orbit-connection-test.txt") &&
            !strcmp(r->url, "https://raw.githubusercontent.com/DaveGamble/cJSON/v1.7.19/LICENSE") &&
            !strcmp(r->sha256, "a36dda207c36db5818729c54e7ad4e8b0c6fba847491ba64f372c1a2037b6d5c") ? 0 : -1;
    if (!identifier(r->game_id) || !*r->title_id ||
        (strcmp(r->format, "FFPFSC") && strcmp(r->format, "exFAT") && strcmp(r->format, "FPKG") && strcmp(r->format, "PKG") &&
         ((strcmp(r->format, "Game folder") || !r->compression[0]) && !r->archive_unverified)))
        return -1;
    if (strlen(r->title_id) != 9 ||
        (strncmp(r->title_id, "PPSA", 4) && strncmp(r->title_id, "CUSA", 4))) return -1;
    for (int k = 4; k < 9; k++) if (!isdigit((unsigned char)r->title_id[k])) return -1;
    const char *platform = !strncmp(r->title_id, "CUSA", 4) ? "ps4" : "ps5";
    if ((*r->platform && strcmp(r->platform, platform)) ||
        (!strcmp(platform, "ps4") && strcmp(r->format, "FPKG") && strcmp(r->format, "PKG") && !r->archive_unverified) ||
        (!strcmp(platform, "ps5") && !strcmp(r->format, "PKG") && !r->addon_id[0])) return -1;
    copy_text(r->platform, sizeof r->platform, platform);
    if (release_context_parse(x, r)) return -1;
    const char *prefixes[] = {"PPSA", "CUSA"};
    for (size_t k = 0; k < 2; k++)
        for (const char *p = strstr(r->filename, prefixes[k]); p; p = strstr(p + 4, prefixes[k]))
            if (strncmp(p, r->title_id, 9) || isdigit((unsigned char)p[9])) return -1;
#ifdef ORBIT_TEST
    if (provider_supported(r)) return 0;
#endif
    return (provider_url_supported(r) || provider_browser_supported(r)) &&
        (!r->browser_url[0] || provider_browser_supported(r)) ? 0 : -1;
}
cJSON *release_json(const Release *r) {
    cJSON *o = cJSON_CreateObject();
#define FIELD(k, f) cJSON_AddStringToObject(o, k, r->f)
    FIELD("id", id); FIELD("title", title); FIELD("titleId", title_id);
    FIELD("gameId", game_id); FIELD("filename", filename); FIELD("url", url);
    FIELD("platform", platform);
    FIELD("sha256", sha256); FIELD("sourceId", source); FIELD("format", format);
    if (r->content_format[0]) { FIELD("contentFormat", content_format); }
    if (r->asset_compression[0]) { FIELD("assetCompression", asset_compression); }
    if (r->addon_id[0]) {
        FIELD("addonId", addon_id); FIELD("baseGameId", base_game_id);
        FIELD("baseGameTitle", base_title); FIELD("addonType", addon_type);
        if (r->content_id[0]) { FIELD("contentId", content_id); }
        cJSON_AddItemToObject(o, "requirements", cJSON_Parse(r->requirements));
    }
    if (r->browser_url[0]) { FIELD("browserUrl", browser_url); }
    if (r->compression[0]) {
        FIELD("compression", compression);
        if (r->archive_password[0]) { FIELD("archivePassword", archive_password); }
        if (r->archive_unverified) cJSON_AddStringToObject(o, "archiveContents", "unverified");
        else cJSON_AddNumberToObject(o, "extractedBytes", (double)r->extracted_size);
    }
#undef FIELD
    cJSON_AddNumberToObject(o, "sizeBytes", (double)r->size);
    return o;
}
void release_download_title(const Release *r, char *out, size_t cap) {
    if (r->addon_id[0]) snprintf(out, cap, "%s · %s · DLC", r->base_title, r->title);
    else copy_text(out, cap, r->title);
}
static Release *parse_entries(cJSON *entries, size_t *count, size_t *game_count, size_t *addon_count) {
    if (!cJSON_IsArray(entries) || cJSON_GetArraySize(entries) < 1 ||
        cJSON_GetArraySize(entries) > ORBIT_MAX_RELEASES)
        return NULL;
    size_t n = (size_t)cJSON_GetArraySize(entries);
    size_t cap = map_capacity(n), mask = cap - 1;
    Release *releases = calloc(n + 1, sizeof *releases);
    size_t *id_slots = calloc(cap, sizeof *id_slots);
    size_t *game_slots = calloc(cap, sizeof *game_slots);
    if (!releases || !id_slots || !game_slots)
        goto invalid;
    cJSON *entry;
    size_t i = 0, games = 0, addons = 0;
    cJSON_ArrayForEach(entry, entries) {
        char cover[2048], hero[2048];
        if (release_parse(entry, &releases[i], false) ||
            !text_field(entry, "cover", cover, sizeof cover, true) || strncmp(cover, "https://", 8) ||
            !text_field(entry, "hero", hero, sizeof hero, true) || strncmp(hero, "https://", 8))
            goto invalid;
        const char *fallbacks[] = {"coverFallback", "heroFallback"};
        for (size_t k = 0; k < sizeof fallbacks / sizeof fallbacks[0]; k++) {
            char url[2048];
            if (!text_field(entry, fallbacks[k], url, sizeof url, false) ||
                (*url && strncmp(url, "https://", 8)))
                goto invalid;
        }
        if (!insights_valid(entry,releases[i].platform)) goto invalid;
        const char *optional[] = {"genre", "tagline", "description", "publisher", "releaseDate", "version", "addedAt", "notes"};
        for (size_t k = 0; k < sizeof optional / sizeof optional[0]; k++) {
            const cJSON *value = cJSON_GetObjectItemCaseSensitive(entry, optional[k]);
            if (value && !cJSON_IsNull(value) &&
                (!cJSON_IsString(value) || strlen(value->valuestring) > 16384))
                goto invalid;
        }
        const cJSON *rank = cJSON_GetObjectItemCaseSensitive(entry, "newOnOrbitRank");
        if (rank && !cJSON_IsNull(rank) &&
            (!cJSON_IsNumber(rank) || rank->valuedouble < 1 || rank->valuedouble > 100 ||
             rank->valuedouble != rank->valueint))
            goto invalid;
        /* Browse's tags: up to eight short ids. Ones this build has no label for are kept
         * and ignored by the apps, so a newer catalogue's tags never break it. */
        const cJSON *tags = cJSON_GetObjectItemCaseSensitive(entry, "tags"), *tag;
        if (tags && !cJSON_IsNull(tags)) {
            if (!cJSON_IsArray(tags) || cJSON_GetArraySize(tags) > 8) goto invalid;
            cJSON_ArrayForEach(tag, tags) {
                size_t tag_len = cJSON_IsString(tag) ? strlen(tag->valuestring) : 0;
                if (!tag_len || tag_len > 32 || strspn(tag->valuestring, "abcdefghijklmnopqrstuvwxyz0123456789-") != tag_len) goto invalid;
            }
        }
        char provider[128], layout[16];
        if (!text_field(entry, "provider", provider, sizeof provider, true) ||
            !text_field(entry, "artworkLayout", layout, sizeof layout, true) ||
            (strcmp(layout, "wide") && strcmp(layout, "ambient")))
            goto invalid;
        size_t pos = (size_t)(hash_text(releases[i].id) & mask);
        while (id_slots[pos]) {
            if (!strcmp(releases[id_slots[pos] - 1].id, releases[i].id))
                goto invalid;
            pos = (pos + 1) & mask;
        }
        id_slots[pos] = i + 1;
        if (*releases[i].game_id) {
            pos = (size_t)(hash_text(releases[i].game_id) & mask);
            bool seen = false;
            while (game_slots[pos]) {
                const Release *prior = &releases[game_slots[pos] - 1];
                if (!strcmp(prior->game_id, releases[i].game_id)) {
                    if (strcmp(prior->platform, releases[i].platform))
                        goto invalid;
                    seen = true;
                    break;
                }
                pos = (pos + 1) & mask;
            }
            if (!seen) {
                game_slots[pos] = i + 1;
                if (releases[i].addon_id[0]) addons++;
                else games++;
            }
        }
        i++;
    }
    free(id_slots);
    free(game_slots);
    Release *test = &releases[n];
    copy_text(test->id, sizeof test->id, "orbit-network-check");
    copy_text(test->title, sizeof test->title, "Orbit connection test");
    copy_text(test->filename, sizeof test->filename, "Orbit-connection-test.txt");
    copy_text(test->url, sizeof test->url, "https://raw.githubusercontent.com/DaveGamble/cJSON/v1.7.19/LICENSE");
    copy_text(test->sha256, sizeof test->sha256, "a36dda207c36db5818729c54e7ad4e8b0c6fba847491ba64f372c1a2037b6d5c");
    test->size = 1084;
    *count = n + 1;
    *game_count = games;
    *addon_count = addons;
    return releases;
invalid:
    free(id_slots);
    free(game_slots);
    free(releases);
    return NULL;
}
static Release *parse_feed_entries(cJSON *entries, cJSON *addons, size_t *count,
                                   size_t *game_count, size_t *addon_count) {
    if (!cJSON_IsArray(entries) || !cJSON_IsArray(addons)) return NULL;
    int entry_size = cJSON_GetArraySize(entries), addon_size = cJSON_GetArraySize(addons);
    if (entry_size < 0 || addon_size < 0 ||
        (size_t)entry_size + (size_t)addon_size > ORBIT_MAX_RELEASES) return NULL;
    size_t en = (size_t)entry_size, an = (size_t)addon_size;
    size_t ecap = map_capacity(en), emask = ecap - 1;
    size_t acap = an ? map_capacity(an) : 0, amask = acap ? acap - 1 : 0;
    cJSON *combined = cJSON_Duplicate(entries, true), *entry;
    const cJSON **entry_items = en ? malloc(en * sizeof *entry_items) : NULL;
    size_t *ehead = calloc(ecap, sizeof *ehead);
    size_t *enext = en ? calloc(en, sizeof *enext) : NULL;
    const cJSON **aid_slots = an ? calloc(acap, sizeof *aid_slots) : NULL;
    const cJSON **cid_slots = an ? calloc(acap, sizeof *cid_slots) : NULL;
    if (!combined || !ehead || (en && (!entry_items || !enext)) ||
        (an && (!aid_slots || !cid_slots))) goto invalid;
    size_t idx = 0;
    cJSON_ArrayForEach(entry, entries) {
        if (*json_text(entry, "addonId")) goto invalid;
        entry_items[idx] = entry;
        size_t bucket = (size_t)(hash_text(json_text(entry, "gameId")) & emask);
        enext[idx] = ehead[bucket];
        ehead[bucket] = idx + 1;
        idx++;
    }
    cJSON_ArrayForEach(entry, addons) {
        const char *aid = json_text(entry, "addonId"), *base = json_text(entry, "baseGameId");
        const char *base_title = json_text(entry, "baseGameTitle");
        const char *platform = json_text(entry, "platform"), *cid = json_text(entry, "contentId");
        bool found = false;
        if (!*aid || strcmp(aid, json_text(entry, "gameId"))) goto invalid;
        for (size_t cur = ehead[hash_text(aid) & emask]; cur; cur = enext[cur - 1])
            if (!strcmp(json_text(entry_items[cur - 1], "gameId"), aid)) goto invalid;
        for (size_t cur = ehead[hash_text(base) & emask]; cur; cur = enext[cur - 1]) {
            const cJSON *game = entry_items[cur - 1];
            if (!strcmp(json_text(game, "gameId"), base) &&
                !strcmp(json_text(game, "title"), base_title) &&
                !strcmp(json_text(game, "platform"), platform)) {
                found = true;
                break;
            }
        }
        const cJSON *contents = cJSON_GetObjectItemCaseSensitive(entry, "contents");
        if (!found || !cJSON_IsArray(contents) || cJSON_GetArraySize(contents) < 1 || cJSON_GetArraySize(contents) > 128) goto invalid;
        const cJSON *item;
        cJSON_ArrayForEach(item, contents)
            if (!cJSON_IsString(item) || !*item->valuestring || strlen(item->valuestring) >= 256) goto invalid;
        size_t pos = (size_t)(hash_text(aid) & amask);
        while (aid_slots[pos]) {
            const cJSON *prior = aid_slots[pos];
            if (!strcmp(json_text(prior, "addonId"), aid)) {
                const char *keys[] = {"baseGameId", "baseGameTitle", "title", "addonType"};
                for (size_t k = 0; k < sizeof keys / sizeof keys[0]; k++)
                    if (strcmp(json_text(prior, keys[k]), json_text(entry, keys[k]))) goto invalid;
                break;
            }
            pos = (pos + 1) & amask;
        }
        if (!aid_slots[pos]) aid_slots[pos] = entry;
        if (*cid) {
            pos = (size_t)(hash_text(cid) & amask);
            while (cid_slots[pos]) {
                const cJSON *prior = cid_slots[pos];
                if (!strcmp(json_text(prior, "contentId"), cid)) {
                    if (strcmp(json_text(prior, "addonId"), aid)) goto invalid;
                    break;
                }
                pos = (pos + 1) & amask;
            }
            if (!cid_slots[pos]) cid_slots[pos] = entry;
        }
        cJSON *copy = cJSON_Duplicate(entry, true);
        if (!copy || !cJSON_AddItemToArray(combined, copy)) { cJSON_Delete(copy); goto invalid; }
    }
    free(entry_items);
    free(ehead);
    free(enext);
    free(aid_slots);
    free(cid_slots);
    Release *result = parse_entries(combined, count, game_count, addon_count);
    cJSON_Delete(combined);
    return result;
invalid:
    free(entry_items);
    free(ehead);
    free(enext);
    free(aid_slots);
    free(cid_slots);
    cJSON_Delete(combined);
    return NULL;
}
/* tools/embed.py packs the bundled feed as a single gzip member. Older
 * builds embedded plain JSON. Bound the trailer size before allocating and
 * require zlib to validate the entire member, including CRC and length. */
static bool unpack_bundled_feed(unsigned char **data, size_t *length) {
    if (*length < 2 || (*data)[0] != 0x1f || (*data)[1] != 0x8b) return true;
    if (*length < 18 || *length > CATALOG_SEAL_LIMIT) return false;
    const unsigned char *tail = *data + *length - 4;
    uint32_t size = tail[0] | (uint32_t)tail[1] << 8 | (uint32_t)tail[2] << 16 | (uint32_t)tail[3] << 24;
    if (!size || size > CATALOG_SEAL_LIMIT) return false;
    unsigned char *out = malloc(size + 1);
    if (!out) return false;
    z_stream z = {.next_in = *data, .avail_in = (uInt)*length, .next_out = out, .avail_out = size + 1};
    bool ok = false;
    if (inflateInit2(&z, 15 + 16) == Z_OK) {
        ok = inflate(&z, Z_FINISH) == Z_STREAM_END && !z.avail_in && z.total_out == size;
        inflateEnd(&z);
    }
    if (!ok) {
        OPENSSL_cleanse(out, size + 1);
        free(out);
        return false;
    }
    out[size] = 0;
    OPENSSL_cleanse(*data, *length);
    free(*data);
    *data = out;
    *length = size;
    return true;
}
int catalog_init(void) {
    unsigned char *plain = NULL;
    size_t length = 0;
    if (catalog_open(catalog_data, sizeof catalog_data, CATALOG_PURPOSE_FEED, &plain, &length)) return -1;
    if (!unpack_bundled_feed(&plain, &length)) {
        OPENSSL_cleanse(plain, length);
        free(plain);
        return -1;
    }
    const char *end = NULL;
    cJSON *feed = cJSON_ParseWithLengthOpts((char *)plain, length + 1, &end, true);
    unsigned version = 0;
    bool valid = end == (char *)plain + length && json_int(feed, "schemaVersion") == 1 &&
                 json_int(feed, "revision") == catalog_revision && feed_version(feed, false, &version);
    OPENSSL_cleanse(plain, length);
    free(plain);
    cJSON *entries = cJSON_DetachItemFromObjectCaseSensitive(feed, "releases");
    cJSON *addons = cJSON_DetachItemFromObjectCaseSensitive(feed, "addons");
    cJSON_Delete(feed);
    size_t count = 0, games = 0, addon_games = 0;
    Release *releases = valid ? parse_feed_entries(entries, addons, &count, &games, &addon_games) : NULL;
    if (!releases) { cJSON_Delete(entries); cJSON_Delete(addons); return -1; }
    free(orbit.releases);
    orbit.catalog = entries;
    orbit.addons = addons;
    orbit.catalog_revision = catalog_revision;
    refresh.feed_version = version;
    refresh.game_count = games;
    refresh.addon_count = addon_games;
    orbit.releases = releases;
    orbit.release_count = count;
    catalog_replaced_locked(); /* Startup: no other thread runs yet. */
    return 0;
}
static int save_cache(const char *data, size_t length) {
    int fd = openat(orbit.state_fd, "catalogue.tmp", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0 && errno == EEXIST) {
        /* Remove only a leftover temporary regular file from our own interrupted write. */
        struct stat st;
        if (fstatat(orbit.state_fd, "catalogue.tmp", &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode) ||
            unlinkat(orbit.state_fd, "catalogue.tmp", 0))
            return -1;
        fd = openat(orbit.state_fd, "catalogue.tmp", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    }
    if (fd < 0)
        return -1;
    size_t position = 0;
    while (position < length) {
        ssize_t n = write(fd, data + position, length - position);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        position += (size_t)n;
    }
    int rc = position == length ? fsync(fd) : -1;
    if (close(fd)) rc = -1;
    if (!rc) rc = renameat(orbit.state_fd, "catalogue.tmp", orbit.state_fd, "catalogue.json");
    if (rc) unlinkat(orbit.state_fd, "catalogue.tmp", 0);
    else fsync(orbit.state_fd);
    return rc;
}
static int apply(const char *data, size_t length, bool cache, char *error, size_t cap) {
    unsigned char *plain = NULL, *migrated = NULL;
    size_t plain_length = 0, migrated_length = 0;
    bool legacy = false;
    if (catalog_open(data, length, CATALOG_PURPOSE_FEED, &plain, &plain_length)) {
        /* One-way migration of a local old cache only. Network plaintext and
         * broken/unknown encrypted envelopes never get a downgrade fallback. */
        size_t first = 0;
        while (first < length && isspace((unsigned char)data[first])) first++;
        if (!cache || first == length || data[first] != '{' || length > CATALOG_SEAL_LIMIT) {
            copy_text(error, cap, "The catalogue update is invalid. Your current catalogue is unchanged.");
            return -1;
        }
        plain = malloc(length + 1);
        if (!plain) return -1;
        memcpy(plain, data, length);
        plain[length] = 0;
        plain_length = length;
        legacy = true;
    }
    const char *end = NULL;
    cJSON *feed = cJSON_ParseWithLengthOpts((char *)plain, plain_length + 1, &end, true);
    const cJSON *schema = cJSON_GetObjectItemCaseSensitive(feed, "schemaVersion"),
                *rev = cJSON_GetObjectItemCaseSensitive(feed, "revision");
    cJSON *entries = cJSON_GetObjectItemCaseSensitive(feed, "releases");
    cJSON *addons = cJSON_GetObjectItemCaseSensitive(feed, "addons");
    /* Old local caches contain only games. They cannot supply add-on rows. */
    if (!addons && cache && json_int(feed, "feedVersion") < 8)
        addons = cJSON_AddArrayToObject(feed, "addons");
    size_t count = 0, games = 0, addon_games = 0;
    unsigned version = 0;
    Release *releases = NULL, *old_releases = NULL;
    if (!cJSON_IsObject(feed) || end != (char *)plain + plain_length || !cJSON_IsNumber(schema) || schema->valuedouble != 1 ||
        !cJSON_IsNumber(rev) || !isfinite(rev->valuedouble) || rev->valuedouble < 1 ||
        rev->valuedouble > 2147483647 || floor(rev->valuedouble) != rev->valuedouble ||
        !feed_version(feed, cache, &version) ||
        !(releases = parse_feed_entries(entries, addons, &count, &games, &addon_games))) {
        copy_text(error, cap, "The catalogue update is invalid. Your current catalogue is unchanged.");
        cJSON_Delete(feed);
        OPENSSL_cleanse(plain, plain_length);
        free(plain);
        return -1;
    }
    if (legacy && catalog_seal(plain, plain_length, CATALOG_PURPOSE_FEED, &migrated, &migrated_length)) {
        free(releases);
        cJSON_Delete(feed);
        OPENSSL_cleanse(plain, plain_length);
        free(plain);
        return -1;
    }
    OPENSSL_cleanse(plain, plain_length);
    free(plain);
    /* Encrypt even an older valid local cache: it may be kept for recovery,
     * but must not leave a plaintext catalogue beside the new app. */
    if (legacy && save_cache((char *)migrated, migrated_length)) {
        copy_text(error, cap, "Could not encrypt the saved catalogue.");
        free(migrated);
        free(releases);
        cJSON_Delete(feed);
        return -1;
    }
    unsigned revision = (unsigned)rev->valuedouble;
    int result = -1;
    pthread_mutex_lock(&orbit.mutex);
    if (revision < orbit.catalog_revision) {
        copy_text(error, cap, "An older catalogue was received. Keeping your newer catalogue.");
    } else if (revision == orbit.catalog_revision && cache && version < refresh.feed_version) {
        /* The bundle already has this revision for the new application. Do not
         * replace it with a smaller compatibility feed left by the old build. */
        result = 0;
    } else if (revision == orbit.catalog_revision &&
               !(!cache && version > refresh.feed_version)) {
        if (!cJSON_Compare(entries, orbit.catalog, true) || !cJSON_Compare(addons, orbit.addons, true))
            copy_text(error, cap, "The catalogue changed without a new revision. Keeping the saved copy.");
        else result = 0;
    } else if (orbit.stop || refresh.stop) {
        copy_text(error, cap, "Orbit is stopping. The catalogue was not changed.");
    } else if (!cache && (state_save_locked() || save_cache(data, length))) {
        /* Persist each job's original release before a catalogue can remove/change it. */
        copy_text(error, cap, "Could not save the catalogue. Your current catalogue is unchanged.");
    } else {
        cJSON_DetachItemViaPointer(feed, entries);
        cJSON_DetachItemViaPointer(feed, addons);
        cJSON_Delete(orbit.catalog);
        cJSON_Delete(orbit.addons);
        orbit.catalog = entries;
        orbit.addons = addons;
        old_releases = orbit.releases;
        orbit.releases = releases;
        releases = NULL;
        orbit.release_count = count;
        orbit.catalog_revision = revision;
        catalog_replaced_locked();
        refresh.feed_version = version;
        refresh.game_count = games;
        refresh.addon_count = addon_games;
        refresh.cached = true;
        refresh.updated = time(NULL);
        result = 0;
    }
    pthread_mutex_unlock(&orbit.mutex);
    free(old_releases);
    free(releases);
    free(migrated);
    cJSON_Delete(feed);
    return result;
}
void catalog_load_cache(void) {
    int fd = openat(orbit.state_fd, "catalogue.json", O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        if (errno != ENOENT) copy_text(refresh.error, sizeof refresh.error, "Saved catalogue could not be read. Using the bundled catalogue.");
        return;
    }
    struct stat st;
    char *data = NULL;
    size_t n = 0;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= CATALOG_LIMIT) {
        data = calloc((size_t)st.st_size + 1, 1);
        if (data) while (n < (size_t)st.st_size) {
            ssize_t got = read(fd, data + n, (size_t)st.st_size - n);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) break;
            n += (size_t)got;
        }
    }
    close(fd);
    if (!data || n != (size_t)st.st_size || apply(data, n, true, refresh.error, sizeof refresh.error))
        copy_text(refresh.error, sizeof refresh.error, "Saved catalogue could not be loaded. Using the bundled catalogue.");
    free(data);
}
static const char *feed_url(void) {
#ifdef ORBIT_TEST
    const char *url = getenv("ORBIT_TEST_CATALOG_URL");
    return url && !strncmp(url, "http://127.0.0.1:", 17) ? url : NULL;
#else
    return orbit.desktop ? NULL : CATALOG_URL;
#endif
}
static bool stopping(void) {
    pthread_mutex_lock(&orbit.mutex);
    bool stopped = refresh.stop || orbit.stop;
    pthread_mutex_unlock(&orbit.mutex);
    return stopped;
}
typedef struct { char *data; size_t size; time_t retry; } Buffer;
static size_t collect(char *data, size_t a, size_t b, void *context) {
    Buffer *buf = context;
    if (a && b > SIZE_MAX / a) return 0;
    size_t n = a * b;
    if (n > CATALOG_LIMIT - buf->size || stopping()) return 0;
    char *next = realloc(buf->data, buf->size + n + 1);
    if (!next) return 0;
    buf->data = next;
    memcpy(next + buf->size, data, n);
    buf->size += n;
    next[buf->size] = 0;
    return n;
}
static size_t headers(char *data, size_t a, size_t b, void *context) {
    Buffer *buf = context;
    size_t n = a * b;
    if (n > 12 && !strncasecmp(data, "Retry-After:", 12)) {
        char value[128];
        size_t len = n - 12 < sizeof value - 1 ? n - 12 : sizeof value - 1;
        memcpy(value, data + 12, len); value[len] = 0;
        char *end;
        long seconds = strtol(value, &end, 10);
        if (end == value) {
            time_t date = curl_getdate(value, NULL);
            seconds = date > time(NULL) ? date - time(NULL) : 0;
        }
        if (seconds > 7 * 86400) seconds = 7 * 86400;
        if (seconds > buf->retry) buf->retry = seconds;
    }
    return n;
}
static int progress(void *ctx, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d) {
    (void)ctx; (void)a; (void)b; (void)c; (void)d;
    return stopping();
}
static void check(void) {
    char error[256] = {0};
    Buffer buf = {0};
    CURL *curl = curl_easy_init();
    long status = 0;
    CURLcode code = CURLE_FAILED_INIT;
    if (curl) {
        struct curl_blob ca = {(void *)orbit_ca, sizeof orbit_ca - 1, CURL_BLOB_COPY};
        curl_easy_setopt(curl, CURLOPT_URL, feed_url());
        curl_easy_setopt(curl, CURLOPT_CAINFO_BLOB, &ca);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
#ifdef ORBIT_TEST
        curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http");
#else
        curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
#endif
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 8L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "Orbit-Store/" ORBIT_VERSION);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, collect);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, headers);
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &buf);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        code = curl_easy_perform(curl);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_cleanup(curl);
    }
    if (code == CURLE_OK && status == 200 && buf.data)
        apply(buf.data, buf.size, false, error, sizeof error);
    else
        snprintf(error, sizeof error, "Catalogue refresh failed (HTTP %ld). Using your current catalogue.", status);
    free(buf.data);
    pthread_mutex_lock(&orbit.mutex);
    refresh.checked = time(NULL);
    if (buf.retry > 60) refresh.check_after = refresh.checked + buf.retry;
    refresh.next_check = refresh.checked + CHECK_INTERVAL;
    if (refresh.next_check < refresh.check_after) refresh.next_check = refresh.check_after;
    copy_text(refresh.error, sizeof refresh.error, error);
    refresh.busy = false;
    pthread_mutex_unlock(&orbit.mutex);
}
static void *worker(void *unused) {
    (void)unused;
    pthread_mutex_lock(&orbit.mutex);
    while (!refresh.stop) {
        time_t now = time(NULL);
        if (refresh.pending || now >= refresh.next_check) {
            refresh.pending = false;
            refresh.busy = true;
            refresh.check_after = now + 60;
            pthread_mutex_unlock(&orbit.mutex);
            check();
            pthread_mutex_lock(&orbit.mutex);
        } else {
            struct timespec deadline = {.tv_sec = refresh.next_check};
            pthread_cond_timedwait(&refresh.changed, &orbit.mutex, &deadline);
        }
    }
    pthread_mutex_unlock(&orbit.mutex);
    return NULL;
}
int catalog_start(void) {
    if (!feed_url()) return 0;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr)) return -1;
    int rc = pthread_attr_setstacksize(&attr, ORBIT_THREAD_STACK);
    pthread_mutex_lock(&orbit.mutex);
    if (!rc) rc = pthread_create(&refresh.thread, &attr, worker, NULL);
    refresh.started = rc == 0;
    pthread_mutex_unlock(&orbit.mutex);
    pthread_attr_destroy(&attr);
    return rc ? -1 : 0;
}
void catalog_stop(void) {
    pthread_mutex_lock(&orbit.mutex);
    bool started = refresh.started;
    refresh.stop = true;
    pthread_cond_signal(&refresh.changed);
    pthread_mutex_unlock(&orbit.mutex);
    if (started) pthread_join(refresh.thread, NULL);
}
cJSON *catalog_status(void) {
    cJSON *o = cJSON_CreateObject();
    pthread_mutex_lock(&orbit.mutex);
    cJSON_AddBoolToObject(o, "available", refresh.started);
    cJSON_AddBoolToObject(o, "busy", refresh.busy || refresh.pending);
    cJSON_AddBoolToObject(o, "cached", refresh.cached);
    cJSON_AddNumberToObject(o, "revision", orbit.catalog_revision);
    cJSON_AddNumberToObject(o, "feedVersion", refresh.feed_version);
    cJSON_AddNumberToObject(o, "gameCount", (double)refresh.game_count);
    cJSON_AddNumberToObject(o, "addonCount", (double)refresh.addon_count);
    cJSON_AddNumberToObject(o, "checkedAt", (double)refresh.checked);
    cJSON_AddNumberToObject(o, "updatedAt", (double)refresh.updated);
    cJSON_AddNumberToObject(o, "checkAfter", (double)refresh.check_after);
    cJSON_AddNumberToObject(o, "nextCheck", (double)refresh.next_check);
    cJSON_AddStringToObject(o, "error", refresh.error);
    pthread_mutex_unlock(&orbit.mutex);
    return o;
}
int catalog_refresh(char *error, size_t cap) {
    int code = 202;
    pthread_mutex_lock(&orbit.mutex);
    if (!refresh.started || refresh.stop || orbit.stop) {
        code = 409; copy_text(error, cap, "Catalogue refresh is available while Orbit is running on your PS5.");
    } else if (refresh.busy || refresh.pending) {
        code = 409; copy_text(error, cap, "The catalogue is already refreshing.");
    } else if (time(NULL) < refresh.check_after) {
        code = 429; copy_text(error, cap, "Please wait before refreshing the catalogue again.");
    } else {
        refresh.pending = true;
        refresh.error[0] = 0;
        pthread_cond_signal(&refresh.changed);
    }
    pthread_mutex_unlock(&orbit.mutex);
    return code;
}
