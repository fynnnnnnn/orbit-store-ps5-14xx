import { useCallback, useEffect, useMemo, useRef, useState, type RefObject } from "react";
import { ApiError, api } from "./api";
import { Icon } from "./components";
import { Glyph } from "./interfaces/Glyph";
import { Select } from "./Select";
import { useInfiniteList } from "./infiniteList";
import {
  bytes,
  type HomebrewApp,
  type HomebrewDetail,
  type HomebrewListResponse,
  type Job,
  type LibraryGame,
  type Storage,
} from "./types";
import { formatDate, formatNumber, t, tn } from "./i18n";

const HOMEBREW_STEP = 60;

type KindFilter = "all" | "app" | "game" | "emulators" | "tool";
type SortChoice = "newest" | "downloads" | "name" | "smallest" | "largest";

const CATEGORY_LABELS: Record<string, string> = {
  "console-ports": "Console Ports",
  emulators: "Emulators",
  utilities: "Utilities",
  "pc-ports": "PC Ports",
  video: "Video",
  "homebrew-games": "Homebrew Games",
  streaming: "Streaming",
  ai: "AI",
  music: "Music",
  store: "Stores",
  tools: "Tools",
  showcases: "Showcases",
};

function categoryLabel(slug: string): string {
  if (!slug) return t("Other");
  if (CATEGORY_LABELS[slug]) return t(CATEGORY_LABELS[slug]);
  return slug
    .split(/[-_\s]+/)
    .filter(Boolean)
    .map((w) => w[0].toUpperCase() + w.slice(1))
    .join(" ");
}

function formatUpdated(unixSeconds: number): string {
  if (!unixSeconds) return "";
  return formatDate(new Date(unixSeconds * 1000), {
    month: "short",
    day: "numeric",
    hour: "2-digit",
    minute: "2-digit",
  });
}

function formatReleaseDate(iso: string): string {
  if (!iso) return "";
  const d = new Date(iso);
  if (Number.isNaN(d.getTime())) return iso.slice(0, 10);
  return formatDate(d, { dateStyle: "medium", timeZone: "UTC" });
}

export interface HomebrewModel {
  data: HomebrewListResponse | null;
  loading: boolean;
  error: string;
  refresh: () => Promise<void>;
  reload: () => Promise<void>;
}

export function useHomebrew(active: boolean): HomebrewModel {
  const [data, setData] = useState<HomebrewListResponse | null>(null);
  const [loading, setLoading] = useState(false);
  const [error, setError] = useState("");
  const loadedOnce = useRef(false);

  const reload = useCallback(async () => {
    setLoading(true);
    try {
      const next = await api<HomebrewListResponse>("/homebrew", undefined, { timeoutMs: 15000 });
      setData(next);
      setError("");
      loadedOnce.current = true;
    } catch (e) {
      setError((e as Error).message);
    } finally {
      setLoading(false);
    }
  }, []);

  const refresh = useCallback(async () => {
    setError("");
    detailPrefetch.clear();
    try {
      const next = await api<HomebrewListResponse>("/homebrew", { action: "refresh" });
      setData(next);
    } catch (e) {
      setError((e as Error).message);
    }
  }, []);

  useEffect(() => {
    if (!active) return;
    if (!loadedOnce.current) void reload();
  }, [active, reload]);

  useEffect(() => {
    if (!active || !data?.busy) return;
    const timer = window.setInterval(() => {
      void reload();
    }, 1200);
    return () => window.clearInterval(timer);
  }, [active, data?.busy, reload]);

  return { data, loading, error, refresh, reload };
}

function AppIcon({ src, size }: { src?: string; size: "card" | "detail" }) {
  const [broken, setBroken] = useState(false);
  useEffect(() => setBroken(false), [src]);
  if (!src || broken) {
    return (
      <span className={`hb-icon-fallback hb-icon-${size}`} aria-hidden="true">
        <Glyph name="box" size={size === "detail" ? 44 : 32} />
      </span>
    );
  }
  return (
    <img
      className={`hb-icon hb-icon-${size}`}
      src={src}
      alt=""
      loading="lazy"
      decoding="async"
      referrerPolicy="no-referrer"
      onError={() => setBroken(true)}
    />
  );
}

const detailPrefetch = new Set<string>();

