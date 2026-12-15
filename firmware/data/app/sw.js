// Samo cache aplikacijske lupine (ne podatkov naprav) - naprave se vedno
// klicejo v zivo prek omrezja, nikoli iz cacha.
const CACHE = "powerguard-shell-v1";
const SHELL = ["./index.html", "./manifest.json"];

self.addEventListener("install", e => {
  e.waitUntil(caches.open(CACHE).then(c => c.addAll(SHELL)));
});

self.addEventListener("fetch", e => {
  const url = new URL(e.request.url);
  if (url.origin !== location.origin) return;  // naprave na LAN-u - nikoli iz SW cacha
  e.respondWith(
    caches.match(e.request).then(cached => cached || fetch(e.request))
  );
});
