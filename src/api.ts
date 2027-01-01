import { t } from "./i18n";

const tokenKey = "orbit.pairing.v1";
let token = (() => {
  try {
    return localStorage.getItem(tokenKey) || "";
  } catch {
    return "";
  }
})();
export function setToken(value: string) {
  token = value;
  try {
    localStorage.setItem(tokenKey, value);
  } catch {
    /* Session-only pairing remains usable. */
  }
}
// Artwork uses the same pairing authority as every other API call. Keep tokens
// in headers, never in image URLs or persistent artwork files.
export function fetchArtwork(query: URLSearchParams, signal: AbortSignal) {
  return fetch(`/api/v1/artwork?${query}`, {
    headers: token ? { Authorization: `Bearer ${token}` } : {}, signal,
  });
}
export class ApiError extends Error {
  constructor(
    message: string,
    public status: number,
    public retryAfter?: number,
  ) {
    super(message);
  }
}
export function getToken() {
  return token;
}
export type ConditionalApiResult<T> =
  | { status: 200; data: T; etag: string }
  | { status: 304; etag: string };

// Conditional GET with ETag / If-None-Match support for 304 Not Modified responses.
export async function apiWithEtag<T>(
  path: string,
  { timeoutMs = 12000, etag = "" }: { timeoutMs?: number; etag?: string } = {},
): Promise<ConditionalApiResult<T>> {
  const controller = new AbortController();
  const timeout = setTimeout(() => controller.abort(), timeoutMs);
  try {
    const response = await fetch(`/api/v1${path}`, {
      method: "GET",
      headers: {
        ...(token ? { Authorization: `Bearer ${token}` } : {}),
        ...(etag ? { "If-None-Match": etag } : {}),
      },
      signal: controller.signal,
    });
    const responseEtag = response.headers.get("ETag") || etag;
    if (response.status === 304) {
      return { status: 304, etag: responseEtag };
    }
    const data = await response.json();
    if (!response.ok)
      throw new ApiError(
        t(data.error || "Orbit could not complete this request."),
        response.status,
        typeof data.retryAfter === "number" ? data.retryAfter : undefined,
      );
    return { status: 200, data: data as T, etag: responseEtag };
  } finally {
    clearTimeout(timeout);
  }
}

// A slow Wi-Fi phone needs longer than 12 s for the whole game list.
export async function api<T>(path: string, body?: unknown, { timeoutMs = 12000 }: { timeoutMs?: number } = {}): Promise<T> {
  const controller = new AbortController();
  const timeout = setTimeout(() => controller.abort(), timeoutMs);
  try {
    const response = await fetch(`/api/v1${path}`, {
      method: body === undefined ? "GET" : "POST",
      headers: {
        ...(token ? { Authorization: `Bearer ${token}` } : {}),
        ...(body === undefined ? {} : { "Content-Type": "application/json" }),
      },
      body: body === undefined ? undefined : JSON.stringify(body),
      signal: controller.signal,
    });
    const data = await response.json();
    if (!response.ok)
      // Orbit's fixed messages are catalogue keys, so they arrive translated.
      throw new ApiError(
        t(data.error || "Orbit could not complete this request."),
        response.status,
        typeof data.retryAfter === "number" ? data.retryAfter : undefined,
      );
    return data as T;
  } finally {
    clearTimeout(timeout);
  }
}
