/* Funding/donation links removed in this community fork. Clears any stale cached funding.yml
 * left over from upstream builds without making any network requests. */
#define _POSIX_C_SOURCE 200809L
#include "orbit.h"
#include "support.h"
#include <unistd.h>

static pthread_mutex_t support_lock = PTHREAD_MUTEX_INITIALIZER;
static bool cleared;

cJSON *support_parse(const char *yaml) {
    (void)yaml;
    return cJSON_CreateArray();
}

cJSON *support_status(void) {
    pthread_mutex_lock(&support_lock);
    if (!cleared) {
        cleared = true;
        if (orbit.state_fd >= 0) unlinkat(orbit.state_fd, "funding.yml", 0);
    }
    pthread_mutex_unlock(&support_lock);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddItemToObject(o, "links", cJSON_CreateArray());
    return o;
}
