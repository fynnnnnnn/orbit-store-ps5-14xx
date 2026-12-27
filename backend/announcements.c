/* Upstream announcements feed (which displayed the archived/sunset popup) is disabled in this
 * 14.00+ community fork. Any previously cached announcements.json in the state directory is
 * cleared on startup so stale notices never reappear. */
#define _POSIX_C_SOURCE 200809L
#include "orbit.h"
#include "announcements.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define MAX_FEED 65536
#define MAX_ANNOUNCEMENTS 10
#define MAX_LANGUAGES 32
#define TITLE_LIMIT 120
#define MESSAGE_LIMIT 600
static pthread_mutex_t announcements_lock = PTHREAD_MUTEX_INITIALIZER;
static bool cleared;

static bool text_ok(const cJSON *v, size_t limit, bool required) {
    if (!v) return !required;
    if (!cJSON_IsString(v)) return false;
    size_t n = strlen(v->valuestring);
    return (n || !required) && n <= limit && utf8_text(v->valuestring);
}
static bool id_ok(const char *s) {
    size_t n = strlen(s);
    if (!n || n > 64 || *s == '-') return false;
    for (; *s; s++)
        if (!islower((unsigned char)*s) && !isdigit((unsigned char)*s) && *s != '-') return false;
    return true;
}
static bool language_ok(const char *s) {
    size_t n = strlen(s), i = 0;
    while (i < n && islower((unsigned char)s[i])) i++;
    if (i < 2 || i > 3) return false;
    if (i == n) return true;
    if (s[i] != '-' || n - i - 1 < 2 || n - i - 1 > 4) return false;
    for (i++; i < n; i++)
        if (!isalpha((unsigned char)s[i])) return false;
    return true;
}
static bool when(const cJSON *v, time_t *out) {
    if (!cJSON_IsString(v)) return false;
    int y, mo, d, h = 0, mi = 0, s = 0, used = 0;
    const char *text = v->valuestring;
    size_t length = strlen(text);
    if (length != 10 && length != 20) return false;
    for (size_t i = 0; i < length; i++) {
        char expected = i == 4 || i == 7 ? '-' : i == 10 ? 'T' : i == 13 || i == 16 ? ':' : i == 19 ? 'Z' : 0;
        if (expected ? text[i] != expected : text[i] < '0' || text[i] > '9') return false;
    }
    if (sscanf(text, "%4d-%2d-%2d%n", &y, &mo, &d, &used) != 3 || used != 10) return false;
    if (text[10]) {
        int more = 0;
        if (sscanf(text + 10, "T%2d:%2d:%2dZ%n", &h, &mi, &s, &more) != 3 || more != 10 || text[20]) return false;
    }
    static const int month_days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    if (y < 2020 || y > 2200 || mo < 1 || mo > 12 || d < 1 || d > month_days[mo - 1] + (mo == 2 && leap) ||
        h > 23 || mi > 59 || s > 59)
        return false;
    int yy = y - (mo <= 2), era = yy / 400;
    unsigned yoe = (unsigned)(yy - era * 400), doy = (153u * (unsigned)(mo + (mo > 2 ? -3 : 9)) + 2) / 5 + (unsigned)d - 1;
    long days = (long)era * 146097 + (long)(yoe * 365 + yoe / 4 - yoe / 100 + doy) - 719468;
    *out = (time_t)(days * 86400L + h * 3600L + mi * 60L + s);
    return true;
}
static bool version_ok(const cJSON *v) {
    return !v || (cJSON_IsString(v) && strlen(v->valuestring) < 32 &&
                  orbit_version_compare(v->valuestring, v->valuestring) == 0);
}
static cJSON *texts(const cJSON *from) {
    const cJSON *title = cJSON_GetObjectItemCaseSensitive(from, "title"),
                *message = cJSON_GetObjectItemCaseSensitive(from, "message");
    if (!text_ok(title, TITLE_LIMIT, true) || !text_ok(message, MESSAGE_LIMIT, false)) return NULL;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "title", title->valuestring);
    if (message && *message->valuestring) cJSON_AddStringToObject(o, "message", message->valuestring);
    return o;
}
static cJSON *entry(const cJSON *in, time_t now, const char *version) {
    if (!cJSON_IsObject(in)) return NULL;
    const char *id = json_text(in, "id");
    const cJSON *starts = cJSON_GetObjectItemCaseSensitive(in, "startsAt"),
                *ends = cJSON_GetObjectItemCaseSensitive(in, "endsAt"),
                *min = cJSON_GetObjectItemCaseSensitive(in, "minVersion"),
                *max = cJSON_GetObjectItemCaseSensitive(in, "maxVersion"),
                *translations = cJSON_GetObjectItemCaseSensitive(in, "translations"), *t;
    time_t from = 0, until = 0;
    if (!id_ok(id) || (starts && !when(starts, &from)) || (ends && !when(ends, &until)) ||
        !version_ok(min) || !version_ok(max) || (translations && !cJSON_IsObject(translations)) ||
        cJSON_GetArraySize(translations) > MAX_LANGUAGES)
        return NULL;
    if ((starts && now < from) || (ends && now >= until) ||
        (min && orbit_version_compare(version, min->valuestring) < 0) ||
        (max && orbit_version_compare(version, max->valuestring) > 0))
        return NULL;
    cJSON *out = texts(in);
    if (!out) return NULL;
    cJSON_AddStringToObject(out, "id", id);
    cJSON *languages = NULL;
    cJSON_ArrayForEach(t, translations) {
        cJSON *text = language_ok(t->string) ? texts(t) : NULL;
        if (!text) continue;
        if (!languages) languages = cJSON_AddObjectToObject(out, "translations");
        cJSON_AddItemToObject(languages, t->string, text);
    }
    return out;
}
cJSON *announcements_parse(const char *json, time_t now, const char *version) {
    cJSON *list = cJSON_CreateArray();
    cJSON *feed = json && strlen(json) <= MAX_FEED ? cJSON_Parse(json) : NULL;
    const cJSON *items = cJSON_GetObjectItemCaseSensitive(feed, "announcements"), *item;
    if (!cJSON_IsArray(items)) items = NULL;
    cJSON_ArrayForEach(item, items) {
        if (cJSON_GetArraySize(list) >= MAX_ANNOUNCEMENTS) break;
        cJSON *one = entry(item, now, version), *seen;
        bool twice = false;
        cJSON_ArrayForEach(seen, list) twice |= one && !strcmp(json_text(seen, "id"), json_text(one, "id"));
        if (one && !twice) cJSON_AddItemToArray(list, one);
        else cJSON_Delete(one);
    }
    cJSON_Delete(feed);
    return list;
}
void announcements_stop(void) {}
cJSON *announcements_status(void) {
    pthread_mutex_lock(&announcements_lock);
    if (!cleared) {
        cleared = true;
        if (orbit.state_fd >= 0) unlinkat(orbit.state_fd, "announcements.json", 0);
    }
    pthread_mutex_unlock(&announcements_lock);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddItemToObject(o, "announcements", cJSON_CreateArray());
    cJSON_AddBoolToObject(o, "refreshing", false);
    return o;
}
