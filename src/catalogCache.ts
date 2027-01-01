import type { Game } from "./types";

// Persistent IndexedDB snapshot of the parsed catalogue for instant cold-start
// stale-while-revalidate hydration. Degrades silently when IndexedDB is blocked
// or unavailable (e.g. private browsing / restricted console webviews).
const DB_NAME = "orbit-store-catalog-v1";
const STORE_NAME = "snapshots";
const DB_VERSION = 1;
const OPEN_TIMEOUT_MS = 1200;

export type CatalogSlot = "index" | "addons";

export interface CachedCatalogSnapshot {
  catalogKey: string;
  etag: string;
  revision: number;
  games: Game[];
  savedAt: number;
}

let dbPromise: Promise<IDBDatabase | null> | null = null;

function openDb(): Promise<IDBDatabase | null> {
  if (typeof indexedDB === "undefined") return Promise.resolve(null);
  if (!dbPromise) {
    dbPromise = new Promise<IDBDatabase | null>((resolve) => {
      let settled = false;
      const done = (db: IDBDatabase | null) => {
        if (settled) return;
        settled = true;
        clearTimeout(timer);
        resolve(db);
      };
      const timer = setTimeout(() => done(null), OPEN_TIMEOUT_MS);
      try {
        const req = indexedDB.open(DB_NAME, DB_VERSION);
        req.onupgradeneeded = () => {
          const db = req.result;
          if (!db.objectStoreNames.contains(STORE_NAME)) {
            db.createObjectStore(STORE_NAME);
          }
        };
        req.onsuccess = () => {
          const db = req.result;
          db.onversionchange = () => {
            db.close();
            dbPromise = null;
          };
          done(db);
        };
        req.onerror = () => done(null);
        req.onblocked = () => done(null);
      } catch {
        done(null);
      }
    });
  }
  return dbPromise;
}

export async function readCatalogCache(
  slot: CatalogSlot,
): Promise<CachedCatalogSnapshot | null> {
  try {
    const db = await openDb();
    if (!db) return null;
    return await new Promise<CachedCatalogSnapshot | null>((resolve) => {
      try {
        const tx = db.transaction(STORE_NAME, "readonly");
        const req = tx.objectStore(STORE_NAME).get(slot);
        req.onsuccess = () => {
          const value = req.result as Partial<CachedCatalogSnapshot> | undefined;
          if (
            value &&
            typeof value.catalogKey === "string" &&
            typeof value.etag === "string" &&
            typeof value.revision === "number" &&
            Array.isArray(value.games) &&
            value.games.length > 0
          ) {
            resolve(value as CachedCatalogSnapshot);
          } else {
            resolve(null);
          }
        };
        req.onerror = () => resolve(null);
        tx.onabort = () => resolve(null);
      } catch {
        resolve(null);
      }
    });
  } catch {
    return null;
  }
}

export async function writeCatalogCache(
  slot: CatalogSlot,
  snapshot: CachedCatalogSnapshot,
): Promise<void> {
  try {
    const db = await openDb();
    if (!db) return;
    await new Promise<void>((resolve) => {
      try {
        const tx = db.transaction(STORE_NAME, "readwrite");
        tx.objectStore(STORE_NAME).put(snapshot, slot);
        tx.oncomplete = () => resolve();
        tx.onerror = () => resolve();
        tx.onabort = () => resolve();
      } catch {
        resolve();
      }
    });
  } catch {
    /* Persistent cache is best-effort only. */
  }
}

export async function clearCatalogCache(): Promise<void> {
  try {
    const db = await openDb();
    if (!db) return;
    await new Promise<void>((resolve) => {
      try {
        const tx = db.transaction(STORE_NAME, "readwrite");
        tx.objectStore(STORE_NAME).clear();
        tx.oncomplete = () => resolve();
        tx.onerror = () => resolve();
        tx.onabort = () => resolve();
      } catch {
        resolve();
      }
    });
  } catch {
    /* Ignore cleanup errors. */
  }
}