function HomebrewDetailView({
  app,
  drives,
  preferredDrive,
  jobs,
  libraryGames,
  isPaired,
  paired,
  back,
  openDownload,
  openLibrary,
  onQueued,
}: {
  app: HomebrewApp;
  drives: Storage[];
  preferredDrive: string;
  jobs: Job[];
  libraryGames: LibraryGame[];
  isPaired: boolean;
  paired: (action: () => void) => () => void;
  back: () => void;
  openDownload: (jobId: string) => void;
  openLibrary: (g: { titleId: string; path: string; title: string }) => void;
  onQueued: () => Promise<unknown>;
}) {
  const [detail, setDetail] = useState<HomebrewDetail | null>(null);
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState("");
  const [attempt, setAttempt] = useState(0);
  const [driveId, setDriveId] = useState(
    () => drives.find((d) => d.id === preferredDrive)?.id || drives[0]?.id || "",
  );
  const [queueBusy, setQueueBusy] = useState(false);
  const [queueError, setQueueError] = useState("");
  const [queuedJobId, setQueuedJobId] = useState("");

  useEffect(() => {
    if (!drives.length) return;
    if (!drives.some((d) => d.id === driveId)) {
      setDriveId(drives.find((d) => d.id === preferredDrive)?.id || drives[0].id);
    }
  }, [drives, driveId, preferredDrive]);

  useEffect(() => {
    let live = true;
    let timer = 0;
    setDetail(null);
    setError("");
    setQueueError("");
    setQueuedJobId("");
    if (!isPaired) {
      setLoading(false);
      return;
    }
    setLoading(true);

    const poll = async (force: boolean) => {
      try {
        const res = await api<HomebrewDetail | { loading: true; id: string }>(
          `/homebrew/apps/${encodeURIComponent(app.id)}${force ? "?refresh=1" : ""}`,
        );
        if (!live) return;
        if ("loading" in res && res.loading) {
          timer = window.setTimeout(() => void poll(false), 450);
          return;
        }
        setDetail(res as HomebrewDetail);
        setLoading(false);
        setError("");
      } catch (e) {
        if (!live) return;
        setLoading(false);
        setError((e as Error).message);
      }
    };

    void poll(attempt > 0);
    return () => {
      live = false;
      window.clearTimeout(timer);
    };
  }, [app.id, attempt, isPaired]);

  const activeJob = useMemo(
    () =>
      jobs.find(
        (j) =>
          (j.gameId === `hb-${app.id}` || (j.sourceId === "homebrew" && j.titleId === app.titleId)) &&
          !["complete", "cancelled"].includes(j.status),
      ),
    [jobs, app.id, app.titleId],
  );
  const libraryMatch = useMemo(
    () => libraryGames.find((g) => g.titleId === app.titleId),
    [libraryGames, app.titleId],
  );

  const selectedDrive = drives.find((d) => d.id === driveId);
  const displaySize = detail?.sizeBytes || app.sizeBytes;
  const displayVersion = detail?.version || app.version;

  const startDownload = paired(async () => {
    if (!driveId || !detail) return;
    setQueueBusy(true);
    setQueueError("");
    try {
      const res = await api<{ id: string }>("/homebrew", {
        action: "download",
        id: app.id,
        storageId: driveId,
      });
      setQueuedJobId(res.id);
      await onQueued();
    } catch (e) {
      if (
        e instanceof ApiError &&
        e.status === 409 &&
        e.message === t("Open the homebrew app details first so its verified release loads.")
      ) {
        detailPrefetch.delete(app.id);
        setAttempt((n) => n + 1);
      } else {
        setQueueError((e as Error).message);
      }
    } finally {
      setQueueBusy(false);
    }
  });

  return (
    <section className="page hb-detail" aria-labelledby="hb-detail-title">
      <div className="hb-detail-top">
        <button type="button" className="hb-back" onClick={back}>
          <Glyph name="back" size={18} stroke={2} />
          <span>{t("Back to Homebrew")}</span>
        </button>
      </div>

      <div className="hb-detail-head">
        <AppIcon src={detail?.icon || app.icon} size="detail" />
        <div className="hb-detail-meta">
          <p className="hb-eyebrow">
            <span>{app.titleId}</span>
            {displayVersion && <span>v{displayVersion}</span>}
            <span>{categoryLabel(app.category)}</span>
            <span className="hb-format-pill">{(detail?.format || app.format).toUpperCase()}</span>
          </p>
          <h1 id="hb-detail-title">
            <bdi>{detail?.name || app.name}</bdi>
          </h1>
          <div className="hb-meta-row">
            {app.author && <span>{t("By {author}", { author: app.author })}</span>}
            {displaySize > 0 && <span>{bytes(displaySize)}</span>}
            {detail?.license && <span>{detail.license}</span>}
            {app.downloads > 0 && (
              <span>{tn(app.downloads, "{count} download", "{count} downloads")}</span>
            )}
            {(detail?.released || app.released) && (
              <span>{formatReleaseDate(detail?.released || app.released)}</span>
            )}
          </div>
          <div className="hb-safety-row">
            <span className="hb-pill hb-pill-verified">
              <Glyph name="check" size={14} stroke={2.2} />
              {t("GitHub Release · SHA-256 checked")}
            </span>
            {(detail?.sandbox || app.sandbox) === "stays" && (
              <span className="hb-pill">{t("Stays in sandbox")}</span>
            )}
            {(detail?.sandbox || app.sandbox) === "leaves" && (
              <span className="hb-pill hb-pill-warn">{t("Leaves sandbox")}</span>
            )}
            {detail && detail.helpers > 0 && (
              <span className="hb-pill">{t("Uses ELF loader helper")}</span>
            )}
          </div>
        </div>
      </div>

      {!isPaired && (
        <div className="hb-status-card">
          <p>{t("Pair this device to load release details and download homebrew apps.")}</p>
          <button
            type="button"
            className="primary"
            onClick={paired(() => setAttempt((n) => n + 1))}
          >
            {t("Pair this device")}
          </button>
        </div>
      )}

      {isPaired && loading && (
        <div className="hb-status-card" role="status" aria-live="polite">
          <p>{t("Loading release details from prosperostore.net…")}</p>
        </div>
      )}

      {isPaired && !loading && error && (
        <div className="hb-status-card hb-status-error" role="alert">
          <p>{error}</p>
          <button type="button" onClick={() => setAttempt((n) => n + 1)}>
            {t("Try again")}
          </button>
        </div>
      )}

      {!loading && detail && (
        <div className="hb-actions-card">
          <div className="hb-actions-row">
            {isPaired && drives.length > 0 && (
              <div className="field hb-drive-field">
                <Select
                  label={t("Destination drive")}
                  value={driveId}
                  options={drives.map((d) => ({
                    value: d.id,
                    label: `${d.label} (${bytes(d.freeBytes)} ${t("free")})`,
                  }))}
                  onChange={setDriveId}
                />
              </div>
            )}
            <div className="hb-action-buttons">
              {activeJob || queuedJobId ? (
                <button
                  type="button"
                  className="primary"
                  onClick={() => openDownload(activeJob?.id || queuedJobId)}
                >
                  <Glyph name="down" size={16} stroke={2} />
                  {t("View download")}
                </button>
              ) : (
                <button
                  type="button"
                  className="primary"
                  disabled={queueBusy || (isPaired && !selectedDrive)}
                  onClick={startDownload}
                >
                  <Glyph name="down" size={16} stroke={2} />
                  {queueBusy
                    ? t("Adding to Downloads…")
                    : displaySize > 0
                      ? `${t("Download")} · ${bytes(displaySize)}`
                      : t("Download")}
                </button>
              )}
              {libraryMatch && (
                <button
                  type="button"
                  onClick={() =>
                    openLibrary({
                      titleId: libraryMatch.titleId,
                      path: libraryMatch.path,
                      title: libraryMatch.title,
                    })
                  }
                >
                  <Glyph name="books" size={16} />
                  {t("View in Library")}
                </button>
              )}
            </div>
          </div>

          {libraryMatch && !activeJob && !queuedJobId && (
            <p className="hb-hint">
              {t(
                "This title ID is already in your Library. Remove the existing copy in Library first if you want to install an update cleanly.",
              )}
            </p>
          )}
          {queuedJobId && !activeJob && (
            <p className="hb-success" role="status" aria-live="polite">
              {t("Added to Downloads. Orbit verifies the SHA-256 and unpacks it to homebrew/.")}
            </p>
          )}
          {queueError && (
            <p className="hb-error-text" role="alert">
              {queueError}
            </p>
          )}
        </div>
      )}

      {(detail?.description || app.description) && (
        <div className="hb-section">
          <h2>{t("About")}</h2>
          <p className="hb-prose">
            <bdi>{detail?.description || app.description}</bdi>
          </p>
        </div>
      )}

      {detail?.releaseNotes && (
        <div className="hb-section">
          <h2>
            {displayVersion
              ? t("Release notes ({version})", { version: `v${displayVersion}` })
              : t("Release notes")}
          </h2>
          <p className="hb-prose hb-notes">
            <bdi>{detail.releaseNotes}</bdi>
          </p>
        </div>
      )}

      {detail && (
        <div className="hb-section hb-tech">
          <h2>{t("Package details")}</h2>
          <dl className="hb-specs">
            <div>
              <dt>{t("Title ID")}</dt>
              <dd>{detail.titleId}</dd>
            </div>
            {detail.artifactName && (
              <div>
                <dt>{t("Archive")}</dt>
                <dd>{detail.artifactName}</dd>
              </div>
            )}
            <div>
              <dt>SHA-256</dt>
              <dd className="hb-mono">{detail.sha256}</dd>
            </div>
            <div>
              <dt>{t("Catalog")}</dt>
              <dd>prosperostore.net</dd>
            </div>
          </dl>
        </div>
      )}
    </section>
  );
}

