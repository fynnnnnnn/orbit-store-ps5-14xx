import { useCallback, useEffect, useRef, useState } from "react";
import { api, ApiError, apiWithEtag, getToken, setToken } from "./api";
import {
  clearGameDetailsCache,
  groupGames,
  hydrateCompactGames,
} from "./catalog";
import {
  clearCatalogCache,
  readCatalogCache,
  writeCatalogCache,
  type CachedCatalogSnapshot,
} from "./catalogCache";
import { t } from "./i18n";
import { useSnapshot } from "./useSnapshot";
import type { SavedFilter } from "./browse";
import type {
  BootstrapResponse,
  Bundle,
  BrowserSession,
  CompactCatalogResponse,
  Game,
  Release,
  Job,
  SourceId,
  SourceSettings,
  Storage,
  System,
} from "./types";

type PreloadedBootstrap =
  | { ok: true; data: BootstrapResponse }
  | { ok: false; status: number; message?: string }
  | null;

let preloadedCachePromise: Promise<CachedCatalogSnapshot | null> | null = null;
let preloadedBootstrapPromise: Promise<PreloadedBootstrap> | null = null;

// Older services route unknown API paths through the pairing guard first.
// Only these optional startup probes can fall back to the public endpoints.
function startupProbeUnavailable(status: number) {
  return status === 401 || status === 404;
}

// Invoked from main.tsx BEFORE loadLanguage() so IndexedDB + GET /api/v1/bootstrap
// run completely in parallel with downloading non-English locale chunks.
export function preloadStartup() {
  if (!preloadedCachePromise) {
    preloadedCachePromise = readCatalogCache("index");
  }
  if (!preloadedBootstrapPromise) {
    preloadedBootstrapPromise = (async (): Promise<PreloadedBootstrap> => {
      const controller = new AbortController();
      const timeout = setTimeout(() => controller.abort(), 12000);
      try {
        const tok = getToken();
        const response = await fetch("/api/v1/bootstrap", {
          method: "GET",
          headers: tok ? { Authorization: `Bearer ${tok}` } : {},
          signal: controller.signal,
        });
        if (!response.ok) {
          let message: string | undefined;
          try {
            const err = await response.json();
            if (typeof err?.error === "string") message = err.error;
          } catch {
            /* Ignore malformed error body. */
          }
          return { ok: false, status: response.status, message };
        }
        const data = (await response.json()) as BootstrapResponse;
        if (data.session?.token) setToken(data.session.token);
        return { ok: true, data };
      } catch {
        return null;
      } finally {
        clearTimeout(timeout);
      }
    })();
  }
}

function makeCatalogKey(sys: System, sourceSettings: SourceSettings): string {
  return JSON.stringify([
    sys.version,
    sys.catalogueRevision,
    sys.firmware || "",
    !!sys.krakenMount,
    sourceSettings.noticeVersion,
    sourceSettings.acknowledged,
    sourceSettings.enabled,
    sourceSettings.options.map((source) => [source.id, source.releaseCount]),
  ]);
}

