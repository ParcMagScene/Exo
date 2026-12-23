/// <reference lib="webworker" />

declare const __SW_BUILD_ID__: string;

const sw = self as unknown as ServiceWorkerGlobalScope;
const BUILD_ID = typeof __SW_BUILD_ID__ === 'string' ? __SW_BUILD_ID__ : 'dev';
const SHELL_CACHE = `exo-shell-${BUILD_ID}`;
const RUNTIME_CACHE = `exo-runtime-${BUILD_ID}`;
const SHELL_URLS = [
  '/',
  '/index.html',
  '/manifest.webmanifest',
  '/icons/icon-192.png',
  '/icons/icon-512.png',
];

function isCacheable(response: Response): boolean {
  return response.ok && response.type === 'basic';
}

function isRuntimeAsset(pathname: string): boolean {
  return (
    pathname.startsWith('/assets/') ||
    pathname.startsWith('/icons/') ||
    pathname === '/manifest.webmanifest'
  );
}

sw.addEventListener('install', (event) => {
  event.waitUntil(
    (async () => {
      const cache = await caches.open(SHELL_CACHE);
      await cache.addAll(SHELL_URLS.map((url) => new Request(url, { cache: 'reload' })));
      // Pas de skipWaiting ici : la mise à jour attend l'accord de l'utilisateur.
    })(),
  );
});

sw.addEventListener('activate', (event) => {
  event.waitUntil(
    (async () => {
      const keys = await caches.keys();
      await Promise.all(
        keys
          .filter(
            (key) =>
              key.startsWith('exo-') && key !== SHELL_CACHE && key !== RUNTIME_CACHE,
          )
          .map((key) => caches.delete(key)),
      );
      await sw.clients.claim();
    })(),
  );
});

sw.addEventListener('message', (event) => {
  const data = (event as ExtendableMessageEvent).data as { type?: string } | undefined;
  if (data?.type === 'SKIP_WAITING') {
    void sw.skipWaiting();
  }
});

sw.addEventListener('fetch', (event) => {
  const request = event.request;
  if (request.method !== 'GET') return;
  const url = new URL(request.url);
  if (url.origin !== sw.location.origin) return;
  if (url.pathname.startsWith('/api/') || url.pathname.startsWith('/health/')) return;

  if (request.mode === 'navigate') {
    event.respondWith(
      (async () => {
        try {
          const response = await fetch(request);
          if (isCacheable(response)) {
            const cache = await caches.open(SHELL_CACHE);
            void cache.put('/index.html', response.clone());
          }
          return response;
        } catch {
          const cache = await caches.open(SHELL_CACHE);
          return (
            (await cache.match('/index.html')) ??
            (await cache.match('/')) ??
            Response.error()
          );
        }
      })(),
    );
    return;
  }

  if (!isRuntimeAsset(url.pathname)) return;

  event.respondWith(
    (async () => {
      const cache = await caches.open(RUNTIME_CACHE);
      const cached = await cache.match(request);
      const network = fetch(request)
        .then((response) => {
          if (isCacheable(response)) void cache.put(request, response.clone());
          return response;
        })
        .catch(() => undefined);
      if (cached) return cached;
      const fresh = await network;
      return fresh ?? Response.error();
    })(),
  );
});

export {};