export function Homebrew({
  model,
  selectedId,
  setSelectedId,
  drives,
  preferredDrive,
  jobs,
  libraryGames,
  isPaired,
  paired,
  openDownload,
  openLibrary,
  onQueued,
  searchRef,
}: {
  model: HomebrewModel;
  selectedId: string | null;
  setSelectedId: (id: string | null) => void;
  drives: Storage[];
  preferredDrive: string;
  jobs: Job[];
  libraryGames: LibraryGame[];
  isPaired: boolean;
  paired: (action: () => void) => () => void;
  openDownload: (jobId: string) => void;
  openLibrary: (g: { titleId: string; path: string; title: string }) => void;
  onQueued: () => Promise<unknown>;
  searchRef?: RefObject<HTMLInputElement | null>;
}) {
  const [kind, setKind] = useState<KindFilter>("all");
  const [category, setCategory] = useState("");
  const [sort, setSort] = useState<SortChoice>("newest");
  const [query, setQuery] = useState("");
  const prefetchTimer = useRef<number>(0);

  const apps = model.data?.apps ?? [];
  const selectedApp = useMemo(
    () => (selectedId ? apps.find((a) => a.id === selectedId) || null : null),
    [apps, selectedId],
  );

  useEffect(() => {
    return () => window.clearTimeout(prefetchTimer.current);
  }, []);

  const schedulePrefetch = useCallback((appId: string) => {
    window.clearTimeout(prefetchTimer.current);
    if (!isPaired || detailPrefetch.has(appId)) return;
    prefetchTimer.current = window.setTimeout(() => {
      detailPrefetch.add(appId);
      void api(`/homebrew/apps/${encodeURIComponent(appId)}`).catch(() => {
        detailPrefetch.delete(appId);
      });
    }, 250);
  }, [isPaired]);

  const installedIds = useMemo(
    () => new Set(libraryGames.map((g) => g.titleId)),
    [libraryGames],
  );
  const activeJobByApp = useMemo(() => {
    const map = new Map<string, Job>();
    for (const j of jobs) {
      if (["complete", "cancelled"].includes(j.status)) continue;
      if (j.gameId?.startsWith("hb-")) map.set(j.gameId.slice(3), j);
      else if (j.sourceId === "homebrew" && j.titleId) map.set(j.titleId, j);
    }
    return map;
  }, [jobs]);

  const counts = useMemo(
    () => ({
      all: apps.length,
      app: apps.filter((a) => a.kind === "app").length,
      game: apps.filter((a) => a.kind === "game").length,
      emulators: apps.filter((a) => a.category === "emulators").length,
      tool: apps.filter((a) => a.kind === "tool").length,
    }),
    [apps],
  );

  const categories = useMemo(() => {
    const countsByCat = new Map<string, number>();
    for (const app of apps) {
      if (!app.category) continue;
      countsByCat.set(app.category, (countsByCat.get(app.category) || 0) + 1);
    }
    return [...countsByCat.entries()]
      .sort((a, b) => b[1] - a[1] || a[0].localeCompare(b[0]))
      .map(([slug, count]) => ({ value: slug, label: categoryLabel(slug), count }));
  }, [apps]);

  const filtered = useMemo(() => {
    const needle = query.trim().toLowerCase();
    const list = apps.filter((app) => {
      if (kind === "app" && app.kind !== "app") return false;
      if (kind === "game" && app.kind !== "game") return false;
      if (kind === "tool" && app.kind !== "tool") return false;
      if (kind === "emulators" && app.category !== "emulators") return false;
      if (category && app.category !== category) return false;
      if (needle) {
        const haystack =
          `${app.name} ${app.titleId} ${app.author} ${app.description} ${app.category}`.toLowerCase();
        if (!haystack.includes(needle)) return false;
      }
      return true;
    });
    const sorted = [...list];
    if (sort === "downloads") {
      sorted.sort((a, b) => b.downloads - a.downloads || a.name.localeCompare(b.name));
    } else if (sort === "name") {
      sorted.sort((a, b) => a.name.localeCompare(b.name));
    } else if (sort === "smallest") {
      sorted.sort((a, b) => (a.sizeBytes || Infinity) - (b.sizeBytes || Infinity));
    } else if (sort === "largest") {
      sorted.sort((a, b) => b.sizeBytes - a.sizeBytes);
    }
    return sorted;
  }, [apps, kind, category, query, sort]);

  const resetKey = `${kind}|${category}|${sort}|${query}`;
  const list = useInfiniteList(filtered.length, HOMEBREW_STEP, resetKey);
  const visible = filtered.slice(0, list.visible);

  if (selectedApp) {
    return (
      <HomebrewDetailView
        app={selectedApp}
        drives={drives}
        preferredDrive={preferredDrive}
        jobs={jobs}
        libraryGames={libraryGames}
        isPaired={isPaired}
        paired={paired}
        back={() => setSelectedId(null)}
        openDownload={openDownload}
        openLibrary={openLibrary}
        onQueued={onQueued}
      />
    );
  }

  const kindChips: { id: KindFilter; label: string; count: number }[] = [
    { id: "all", label: t("All"), count: counts.all },
    { id: "app", label: t("Apps"), count: counts.app },
    { id: "game", label: t("Games"), count: counts.game },
    { id: "emulators", label: t("Emulators"), count: counts.emulators },
    { id: "tool", label: t("Tools"), count: counts.tool },
  ];

  const hasFilters = kind !== "all" || !!category || !!query.trim();
  const statusError = model.error || model.data?.error || "";

  return (
    <section className="page browse hb-page" aria-labelledby="hb-heading">
      <div className="page-heading hb-heading">
        <div className="hb-heading-title">
          <h1 id="hb-heading">{t("Homebrew")}</h1>
          <span>
            {tn(filtered.length, "{count} app", "{count} apps")}
            {model.data?.updatedAt ? ` · ${formatUpdated(model.data.updatedAt)}` : ""}
          </span>
        </div>
        <div className="hb-heading-actions">
          <label className="search-field" htmlFor="homebrew-search">
            <Icon name="search" />
            <span className="visually-hidden">{t("Search homebrew")}</span>
            <input
              id="homebrew-search"
              ref={searchRef}
              type="search"
              placeholder={t("Search homebrew, author or title ID")}
              value={query}
              onChange={(e) => setQuery(e.target.value)}
            />
          </label>
          <button
            type="button"
            className="hb-refresh"
            disabled={model.loading || model.data?.busy}
            onClick={paired(() => void model.refresh())}
          >
            <Glyph name="refresh" size={16} />
            <span>{model.data?.busy ? t("Refreshing…") : t("Refresh")}</span>
          </button>
        </div>
      </div>

      <p className="hb-banner">
        {t(
          "Community PS5 homebrew indexed by prosperostore.net · GitHub release links and SHA-256 hashes come from the catalogue · Launching homebrew apps requires kstuff and ShadowMount+ or Kraken Mount.",
        )}
      </p>

      {statusError && (
        <div className="hb-inline-alert" role="alert">
          <span>{statusError}</span>
          <button type="button" onClick={paired(() => void model.refresh())}>
            {t("Retry")}
          </button>
        </div>
      )}

      {apps.length > 0 && (
        <div className="browse-controls hb-controls">
          <div className="collection-tabs hb-chips" role="group" aria-label={t("Homebrew type")}>
            {kindChips.map((chip) => (
              <button
                key={chip.id}
                type="button"
                aria-pressed={kind === chip.id}
                onClick={() => setKind(chip.id)}
              >
                {chip.label} <span className="hb-chip-count">{formatNumber(chip.count)}</span>
              </button>
            ))}
          </div>
          <div className="hb-selects">
            <Select
              label={t("Category")}
              inlineLabel
              value={category}
              options={[{ value: "", label: t("All categories") }, ...categories]}
              onChange={setCategory}
            />
            <Select
              label={t("Sort")}
              inlineLabel
              value={sort}
              options={[
                { value: "newest", label: t("Newest") },
                { value: "downloads", label: t("Most downloaded") },
                { value: "name", label: t("Name") },
                { value: "smallest", label: t("Smallest") },
                { value: "largest", label: t("Largest") },
              ]}
              onChange={(v) => setSort(v as SortChoice)}
            />
            {hasFilters && (
              <button
                type="button"
                className="hb-reset"
                onClick={() => {
                  setKind("all");
                  setCategory("");
                  setQuery("");
                }}
              >
                {t("Clear filters")}
              </button>
            )}
          </div>
        </div>
      )}

      {apps.length === 0 ? (
        <div className="empty">
          <Glyph name="box" size={44} />
          <h2>
            {model.loading || model.data?.busy
              ? t("Loading homebrew catalogue…")
              : t("No homebrew apps loaded yet")}
          </h2>
          <p>
            {model.data && !model.data.available
              ? t("Live homebrew updates from prosperostore.net are available while Orbit is running on your PS5.")
              : t("Connect your PS5 to the internet and press Refresh to load apps from prosperostore.net.")}
          </p>
          {model.data?.available && (
            <button
              type="button"
              className="primary"
              disabled={model.data.busy}
              onClick={paired(() => void model.refresh())}
            >
              {t("Refresh")}
            </button>
          )}
        </div>
      ) : visible.length === 0 ? (
        <div className="empty compact">
          <h2>{t("No matching homebrew apps")}</h2>
          <p>{t("Try a different search term or clear your active filters.")}</p>
          <button
            type="button"
            className="primary"
            onClick={() => {
              setKind("all");
              setCategory("");
              setQuery("");
            }}
          >
            {t("Clear filters")}
          </button>
        </div>
      ) : (
        <>
          <div className="hb-grid" data-row="homebrew" id="homebrew-results">
            {visible.map((app) => {
              const job = activeJobByApp.get(app.id) || activeJobByApp.get(app.titleId);
              const installed = installedIds.has(app.titleId);
              return (
                <button
                  key={app.id}
                  type="button"
                  className="hb-card"
                  data-homebrew={app.id}
                  onMouseEnter={() => schedulePrefetch(app.id)}
                  onFocus={() => schedulePrefetch(app.id)}
                  onClick={() => setSelectedId(app.id)}
                >
                  <span className="hb-card-art">
                    <AppIcon src={app.icon} size="card" />
                    {job ? (
                      <span className="hb-badge hb-badge-active">{t("Downloading")}</span>
                    ) : installed ? (
                      <span className="hb-badge hb-badge-installed">{t("Installed")}</span>
                    ) : null}
                  </span>
                  <span className="hb-card-body">
                    <strong className="hb-card-title">
                      <bdi>{app.name}</bdi>
                    </strong>
                    <span className="hb-card-sub">
                      {[app.author, app.version ? `v${app.version}` : "", app.sizeBytes ? bytes(app.sizeBytes) : ""]
                        .filter(Boolean)
                        .join(" · ")}
                    </span>
                    <span className="hb-card-meta">
                      <span>{categoryLabel(app.category)}</span>
                      <span>{app.titleId}</span>
                    </span>
                  </span>
                </button>
              );
            })}
          </div>
          <div ref={list.end} aria-hidden="true" />
        </>
      )}
    </section>
  );
}
