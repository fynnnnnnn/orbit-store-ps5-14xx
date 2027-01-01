#ifndef ORBIT_CATALOG_VIEW_H
#define ORBIT_CATALOG_VIEW_H
#include <stdbool.h>
#include <stddef.h>
/* The /api/v1/catalog, /api/v1/addons, /api/v1/catalog/index and
 * /api/v1/catalog/bootstrap bodies, built once and shared by every request
 * until something they show changes (issue 185). */
typedef struct CatalogBody CatalogBody;
typedef enum {
    CATALOG_VIEW_GAMES = 0,     /* GET /api/v1/catalog (flat releases, unchanged for TV app) */
    CATALOG_VIEW_ADDONS = 1,    /* GET /api/v1/addons  (flat add-ons, unchanged for TV app) */
    CATALOG_VIEW_INDEX = 2,     /* GET /api/v1/catalog/index (grouped compact games) */
    CATALOG_VIEW_BOOTSTRAP = 3, /* GET /api/v1/catalog/bootstrap (grouped compact Discover slice) */
    CATALOG_VIEW_COUNT = 4
} CatalogViewKind;
/* Call with orbit.mutex held right after anything those bodies show changes
 * that the cache key doesn't cover, such as a flag firmware_describe() reads.
 * Covered already: catalogue replacement, source settings, orbit.firmware and
 * Kraken Mount active state. Only bumps a counter: no I/O, no other lock. */
void catalog_view_invalidate_locked(void);
/* catalog.c, with orbit.mutex held: orbit.catalog, orbit.addons and
 * orbit.releases were replaced. Invalidates the bodies too. */
void catalog_replaced_locked(void);
/* Changes with every catalog_replaced_locked(). Read with orbit.mutex held. */
unsigned long catalog_generation_locked(void);
/* A reference to the list's JSON. *gzip asks for a gzip body and says whether
 * this is one; a body that can't be compressed comes back plain. NULL when
 * memory runs out. Call without orbit.mutex. */
CatalogBody *catalog_view_get(bool addons, bool *gzip);
/* Builds or returns a cached view for `kind` (zlib level 1 if *gzip). If `etag`
 * is non-NULL (etag_cap >= 64 recommended), writes the quoted strong ETag. */
CatalogBody *catalog_view_get_kind(CatalogViewKind kind, bool *gzip, char *etag, size_t etag_cap);
/* O(1) quoted strong ETag lookup without building or compressing the view,
 * allowing api.c to answer If-None-Match with 304 Not Modified immediately. */
void catalog_view_etag(CatalogViewKind kind, char *etag, size_t etag_cap);
/* Builds a single-game (or single-addon) full-detail JSON body on demand
 * (GET /api/v1/catalog/game/<gameId>). Sets *http_status to 200, 404, or 503.
 * Supports gzip via *gzip and writes quoted ETag if non-NULL. */
CatalogBody *catalog_view_get_game(const char *game_id, bool *gzip, char *etag, size_t etag_cap,
                                   int *http_status);
/* Spawns a one-shot background thread to pre-warm BOOTSTRAP, INDEX and GAMES
 * views off the HTTP thread right after api_start(). Joined by catalog_view_clear(). */
void catalog_view_prewarm_start(void);
/* Synchronous one-shot pre-warm of BOOTSTRAP, INDEX and GAMES views. */
void catalog_view_prewarm(void);
/* Copies up to max_games Discover cover URLs ([0]=cover, [1]=coverFallback or "")
 * for background artwork pre-warming. Safe to call without orbit.mutex. */
size_t catalog_view_discover_covers(char urls[][2][2048], size_t max_games);
const unsigned char *catalog_body_data(const CatalogBody *body);
size_t catalog_body_size(const CatalogBody *body);
/* Drops one reference; the shape of MHD_ContentReaderFreeCallback. */
void catalog_body_release(void *body);
/* Stops any running pre-warm thread and frees cached bodies at shutdown.
 * Responses still being sent keep their own references. */
void catalog_view_clear(void);
#endif
