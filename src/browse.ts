import { matchesInsights, compareKnown, playtime } from "./insights";
import type { Game, Release } from "./types";
import { gamePlatform } from "./platform";
// The tags Browse can filter by, as the catalogue names them (tools/catalog.py
// KNOWN_TAGS). Tags this build has no label for are ignored.
export const TAGS: Record<string, string> = {
  exclusive: /* i18n */ "PlayStation exclusive",
  "local-coop": /* i18n */ "Local co-op",
  "split-screen": /* i18n */ "Split-screen",
  "open-world": /* i18n */ "Open world",
  "story-driven": /* i18n */ "Story-driven",
  soulslike: /* i18n */ "Soulslike",
  "psvr-supported": /* i18n */ "PSVR supported",
  "psvr2-supported": /* i18n */ "PSVR2 supported",
  "turn-based": /* i18n */ "Turn-based",
};
// The labelled tags the given games carry, in TAGS order.
export function catalogueTags(games: Game[]): string[] {
  const present = new Set(games.flatMap((g) => g.releases.flatMap((r) => r.tags || [])));
  return Object.keys(TAGS).filter((tag) => present.has(tag));
}
// Split only the catalogue's separator: Driving/Racing and Music/Rhythm are single genres.
const GENRE_ALIASES: Record<string, string> = {
  Sports: "Sport", Simulator: "Simulation", Racing: "Driving/Racing", Driving: "Driving/Racing", "Racing/Driving": "Driving/Racing",
  RPG: "Role Playing Games", "Role-playing": "Role Playing Games", "Role Playing Game (RPG)": "Role Playing Games",
  "ストラテジー": "Strategy", "シミュレーター": "Simulation",
};
// " / " separates genres, and a few catalogue rows use commas ("Action,Horror"). A bare slash
// stays: Driving/Racing and Music/Rhythm are single genres.
export const GENRE_SEPARATOR = / \/ |,/;
export function gameGenres(genre?: string | null): string[] {
  return [...new Set((genre || "").split(GENRE_SEPARATOR).map((part) => part.trim()).filter(Boolean).map((part) => GENRE_ALIASES[part] || part))];
}
export function catalogueGenres(games: Game[]): string[] {
  // Use the full catalogue, so search and other filters never remove choices.
  const counts = new Map<string, number>();
  for (const game of games)
    for (const genre of gameGenres(game.genre))
      counts.set(genre, (counts.get(genre) || 0) + 1);
  return [...counts].filter(([, count]) => count >= 10).map(([genre]) => genre).sort();
}
// Tiles mounted per step of an infinitely scrolling catalogue grid.
export const CATALOG_STEP = 96;
export interface BrowseFilters {
  query: string;
  addonType?: string;
  // Any of these; none for all.
  source: string[];
  format: string[];
  tags: string[]; // any of them
  genres: string[]; // any of them, using the game's detail metadata
  region: string;
  platform: string;
  size: string;
  collection: "all" | "favorites";
  // Leaves out games installed on the PS5 or on one of its drives (Library).
  hideInstalled: boolean;
  sort: string;
  minimumScore?: string;
  playtimeRange?: string;
  playStyle?: string;
}
// Browse's saved filters, kept on the PS5 (docs/api.md#saved-filters).
export interface SavedFilter {
  id: string;
  name: string;
  page: "games" | "addons";
  filters: BrowseFilters;
  savedAt: number;
}
// Anything set beyond a page's starting point, the search included.
export function narrowed(f: BrowseFilters, defaultSort: string) {
  return !!(
    f.minimumScore || f.playtimeRange || (f.playStyle && f.playStyle !== "main") ||
    f.query.trim() ||
    f.source.length ||
    f.format.length ||
    f.tags.length ||
    f.genres?.length ||
    f.hideInstalled ||
    f.region ||
    f.platform ||
    f.size ||
    f.collection !== "all" ||
    f.addonType ||
    f.sort !== defaultSort
  );
}
export const defaultFilters: BrowseFilters = {
  query: "",
  source: [],
  format: [],
  tags: [],
  genres: [],
  region: "",
  platform: "",
  size: "",
  collection: "all",
  hideInstalled: false,
  sort: "release",
  minimumScore: "", playtimeRange: "", playStyle: "main",
};
let collatorLang = "";
let collator: Intl.Collator | null = null;
function compareTitles(a: string, b: string): number {
  const lang = typeof document !== "undefined" ? document.documentElement.lang || "en" : "en";
  if (!collator || collatorLang !== lang) {
    collatorLang = lang;
    try {
      collator = new Intl.Collator(lang);
    } catch {
      collator = new Intl.Collator("en");
    }
  }
  return collator.compare(a, b);
}
function compareIsoDesc(a?: string | null, b?: string | null): number {
  const va = a || "";
  const vb = b || "";
  return vb < va ? -1 : vb > va ? 1 : 0;
}

