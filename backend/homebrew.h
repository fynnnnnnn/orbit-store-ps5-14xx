#ifndef ORBIT_HOMEBREW_H
#define ORBIT_HOMEBREW_H
#include "orbit.h"
#include <stdbool.h>
#include <stddef.h>

int homebrew_start(void);
void homebrew_stop(void);
void homebrew_load_cache(void);
/* Returns the current homebrew catalogue snapshot immediately and starts a
 * background refresh when stale (if auto_refresh is true). */
cJSON *homebrew_list_json(bool auto_refresh);
/* Triggers a background refresh of prosperostore.net/api/v1/index.json. */
int homebrew_refresh(char *error, size_t cap);
/* Returns cached detail JSON (code=200), queues a background fetch (code=202),
 * or reports an HTTP error code (400/404/502/503). */
cJSON *homebrew_detail(const char *id, bool force, int *code, char *error, size_t cap);
/* Queues a validated homebrew app download into Orbit's normal download queue. */
int homebrew_download(const char *id, const char *storage_id, char *error, size_t cap,
                      char *job_id, size_t job_cap);
/* Validation helpers shared across catalog.c, providers.c, queue.c and transfer.c. */
bool homebrew_release_valid(const Release *r);
bool homebrew_transfer_url_allowed(const char *url);
#endif