export function useOrbit() {
  const [addons, setAddons] = useState<Game[]>([]);
  const [addonsLoaded, setAddonsLoaded] = useState(false);
  // Get everything's Download all: polled while one runs or while a page shows its progress.
  const [bundle, setBundle] = useSnapshot<Bundle | null>(null);
  const bundleWatchers = useRef(0),
    bundleLoaded = useRef(false),
    bundleActive = useRef(false);
  const [games, setGames] = useState<Game[]>([]),
    [catalogTotal, setCatalogTotal] = useState(0),
    [favorites, setFavorites] = useSnapshot<string[]>([]),
    [savedFilters, setSavedFilters] = useSnapshot<SavedFilter[]>([]),
    [jobs, setJobs] = useSnapshot<Job[]>([]),
    [storage, setStorage] = useSnapshot<Storage[]>([]);
  const [ready, setReady] = useState(false);
  const readyRef = useRef(false);
  const [browser, setBrowser] = useSnapshot<BrowserSession | null>(null);
  const [system, setSystem] = useSnapshot<System | null>(null),
    [sources, setSources] = useSnapshot<SourceSettings | null>(null),
    [error, setError] = useState("");
  const alive = useRef(true),
    polling = useRef<Promise<void> | null>(null),
    bootstrapSupported = useRef(true),
    compactSupported = useRef(true),
    catalogState = useRef<"empty" | "cache" | "bootstrap" | "full">("empty"),
    catalogKey = useRef(""),
    catalogEtag = useRef(""),
    catalogRevisionRef = useRef(0),
    catalogFetchGen = useRef(0),
    catalogInFlightKey = useRef(""),
    addonsKey = useRef(""),
    addonsEtag = useRef(""),
    addonsWanted = useRef(false),
    addonsInFlightKey = useRef(""),
    addonsFetchGen = useRef(0),
    cachePromiseRef = useRef<Promise<CachedCatalogSnapshot | null> | null>(null),
    addonsCachePromiseRef = useRef<Promise<CachedCatalogSnapshot | null> | null>(null),
    localSessionLoaded = useRef(false),
    failures = useRef(0),
    loadedVersion = useRef(""),
    latestVersion = useRef("");

  const markReady = useCallback(() => {
    readyRef.current = true;
    setReady(true);
  }, []);

  // Hydrate cached games from IndexedDB immediately on mount (zero network wait).
  useEffect(() => {
    alive.current = true;
    const p = preloadedCachePromise ?? readCatalogCache("index");
    preloadedCachePromise = null;
    cachePromiseRef.current = p;
    void p.then((cached) => {
      if (!alive.current || !cached || catalogState.current !== "empty") return;
      catalogState.current = "cache";
      catalogEtag.current = cached.etag;
      setGames(cached.games);
      setCatalogTotal(cached.games.length);
    });
    return () => {
      alive.current = false;
    };
  }, []);

  const syncAddons = useCallback(async (key: string, revision: number) => {
    if (!key) return;
    if (addonsKey.current === key && addonsLoaded) return;
    if (addonsInFlightKey.current === key) return;
    const gen = ++addonsFetchGen.current;
    addonsInFlightKey.current = key;
    try {
      if (!addonsCachePromiseRef.current) {
        addonsCachePromiseRef.current = readCatalogCache("addons");
      }
      const cached = await addonsCachePromiseRef.current;
      if (!alive.current || gen !== addonsFetchGen.current) return;
      const cacheMatch = !!cached && cached.catalogKey === key && !!cached.etag;
      if (cacheMatch && addonsKey.current !== key) {
        setAddons(cached.games);
        setAddonsLoaded(true);
      }
      const etag = cacheMatch
        ? cached.etag
        : addonsKey.current === key
          ? addonsEtag.current
          : "";
      const res = await apiWithEtag<Release[]>("/addons", {
        timeoutMs: 60000,
        etag,
      });
      if (!alive.current || gen !== addonsFetchGen.current) return;
      if (res.status === 304) {
        addonsKey.current = key;
        addonsEtag.current = res.etag || etag;
        setAddonsLoaded(true);
        return;
      }
      const grouped = groupGames(res.data);
      setAddons(grouped);
      setAddonsLoaded(true);
      addonsKey.current = key;
      addonsEtag.current = res.etag;
      void writeCatalogCache("addons", {
        catalogKey: key,
        etag: res.etag,
        revision,
        games: grouped,
        savedAt: Date.now(),
      });
    } catch (e) {
      if (!alive.current || gen !== addonsFetchGen.current) return;
      if (e instanceof ApiError && e.status === 404) {
        setAddons([]);
        setAddonsLoaded(true);
        addonsKey.current = key;
      }
    } finally {
      if (addonsInFlightKey.current === key) addonsInFlightKey.current = "";
    }
  }, [addonsLoaded]);

  const ensureAddons = useCallback(() => {
    addonsWanted.current = true;
    if (catalogKey.current) {
      void syncAddons(catalogKey.current, catalogRevisionRef.current);
    }
  }, [syncAddons]);

  const syncCatalog = useCallback(
    async (key: string, revision: number, sourceSettings: SourceSettings) => {
      if (!sourceSettings.acknowledged || sourceSettings.enabled.length === 0) {
        catalogFetchGen.current++;
        catalogInFlightKey.current = "";
        catalogKey.current = key;
        catalogRevisionRef.current = revision;
        catalogState.current = "full";
        setGames([]);
        setCatalogTotal(0);
        markReady();
        return;
      }
      if (catalogKey.current === key && catalogState.current === "full") {
        markReady();
        return;
      }
      if (catalogInFlightKey.current === key) return;

      const gen = ++catalogFetchGen.current;
      catalogInFlightKey.current = key;
      try {
        const cached = cachePromiseRef.current
          ? await cachePromiseRef.current
          : null;
        if (!alive.current || gen !== catalogFetchGen.current) return;

        const cacheMatch =
          !!cached && cached.catalogKey === key && !!cached.etag;
        if (cacheMatch) {
          if (catalogState.current === "empty") {
            catalogState.current = "cache";
            setGames(cached.games);
            setCatalogTotal(cached.games.length);
          }
          // Instant stale-while-revalidate: UI is ready right now from IndexedDB!
          markReady();
        }
        const etag = cacheMatch
          ? cached.etag
          : catalogKey.current === key
            ? catalogEtag.current
            : "";

        if (compactSupported.current) {
          const indexPromise = apiWithEtag<CompactCatalogResponse>(
            "/catalog/index",
            { timeoutMs: 60000, etag },
          );
          // On a true cold start (no IndexedDB hit), race the tiny ~40 KB Discover
          // bootstrap slice in parallel so Discover paints in tens of milliseconds!
          if (!cacheMatch && catalogState.current === "empty") {
            void apiWithEtag<CompactCatalogResponse>("/catalog/bootstrap", {
              timeoutMs: 15000,
            })
              .then((boot) => {
                if (
                  !alive.current ||
                  gen !== catalogFetchGen.current ||
                  catalogState.current === "full" ||
                  boot.status !== 200
                )
                  return;
                const hydrated = hydrateCompactGames(boot.data.games);
                catalogState.current = "bootstrap";
                setGames(hydrated);
                setCatalogTotal(boot.data.totalGames || hydrated.length);
                markReady();
              })
              .catch(() => {
                /* Optional fast-path: /catalog/index or legacy /catalog will paint. */
              });
          }

          try {
            const res = await indexPromise;
            if (!alive.current || gen !== catalogFetchGen.current) return;
            if (res.status === 304) {
              catalogKey.current = key;
              catalogEtag.current = res.etag || etag;
              catalogRevisionRef.current = revision;
              catalogState.current = "full";
              if (cacheMatch && cached) setCatalogTotal(cached.games.length);
              markReady();
              if (addonsWanted.current) void syncAddons(key, revision);
              return;
            }
            const hydrated = hydrateCompactGames(res.data.games);
            clearGameDetailsCache();
            setGames(hydrated);
            setCatalogTotal(res.data.totalGames || hydrated.length);
            catalogKey.current = key;
            catalogEtag.current = res.etag;
            catalogRevisionRef.current = res.data.revision || revision;
            catalogState.current = "full";
            markReady();
            void writeCatalogCache("index", {
              catalogKey: key,
              etag: res.etag,
              revision: res.data.revision || revision,
              games: hydrated,
              savedAt: Date.now(),
            });
            if (addonsWanted.current) void syncAddons(key, revision);
            return;
          } catch (e) {
            if (!(e instanceof ApiError && startupProbeUnavailable(e.status))) throw e;
            compactSupported.current = false;
          }
        }

        // Fallback for older backends without /api/v1/catalog/index.
        const legacy = await apiWithEtag<Release[]>("/catalog", {
          timeoutMs: 60000,
          etag,
        });
        if (!alive.current || gen !== catalogFetchGen.current) return;
        if (legacy.status === 304) {
          catalogKey.current = key;
          catalogEtag.current = legacy.etag || etag;
          catalogRevisionRef.current = revision;
          catalogState.current = "full";
          markReady();
          if (addonsWanted.current) void syncAddons(key, revision);
          return;
        }
        const grouped = groupGames(legacy.data);
        clearGameDetailsCache();
        setGames(grouped);
        setCatalogTotal(grouped.length);
        catalogKey.current = key;
        catalogEtag.current = legacy.etag;
        catalogRevisionRef.current = revision;
        catalogState.current = "full";
        markReady();
        void writeCatalogCache("index", {
          catalogKey: key,
          etag: legacy.etag,
          revision,
          games: grouped,
          savedAt: Date.now(),
        });
        if (addonsWanted.current) void syncAddons(key, revision);
      } catch (e) {
        if (!alive.current || gen !== catalogFetchGen.current) return;
        if (e instanceof ApiError) setError(e.message);
      } finally {
        if (catalogInFlightKey.current === key) catalogInFlightKey.current = "";
      }
    },
    [markReady, syncAddons],
  );

  const refresh = useCallback(() => {
    if (polling.current) return polling.current;
    const request = (async () => {
      try {
        let sys: System;
        let sourceSettings: SourceSettings;
        let bootPayload: BootstrapResponse | null = null;

        if (bootstrapSupported.current) {
          if (preloadedBootstrapPromise) {
            const pre = await preloadedBootstrapPromise;
            preloadedBootstrapPromise = null;
            if (pre) {
              if (pre.ok) {
                bootPayload = pre.data;
              } else if (startupProbeUnavailable(pre.status)) {
                bootstrapSupported.current = false;
              } else {
                throw new ApiError(
                  t(pre.message || "Orbit could not complete this request."),
                  pre.status,
                );
              }
            }
          }
          if (!bootPayload && bootstrapSupported.current) {
            try {
              bootPayload = await api<BootstrapResponse>("/bootstrap");
            } catch (e) {
              if (e instanceof ApiError && startupProbeUnavailable(e.status)) {
                bootstrapSupported.current = false;
              } else {
                throw e;
              }
            }
          }
        }

        if (!alive.current) return;

        if (bootPayload) {
          sys = bootPayload.system;
          sourceSettings = bootPayload.sources;
          if (bootPayload.session?.token) {
            setToken(bootPayload.session.token);
            localSessionLoaded.current = true;
            sys = { ...sys, paired: true };
          }
          setSources(sourceSettings);
          if (sys.paired) {
            setJobs(bootPayload.downloads ?? []);
            setStorage(bootPayload.storage ?? []);
            setFavorites(bootPayload.favorites ?? []);
            setSavedFilters(bootPayload.filters ?? []);
            setBrowser(bootPayload.browser ?? null);
          } else {
            setJobs([]);
            setStorage([]);
            setFavorites([]);
            setSavedFilters([]);
            setBrowser(null);
            setBundle(null);
            bundleLoaded.current = false;
            bundleActive.current = false;
          }
        } else {
          // Legacy fallback when backend does not expose /api/v1/bootstrap.
          [sys, sourceSettings] = await Promise.all([
            api<System>("/system"),
            api<SourceSettings>("/sources"),
          ]);
          if (!alive.current) return;
          setSources(sourceSettings);
          if (
            sys.localSessionAvailable &&
            (!localSessionLoaded.current || !sys.paired)
          ) {
            const session = await api<{ token: string; pairCode: string }>(
              "/session",
            );
            if (!alive.current) return;
            setToken(session.token);
            localSessionLoaded.current = true;
            sys = { ...sys, paired: true };
          }
          if (sys.paired) {
            const [queue, drives, savedFavorites, filters, providerBrowser] =
              await Promise.all([
                api<Job[]>("/downloads"),
                api<Storage[]>("/storage"),
                api<string[]>("/favorites"),
                api<SavedFilter[]>("/filters"),
                api<BrowserSession>("/browser"),
              ]);
            if (alive.current) {
              setJobs(queue);
              setStorage(drives);
              setFavorites(savedFavorites);
              setSavedFilters(filters);
              setBrowser(providerBrowser);
            }
          } else {
            setJobs([]);
            setStorage([]);
            setFavorites([]);
            setSavedFilters([]);
            setBrowser(null);
            setBundle(null);
            bundleLoaded.current = false;
            bundleActive.current = false;
          }
        }

        if (!alive.current) return;
        loadedVersion.current ||= sys.version;
        latestVersion.current = sys.version;
        setSystem(sys);
        failures.current = 0;
        setError("");

        const key = makeCatalogKey(sys, sourceSettings);
        const needCatalog =
          catalogKey.current !== key || catalogState.current !== "full";
        if (needCatalog) {
          void syncCatalog(key, sys.catalogueRevision, sourceSettings);
        } else {
          markReady();
          if (addonsWanted.current && addonsKey.current !== key) {
            void syncAddons(key, sys.catalogueRevision);
          }
        }

        // Defer /bundles out of the initial critical boot path; fetch once ready.
        if (
          alive.current &&
          readyRef.current &&
          sys.paired &&
          sys.bundleProtocol === 1 &&
          (!bundleLoaded.current ||
            bundleActive.current ||
            bundleWatchers.current > 0)
        ) {
          const status = await api<Bundle>("/bundles");
          bundleLoaded.current = true;
          bundleActive.current =
            status.state === "running" || status.state === "page";
          if (alive.current) setBundle(status);
        }
      } catch (e) {
        if (!alive.current) return;
        // Orbit's own refusals show at once. A dropped or slow request on Wi-Fi
        // is retried by the next poll; only several in a row mean Orbit is gone.
        if (e instanceof ApiError) setError(e.message);
        else if (++failures.current >= 3)
          setError(t("Connection lost. Reconnecting to Orbit…"));
      } finally {
        polling.current = null;
      }
    })();
    polling.current = request;
    return request;
  }, [
    markReady,
    setBrowser,
    setBundle,
    setFavorites,
    setJobs,
    setSavedFilters,
    setSources,
    setStorage,
    setSystem,
    syncAddons,
    syncCatalog,
  ]);

  useEffect(() => {
    alive.current = true;
    void refresh();
    const timer = setInterval(() => {
      void refresh();
    }, 2000);
    return () => {
      alive.current = false;
      clearInterval(timer);
    };
  }, [refresh]);

  // Reconnect asks Orbit again instead of reloading the page, which re-downloads
  // everything over a weak connection. Only a newer Orbit needs its new page.
  const reconnect = async () => {
    await polling.current;
    await refresh();
    if (
      alive.current &&
      loadedVersion.current &&
      latestVersion.current !== loadedVersion.current
    )
      location.reload();
  };
  const pair = async (code: string) => {
    const result = await api<{ token: string }>("/pair", { code });
    setToken(result.token);
    await polling.current;
    await refresh();
  };
  const download = async (
    releaseId: string,
    storageId: string,
    delivery: "direct" | "torbox" = "direct",
  ) => {
    await api("/downloads", { releaseId, storageId, delivery });
    await polling.current;
    await refresh();
  };
  const openProvider = async (releaseId: string, storageId: string) => {
    const status = await api<BrowserSession>("/browser", {
      action: "start",
      returnToOrbit: true,
      releaseId,
      storageId,
    });
    if (alive.current) setBrowser(status);
    await polling.current;
    await refresh();
  };
  const cancelProvider = async (id: string) => {
    const status = await api<BrowserSession>("/browser", {
      action: "cancel",
      id,
    });
    if (alive.current) setBrowser(status);
    await polling.current;
    await refresh();
  };
  const action = async (
    id: string,
    name: string,
    deletePartial = false,
    password?: string,
  ) => {
    await api(`/downloads/${id}/${name}`, {
      deletePartial,
      ...(password === undefined ? {} : { password }),
    });
    await polling.current;
    await refresh();
  };
  // Download all: the answer is the bundle's status.
  const changeBundle = async (body: Record<string, unknown>) => {
    const status = await api<Bundle>("/bundles", body);
    bundleActive.current =
      status.state === "running" || status.state === "page";
    if (alive.current) setBundle(status);
    await polling.current;
    await refresh();
    return status;
  };
  const startBundle = (body: Record<string, unknown>) => changeBundle(body);
  const cancelBundle = (id: string) => changeBundle({ action: "cancel", id });
  // A page that shows a bundle's progress keeps it fresh while open.
  const watchBundle = useCallback(() => {
    bundleWatchers.current += 1;
    return () => {
      bundleWatchers.current -= 1;
    };
  }, []);
  // The last favourite added or removed, for the notice every look shows.
  const [favoriteNotice, setFavoriteNotice] = useState<{
    added: boolean;
    at: number;
  } | null>(null);
  const favorite = async (gameId: string, value: boolean) => {
    await api<string[]>("/favorites", { gameId, favorite: value });
    setFavoriteNotice({ added: value, at: Date.now() });
    await polling.current;
    await refresh();
  };
  // Save or delete a saved filter; the answer is the whole list.
  const changeSavedFilters = async (body: Record<string, unknown>) => {
    setSavedFilters(await api<SavedFilter[]>("/filters", body));
  };
  const saveSources = async (enabled: SourceId[], noticeVersion: number) => {
    await api("/sources", { enabled, acknowledged: true, noticeVersion });
    await polling.current;
    catalogKey.current = "";
    catalogEtag.current = "";
    catalogState.current = "empty";
    addonsKey.current = "";
    addonsEtag.current = "";
    setAddonsLoaded(false);
    clearGameDetailsCache();
    void clearCatalogCache();
    await refresh();
  };
  return {
    games,
    catalogTotal,
    addons,
    addonsLoaded,
    ensureAddons,
    bundle,
    startBundle,
    cancelBundle,
    watchBundle,
    browser,
    ready,
    openProvider,
    cancelProvider,
    favorites,
    favorite,
    favoriteNotice,
    savedFilters,
    changeSavedFilters,
    jobs,
    storage,
    system,
    sources,
    error,
    refresh,
    reconnect,
    pair,
    download,
    action,
    saveSources,
  };
}