// Explicit catalogue picks take priority over Latest releases.
export function newOnOrbitPicks(games: Game[]): Game[] {
  return games
    .filter((game) => Number.isInteger(game.newOnOrbitRank) && game.newOnOrbitRank! > 0 && game.newOnOrbitRank! <= 100)
    .sort((a, b) => a.newOnOrbitRank! - b.newOnOrbitRank! || compareTitles(a.title, b.title))
    .slice(0, 40);
}
// Catalogue picks lead the row; fill the remaining places with recent additions.
export function newlyAddedGames(games: Game[], latest: Game[] = []): Game[] {
  const latestIds = new Set(latest.map((game) => game.id));
  const eligible = games.filter((game) => !latestIds.has(game.id));
  const pinned = newOnOrbitPicks(eligible);
  const pinnedIds = new Set(pinned.map((game) => game.id));
  const recent = eligible
    .filter((game) => !pinnedIds.has(game.id))
    .map((game) => ({ game, added: Date.parse(game.addedAt || "") }))
    .filter(({ added }) => Number.isFinite(added))
    .sort((a, b) => b.added - a.added ||
      compareIsoDesc(a.game.releaseDate, b.game.releaseDate) || compareTitles(a.game.title, b.game.title))
    .slice(0, 40 - pinned.length)
    .map(({ game }) => game)
    .sort((a, b) => compareIsoDesc(a.releaseDate, b.releaseDate) || compareTitles(a.title, b.title));
  return [...pinned, ...recent];
}
// Source's "TorBox available" choice: options from the sources TorBox can download right now,
// as a game page shows them (torbox: those sourceIds; none while TorBox isn't connected).
export const TORBOX_SOURCE = "torbox";
function sizeBucket(sizeBytes: number): "small" | "medium" | "large" | "huge" {
  const gb = sizeBytes / 1e9;
  return gb < 10 ? "small" : gb < 50 ? "medium" : gb < 100 ? "large" : "huge";
}
function playtimeBucket(minutes: number | null): string {
  if (minutes == null) return "";
  return minutes < 300 ? "under5" : minutes < 600 ? "5to10" : minutes < 1200 ? "10to20" : minutes < 2400 ? "20to40" : "40plus";
}
// installed: the IDs of games in the PS5's Library, for hideInstalled.
// A download option matches when it passes every filter that applies to options; a game shows
// in Browse when one of its options does.
export function releaseMatches(r: Release, filters: BrowseFilters, torbox: ReadonlySet<string> = new Set()) {
  if (filters.platform && gamePlatform(r) !== filters.platform) return false;
  if (filters.source.length && !filters.source.includes(r.sourceId) &&
      !(filters.source.includes(TORBOX_SOURCE) && torbox.has(r.sourceId)))
    return false;
  if (filters.format.length && !filters.format.some((f) => releaseFormat(r) === f || r.compression?.toUpperCase() === f.toUpperCase()))
    return false;
  if (filters.region && (r.region || "unknown") !== filters.region) return false;
  return !filters.size || sizeBucket(r.sizeBytes) === filters.size;
}
export const releaseFormat = (r: Release) => (r.assetCompression === "ZSTD" ? "ZSTD" : r.contentFormat === "LZ4" ? "LZ4" : r.format);
// Any filter that narrows the options, not just the games.
export const filtersOptions = (filters: BrowseFilters) =>
  !!(filters.platform || filters.source.length || filters.format.length || filters.region || filters.size);

// The filters a Browse dropdown can count: one value each, or several (any of them).
export type CountedFilter = "platform" | "region" | "size" | "addonType" | "hideInstalled" | "source" | "format" | "tags" | "genres" | "minimumScore" | "playtimeRange";

