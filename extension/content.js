// Finds the video that counts on this page and reports where it is, in real pixels of the page's own area.
(() => {
  let last = "", sent = 0;
  function best() {
    let pick = null, area = 0;
    for (const v of document.querySelectorAll("video")) {
      if (v.readyState < 2 || !v.videoWidth) continue;
      const r = v.getBoundingClientRect();
      const w = Math.min(r.right, innerWidth) - Math.max(r.left, 0), h = Math.min(r.bottom, innerHeight) - Math.max(r.top, 0);
      if (w < 160 || h < 90) continue;
      const a = w * h * (v.paused ? 0.25 : 1);
      if (a > area) { area = a; pick = v; }
    }
    return pick;
  }
  function report() {
    const v = document.visibilityState === "visible" ? best() : null;
    let m = {video: false};
    if (v) {
      const r = v.getBoundingClientRect(), k = devicePixelRatio;
      let x = r.left, y = r.top, w = r.width, h = r.height;
      if (getComputedStyle(v).objectFit === "contain") {   // without the black bars
        const s = Math.min(w / v.videoWidth, h / v.videoHeight), vw = v.videoWidth * s, vh = v.videoHeight * s;
        x += (w - vw) / 2; y += (h - vh) / 2; w = vw; h = vh;
      }
      let exact = true, f = window;
      try {
        while (f !== f.top && !document.fullscreenElement) {
          const b = f.frameElement.getBoundingClientRect();   // throws, or is null, when the page around is another site's
          x += b.left + f.frameElement.clientLeft; y += b.top + f.frameElement.clientTop; f = f.parent;
        }
      } catch (e) { exact = false; f = window; }
      const n = q => Math.round(q * k);
      m = {video: true, exact, x: n(x), y: n(y), w: n(w), h: n(h), iw: n(f.innerWidth), ih: n(f.innerHeight), vw: v.videoWidth, vh: v.videoHeight, paused: v.paused};
    }
    const s = JSON.stringify(m), now = Date.now();
    if (s === last && !(m.video && now - sent > 2000)) return;
    if (!m.video && last === "") return;   // nothing here, and nothing said so far
    last = s; sent = now;
    try { chrome.runtime.sendMessage(m).catch(() => {}); } catch (e) { clearInterval(timer); }   // the helper was reloaded
  }
  const soon = () => requestAnimationFrame(report);
  for (const e of ["play", "pause", "loadedmetadata", "resize", "emptied"]) document.addEventListener(e, soon, true);
  for (const e of ["scroll", "fullscreenchange"]) document.addEventListener(e, soon, {capture: true, passive: true});
  addEventListener("resize", soon);
  document.addEventListener("visibilitychange", report);
  addEventListener("pagehide", () => { if (last) { try { chrome.runtime.sendMessage({video: false}).catch(() => {}); } catch (e) {} } });
  const timer = setInterval(report, 500);
})();
