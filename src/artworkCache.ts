import { fetchArtwork } from "./api";

export type ArtKind = "cover" | "hero" | "thumbnail";
type Entry = { refs: number; bytes: number; url?: string; controller: AbortController; ready: Promise<string> };
const entries = new Map<string, Entry>();
const memoryLimit = 32 * 1024 * 1024;
const diskCacheName = "orbit-artwork-v1";
const maxDiskEntries = 256;
const maxDiskBlobBytes = 4 * 1024 * 1024;
let diskCachePromise: Promise<Cache | null> | null = null;
let pendingDiskWrites = 0;

function openDiskCache(): Promise<Cache | null> {
  if (typeof caches === "undefined") return Promise.resolve(null);
  if (!diskCachePromise) {
    diskCachePromise = caches.open(diskCacheName).catch(() => null);
  }
  return diskCachePromise;
}

function diskCacheUrl(key: string): string {
  return `/api/v1/artwork?${key}`;
}

async function readDiskCache(key: string): Promise<Blob | null> {
  try {
    const cache = await openDiskCache();
    if (!cache) return null;
    const hit = await cache.match(diskCacheUrl(key));
    if (!hit || !hit.ok) return null;
    const type = hit.headers.get("Content-Type") || "";
    if (!/^image\/(png|jpeg|webp|gif|avif)$/.test(type)) return null;
    const blob = await hit.blob();
    return blob.size > 0 ? blob : null;
  } catch {
    return null;
  }
}

async function writeDiskCache(key: string, blob: Blob, contentType: string): Promise<void> {
  if (!blob.size || blob.size > maxDiskBlobBytes) return;
  try {
    const cache = await openDiskCache();
    if (!cache) return;
    await cache.put(
      diskCacheUrl(key),
      new Response(blob, {
        status: 200,
        headers: { "Content-Type": contentType },
      }),
    );
    if (++pendingDiskWrites >= 16) {
      pendingDiskWrites = 0;
      const keys = await cache.keys();
      const overflow = keys.length - maxDiskEntries;
      if (overflow > 0) {
        await Promise.all(keys.slice(0, overflow).map((req) => cache.delete(req)));
      }
    }
  } catch {
    /* CacheStorage unavailable or full; in-memory cache still works. */
  }
}

function trim() {
  let bytes = [...entries.values()].reduce((sum, entry) => sum + entry.bytes, 0);
  for (const [key, entry] of entries) {
    if (bytes <= memoryLimit && entries.size <= 128) break;
    if (entry.refs) continue;
    entries.delete(key); bytes -= entry.bytes;
    if (entry.url) URL.revokeObjectURL(entry.url);
  }
}
// Fast initial backoff (80 ms -> 140 ms -> 240 ms -> 400 ms -> ... -> 5 s) so
// preloaded/disk-cached covers appear nearly instantaneously while avoiding tight loops.
function wait(signal: AbortSignal, attempt: number) {
  return new Promise<void>((resolve, reject) => {
    const abort = () => { clearTimeout(timer); reject(new Error("Artwork cancelled")); };
    const delay = Math.min(5000, Math.round(80 * 1.7 ** attempt));
    const timer = setTimeout(() => { signal.removeEventListener("abort", abort); resolve(); }, delay);
    signal.addEventListener("abort", abort, { once: true });
    if (signal.aborted) abort();
  });
}
// Allow up to 6 concurrent artwork fetches so visible Discover/Browse rows fill quickly.
const slots = { active: 0, waiting: [] as (() => void)[] };
// Undefined when a slot was free, so the first request starts without a wait.
function takeSlot(signal: AbortSignal): Promise<void> | undefined {
  if (slots.active < 6) { slots.active++; return undefined; }
  return new Promise<void>((resolve, reject) => {
    const go = () => { signal.removeEventListener("abort", abort); slots.active++; resolve(); };
    const abort = () => {
      const at = slots.waiting.indexOf(go);
      if (at >= 0) slots.waiting.splice(at, 1);
      reject(new Error("Artwork cancelled"));
    };
    slots.waiting.push(go);
    signal.addEventListener("abort", abort, { once: true });
    if (signal.aborted) abort();
  });
}
function freeSlot() {
  slots.active--;
  slots.waiting.shift()?.();
}
export function acquireArtwork(src: string, fallback: string | null | undefined, kind: ArtKind) {
  const query = new URLSearchParams({ src, kind });
  if (fallback?.startsWith("https://") && fallback !== src) query.set("fallback", fallback);
  const key = query.toString();
  let entry = entries.get(key);
  if (!entry) {
    const controller = new AbortController();
    entry = { refs: 0, bytes: 0, controller, ready: Promise.resolve("") };
    const current = entry;
    entries.set(key, current);
    const timeout = setTimeout(() => controller.abort(), 60000);
    current.ready = (async () => {
      // Check persistent CacheStorage first (no Bearer token in cache key, zero HTTP wait).
      const cachedBlob = await readDiskCache(key);
      if (controller.signal.aborted) throw new Error("Artwork cancelled");
      if (cachedBlob) {
        current.bytes = cachedBlob.size;
        current.url = URL.createObjectURL(cachedBlob);
        trim();
        return current.url;
      }
      // Backend fetches continue independently of a particular tile. Poll only
      // while a visible component needs them; no browser connection waits on a CDN.
      for (let attempt = 0; attempt < 100; attempt++) {
        const queued = takeSlot(controller.signal);
        if (queued) await queued;
        let blob: Blob | null = null;
        let contentType = "";
        try {
          const response = await fetchArtwork(query, controller.signal);
          if ([202, 401, 503].includes(response.status)) await response.arrayBuffer();
          else if (!response.ok || !/^image\/(png|jpeg|webp|gif|avif)$/.test(contentType = response.headers.get("Content-Type") || ""))
            throw new Error("Artwork unavailable");
          else blob = await response.blob();
        } finally { freeSlot(); }
        if (!blob) { await wait(controller.signal, attempt); continue; }
        if (controller.signal.aborted) throw new Error("Artwork cancelled");
        void writeDiskCache(key, blob, contentType);
        current.bytes = blob.size; current.url = URL.createObjectURL(blob);
        trim(); return current.url;
      }
      throw new Error("Artwork unavailable");
    })().catch(error => { if (entries.get(key) === current) entries.delete(key); throw error; }).finally(() => clearTimeout(timeout));
  } else { entries.delete(key); entries.set(key, entry); }
  entry.refs++;
  let released = false;
  return {
    ready: entry.ready,
    release() {
      if (released) return;
      released = true; entry.refs--;
      if (!entry.refs && !entry.url) {
        entry.controller.abort();
        if (entries.get(key) === entry) entries.delete(key);
      }
      trim();
    },
  };
}