function matchesQuery(game: Game, query: string): boolean {
  if (!query) return true;
  if (game.title.toLowerCase().includes(query)) return true;
  if (game.baseGameTitle && game.baseGameTitle.toLowerCase().includes(query)) return true;
  for (const r of game.releases)
    if (r.titleId && r.titleId.toLowerCase().includes(query)) return true;
  return false;
}

function addFormatCounts(
  seen: Set<string>,
  r: Release,
  knownValues: ReadonlyMap<string, string>,
) {
  const fmt = releaseFormat(r);
  if (knownValues.has(fmt)) seen.add(fmt);
  if (r.compression) {
    const upper = r.compression.toUpperCase();
    const mapped = knownValues.get(upper);
    if (mapped) seen.add(mapped);
  }
}

function makeFormatLookup(values: string[]): Map<string, string> {
  const lookup = new Map<string, string>();
  for (const v of values) {
    if (!v) continue;
    lookup.set(v, v);
    lookup.set(v.toUpperCase(), v);
  }
  return lookup;
}

// Single-pass faceted count across all Browse dropdowns at once: evaluates each game once
// instead of running ~75 separate matchGames() scans.
export function allChoiceCounts(
  games: Game[],
  filters: BrowseFilters,
  favorites: ReadonlySet<string>,
  installed: ReadonlySet<string>,
  facets: Record<CountedFilter, string[]>,
  torbox: ReadonlySet<string> = new Set(),
): Record<CountedFilter, Map<string, number>> {
  const out = {
    minimumScore: new Map(facets.minimumScore.map((v) => [v, 0])),
    playtimeRange: new Map(facets.playtimeRange.map((v) => [v, 0])),
    platform: new Map(facets.platform.map((v) => [v, 0])),
    source: new Map(facets.source.map((v) => [v, 0])),
    format: new Map(facets.format.map((v) => [v, 0])),
    tags: new Map(facets.tags.map((v) => [v, 0])),
    genres: new Map(facets.genres.map((v) => [v, 0])),
    region: new Map(facets.region.map((v) => [v, 0])),
    size: new Map(facets.size.map((v) => [v, 0])),
    hideInstalled: new Map(facets.hideInstalled.map((v) => [v, 0])),
    addonType: new Map(facets.addonType.map((v) => [v, 0])),
  };
  const inc = (map: Map<string, number>, key: string) => {
    const prev = map.get(key);
    if (prev !== undefined) map.set(key, prev + 1);
  };
  const query = filters.query.trim().toLowerCase();
  const scoreThresholds = facets.minimumScore.filter(Boolean).map((v) => [v, Number(v)] as const);
  const formatLookup = makeFormatLookup(facets.format);
  const hasSourceFilter = filters.source.length > 0;
  const sourceHasTorbox = hasSourceFilter && filters.source.includes(TORBOX_SOURCE);
  const hasFormatFilter = filters.format.length > 0;
  const filterFormatsUpper = hasFormatFilter ? filters.format.map((f) => f.toUpperCase()) : null;
  const hasTagFilter = filters.tags.length > 0;
  const hasGenreFilter = (filters.genres?.length || 0) > 0;
  const hasScoreFilter = !!filters.minimumScore;
  const minScoreNum = hasScoreFilter ? Number(filters.minimumScore) : 0;
  const hasTimeFilter = !!filters.playtimeRange;

  const seenPlatform = new Set<string>();
  const seenSource = new Set<string>();
  const seenFormat = new Set<string>();
  const seenRegion = new Set<string>();
  const seenSize = new Set<string>();
  const seenTags = new Set<string>();

  for (const game of games) {
    if (!matchesQuery(game, query)) continue;
    if (filters.collection === "favorites" && !favorites.has(game.id)) continue;

    const score = game.insights?.metacritic?.score;
    const okScore = !hasScoreFilter || (score != null && score >= minScoreNum);
    const timeVal = playtimeBucket(playtime(game.insights, filters.playStyle));
    const okTime = !hasTimeFilter || timeVal === filters.playtimeRange;
    const isInstalled = installed.has(game.id);
    const okHide = !filters.hideInstalled || !isInstalled;
    const okAddon = !filters.addonType || game.addonType === filters.addonType;

    // Count game-level failures early (before touching tags/genres/releases when >1 fail).
    let gameFails = (okScore ? 0 : 1) + (okTime ? 0 : 1) + (okHide ? 0 : 1) + (okAddon ? 0 : 1);
    if (gameFails > 1) continue;

    const genres = gameGenres(game.genre);
    const okGenres = !hasGenreFilter || genres.some((g) => filters.genres.includes(g));
    if (!okGenres && ++gameFails > 1) continue;

    seenTags.clear();
    let okTags = !hasTagFilter;
    for (const r of game.releases) {
      if (r.tags) {
        for (const tag of r.tags) {
          seenTags.add(tag);
          if (!okTags && filters.tags.includes(tag)) okTags = true;
        }
      }
    }
    if (!okTags && ++gameFails > 1) continue;

    // Evaluate release-level dimensions in one pass over game.releases.
    let anyFullRelease = false;
    let anyNoPlat = false, anyNoSrc = false, anyNoFmt = false, anyNoReg = false, anyNoSize = false;
    if (gameFails === 0) {
      seenPlatform.clear();
      seenSource.clear();
      seenFormat.clear();
      seenRegion.clear();
      seenSize.clear();
    }

    for (const r of game.releases) {
      const plat = gamePlatform(r);
      const okPlat = !filters.platform || plat === filters.platform;
      const okSrc = !hasSourceFilter || filters.source.includes(r.sourceId) || (sourceHasTorbox && torbox.has(r.sourceId));
      let okFmt = !hasFormatFilter;
      if (!okFmt) {
        const rf = releaseFormat(r);
        const compUpper = r.compression?.toUpperCase();
        for (let i = 0; i < filters.format.length; i++) {
          if (rf === filters.format[i] || (compUpper && compUpper === filterFormatsUpper![i])) {
            okFmt = true;
            break;
          }
        }
      }
      const reg = r.region || "unknown";
      const okReg = !filters.region || reg === filters.region;
      const sz = sizeBucket(r.sizeBytes);
      const okSize = !filters.size || sz === filters.size;

      const relFails = (okPlat ? 0 : 1) + (okSrc ? 0 : 1) + (okFmt ? 0 : 1) + (okReg ? 0 : 1) + (okSize ? 0 : 1);
      if (relFails === 0) {
        anyFullRelease = true;
        if (gameFails > 0) break;
        anyNoPlat = anyNoSrc = anyNoFmt = anyNoReg = anyNoSize = true;
        seenPlatform.add(plat);
        seenSource.add(r.sourceId);
        if (torbox.has(r.sourceId)) seenSource.add(TORBOX_SOURCE);
        addFormatCounts(seenFormat, r, formatLookup);
        seenRegion.add(reg);
        seenSize.add(sz);
      } else if (gameFails === 0 && relFails === 1) {
        if (!okPlat) { anyNoPlat = true; seenPlatform.add(plat); }
        else if (!okSrc) {
          anyNoSrc = true;
          seenSource.add(r.sourceId);
          if (torbox.has(r.sourceId)) seenSource.add(TORBOX_SOURCE);
        } else if (!okFmt) {
          anyNoFmt = true;
          addFormatCounts(seenFormat, r, formatLookup);
        } else if (!okReg) { anyNoReg = true; seenRegion.add(reg); }
        else if (!okSize) { anyNoSize = true; seenSize.add(sz); }
      }
    }

    if (gameFails === 0) {
      if (anyNoPlat) {
        inc(out.platform, "");
        for (const v of seenPlatform) inc(out.platform, v);
      }
      if (anyNoSrc) {
        inc(out.source, "");
        for (const v of seenSource) inc(out.source, v);
      }
      if (anyNoFmt) {
        inc(out.format, "");
        for (const v of seenFormat) inc(out.format, v);
      }
      if (anyNoReg) {
        inc(out.region, "");
        for (const v of seenRegion) inc(out.region, v);
      }
      if (anyNoSize) {
        inc(out.size, "");
        for (const v of seenSize) inc(out.size, v);
      }
    }

    if (!anyFullRelease) continue;

    if (gameFails === 0 || !okScore) {
      inc(out.minimumScore, "");
      if (score != null) {
        for (const [label, threshold] of scoreThresholds)
          if (score >= threshold) inc(out.minimumScore, label);
      }
    }
    if (gameFails === 0 || !okTime) {
      inc(out.playtimeRange, "");
      if (timeVal) inc(out.playtimeRange, timeVal);
    }
    if (gameFails === 0 || !okHide) {
      inc(out.hideInstalled, "");
      if (!isInstalled) inc(out.hideInstalled, "hide");
    }
    if (gameFails === 0 || !okAddon) {
      inc(out.addonType, "");
      if (game.addonType) inc(out.addonType, game.addonType);
    }
    if (gameFails === 0 || !okTags) {
      inc(out.tags, "");
      for (const tag of seenTags) inc(out.tags, tag);
    }
    if (gameFails === 0 || !okGenres) {
      inc(out.genres, "");
      for (const genre of genres) inc(out.genres, genre);
    }
  }
  return out;
}

