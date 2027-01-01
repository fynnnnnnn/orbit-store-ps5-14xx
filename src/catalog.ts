import type { CompactGame, Game, Release } from "./types";
import type { GameInsights } from "./insights";
import { api, ApiError } from "./api";
import { gamePlatform } from "./platform";
import { compatibleFirst } from "./firmware";

function normalizeInsights(
  raw: CompactGame["insights"],
  platform: "ps4" | "ps5",
): GameInsights | undefined {
  if (!raw) return undefined;
  const result: GameInsights = {};
  if (raw.metacritic && typeof raw.metacritic.score === "number") {
    result.metacritic = {
      ...raw.metacritic,
      score: raw.metacritic.score,
      platform: raw.metacritic.platform || platform,
      url: raw.metacritic.url || "",
      checkedAt: raw.metacritic.checkedAt || "",
    };
  }
  if (raw.howLongToBeat) {
    result.howLongToBeat = {
      ...raw.howLongToBeat,
      edition: raw.howLongToBeat.edition || "",
      url: raw.howLongToBeat.url || "",
      checkedAt: raw.howLongToBeat.checkedAt || "",
    };
  }
  return result.metacritic || result.howLongToBeat ? result : undefined;
}

export function hydrateCompactGame(g: CompactGame, compact = true): Game {
  const platform: "ps4" | "ps5" =
    g.platform === "ps4"
      ? "ps4"
      : g.platform === "ps5"
        ? "ps5"
        : g.releases[0]?.titleId?.startsWith("CUSA")
          ? "ps4"
          : "ps5";
  const genre = g.genre ?? null;
  const tagline = g.tagline ?? null;
  const description = g.description ?? null;
  const publisher = g.publisher ?? null;
  const coverFallback = g.coverFallback ?? null;
  const heroFallback = g.heroFallback ?? null;
  const releaseDate = g.releaseDate ?? null;
  const addedAt = g.addedAt ?? null;
  const newOnOrbitRank = g.newOnOrbitRank ?? null;
  const insights = normalizeInsights(g.insights, platform);
  const releases: Release[] = g.releases.map((r) => ({
    ...r,
    gameId: g.id,
    platform,
    title: g.title,
    genre,
    tagline,
    description,
    cover: g.cover,
    hero: g.hero,
    coverFallback,
    heroFallback,
    artworkLayout: g.artworkLayout,
    publisher,
    releaseDate,
    addedAt,
    newOnOrbitRank,
    insights,
    tags: r.tags ?? g.tags,
    version: r.version ?? null,
    consoleVerified: r.consoleVerified ?? false,
    browserAvailable: r.browserAvailable ?? false,
    directAvailable: r.directAvailable ?? false,
    addonId: r.addonId ?? g.addonId,
    baseGameId: r.baseGameId ?? g.baseGameId,
    baseGameTitle: r.baseGameTitle ?? g.baseGameTitle,
    addonType: r.addonType ?? g.addonType,
    contents: r.contents ?? g.contents,
  }));
  return {
    id: g.id,
    addonId: g.addonId,
    baseGameId: g.baseGameId,
    baseGameTitle: g.baseGameTitle,
    addonType: g.addonType,
    contents: g.contents,
    platform,
    title: g.title,
    genre,
    tagline,
    description,
    cover: g.cover,
    hero: g.hero,
    coverFallback,
    heroFallback,
    artworkLayout: g.artworkLayout,
    publisher,
    releaseDate,
    addedAt,
    newOnOrbitRank,
    insights,
    releases: compact ? releases : compatibleFirst(releases),
    compact,
    addonCount: g.addonCount,
  };
}

export function hydrateCompactGames(games: CompactGame[]): Game[] {
  return games.map((g) => hydrateCompactGame(g, true));
}

const MAX_DETAIL_CACHE = 64;
const detailCache = new Map<string, Game>();
const detailInFlight = new Map<string, Promise<Game | null>>();
let detailEndpointSupported = true;

export function clearGameDetailsCache() {
  detailCache.clear();
  detailInFlight.clear();
}

export function fetchGameDetails(
  gameId: string,
  revisionKey: string,
): Promise<Game | null> {
  if (!detailEndpointSupported) return Promise.resolve(null);
  const cacheKey = `${revisionKey}\n${gameId}`;
  const cached = detailCache.get(cacheKey);
  if (cached) {
    // Refresh LRU order.
    detailCache.delete(cacheKey);
    detailCache.set(cacheKey, cached);
    return Promise.resolve(cached);
  }
  const existing = detailInFlight.get(cacheKey);
  if (existing) return existing;
  const request = api<CompactGame>(
    `/catalog/game/${encodeURIComponent(gameId)}`,
    undefined,
    { timeoutMs: 12000 },
  )
    .then((raw) => {
      const hydrated = hydrateCompactGame(raw, false);
      detailCache.set(cacheKey, hydrated);
      if (detailCache.size > MAX_DETAIL_CACHE) {
        const oldest = detailCache.keys().next().value;
        if (oldest !== undefined) detailCache.delete(oldest);
      }
      return hydrated;
    })
    .catch((e) => {
      if (e instanceof ApiError && e.status === 404) {
        // Might be an older backend or a removed game; fall back gracefully.
        return null;
      }
      return null;
    })
    .finally(() => {
      detailInFlight.delete(cacheKey);
    });
  detailInFlight.set(cacheKey, request);
  return request;
}

// A curated identity joins regions, sources and formats without guessing from titles.
export function groupGames(releases: Release[]): Game[] {
  const games = new Map<string, Game>();
  for (const release of releases) {
    let game = games.get(release.gameId);
    if (!game) {
      game = {
        id: release.gameId,
        addonId: release.addonId, baseGameId: release.baseGameId,
        baseGameTitle: release.baseGameTitle, addonType: release.addonType,
        contents: release.contents,

        platform: gamePlatform(release),
        title: release.title,
        genre: release.genre,
        tagline: release.tagline,
        description: release.description,
        cover: release.cover,
        hero: release.hero,
        coverFallback: release.coverFallback,
        heroFallback: release.heroFallback,
        artworkLayout: release.artworkLayout,
        publisher: release.publisher,
        releaseDate: release.releaseDate,
        addedAt: release.addedAt ?? null,
        newOnOrbitRank: release.newOnOrbitRank,
        insights: release.insights,
        releases: [],
      };
      games.set(game.id, game);
    }
    game.releases.push(release);
  }
  for (const game of games.values()) game.releases = compatibleFirst(game.releases);
  return [...games.values()];
}