// How many games each choice of one filter would show, with the other filters and the search
// as they are. A multiple-choice filter counts each choice on its own; "" is its "All …" choice.
export function choiceCounts(
  games: Game[],
  filters: BrowseFilters,
  favorites: ReadonlySet<string>,
  installed: ReadonlySet<string>,
  key: CountedFilter,
  values: string[],
  torbox: ReadonlySet<string> = new Set(),
): Map<string, number> {
  const facets: Record<CountedFilter, string[]> = {
    minimumScore: [],
    playtimeRange: [],
    platform: [],
    source: [],
    format: [],
    tags: [],
    genres: [],
    region: [],
    size: [],
    hideInstalled: [],
    addonType: [],
  };
  facets[key] = values;
  return allChoiceCounts(games, filters, favorites, installed, facets, torbox)[key];
}

// The games with an option matching every filter, each with its smallest matching option, in
// catalogue order.
function matchGames(
  games: Game[],
  filters: BrowseFilters,
  favorites: ReadonlySet<string>,
  installed: ReadonlySet<string>,
  torbox: ReadonlySet<string>,
) {
  const query = filters.query.trim().toLowerCase();
  const matches: { game: Game; size: number }[] = [];
  for (const game of games) {
    if (!matchesQuery(game, query)) continue;
    if (!matchesInsights(game.insights, filters.minimumScore, filters.playtimeRange, filters.playStyle)) continue;
    if (filters.collection === "favorites" && !favorites.has(game.id)) continue;
    if (filters.hideInstalled && installed.has(game.id)) continue;
    if (filters.tags.length && !game.releases.some((r) => r.tags?.some((tag) => filters.tags.includes(tag)))) continue;
    if (filters.genres?.length && !gameGenres(game.genre).some((genre) => filters.genres.includes(genre))) continue;
    if (filters.addonType && game.addonType !== filters.addonType) continue;
    let smallest = Infinity;
    for (const r of game.releases) {
      if (releaseMatches(r, filters, torbox) && r.sizeBytes < smallest) smallest = r.sizeBytes;
    }
    if (smallest !== Infinity) matches.push({ game, size: smallest });
  }
  return matches;
}
export function browseGames(
  games: Game[],
  filters: BrowseFilters,
  favorites: ReadonlySet<string>,
  installed: ReadonlySet<string> = new Set(),
  torbox: ReadonlySet<string> = new Set(),
): Game[] {
  const matches = matchGames(games, filters, favorites, installed, torbox);
  matches.sort((a, b) => {
    switch (filters.sort) {
      case "score": case "score-desc":
        return compareKnown(a.game.insights?.metacritic?.score, b.game.insights?.metacritic?.score, filters.sort === "score-desc") || compareTitles(a.game.title, b.game.title);
      case "time": case "time-desc":
        return compareKnown(playtime(a.game.insights, filters.playStyle), playtime(b.game.insights, filters.playStyle), filters.sort === "time-desc") || compareTitles(a.game.title, b.game.title);
      case "added":
        return compareIsoDesc(a.game.addedAt, b.game.addedAt) || compareTitles(a.game.title, b.game.title);
      case "title-desc":
        return -compareTitles(a.game.title, b.game.title);
      case "release":
        return compareIsoDesc(a.game.releaseDate, b.game.releaseDate) || compareTitles(a.game.title, b.game.title);
      case "size":
        return a.size - b.size || compareTitles(a.game.title, b.game.title);
      case "size-desc":
        return b.size - a.size || compareTitles(a.game.title, b.game.title);
      default:
        return compareTitles(a.game.title, b.game.title);
    }
  });
  return matches.map((x) => x.game);
}
