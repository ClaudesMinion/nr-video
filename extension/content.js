// Finds the video that counts on this page and reports where it is, in real pixels of the page's own area, and how many frames a second it shows.
(() => {
  let last = "", sent = 0;
  let watched = null, frames = [], rate = 0;
  function best() {
    let pick = null, area = 0;
    for (const v of document.querySelectorAll("video")) {
      if (v.readyState < (v === watched ? 1 : 2) || !v.videoWidth) continue;   // the one being watched stays while it seeks
      const r = v.getBoundingClientRect();
      const w = Math.min(r.right, innerWidth) - Math.max(r.left, 0), h = Math.min(r.bottom, innerHeight) - Math.max(r.top, 0);
      if (w < 160 || h < 90) continue;
      const a = w * h * (v.paused ? 0.25 : 1);
      if (a > area) { area = a; pick = v; }
    }
    return pick;
  }
  // The rate of the picked video, from its frames of the last 2 seconds: when each belongs in the video, and how many were shown until then.
  function watch(v) {
    if (v === watched) return;
    watched = v; frames = []; rate = 0;
    if (!v || !v.requestVideoFrameCallback) return;
    v.addEventListener("seeking", () => { if (v === watched) { frames = []; rate = 0; } });
    const next = (now, m) => {
      if (v !== watched) return;
      const last = frames[frames.length - 1];
      if (last && (m.mediaTime <= last.t || m.presentedFrames <= last.n)) frames = [];   // looped, or jumped back
      frames.push({t: m.mediaTime, n: m.presentedFrames});
      while (m.mediaTime - frames[0].t > 2) frames.shift();
      if (frames.length === 14 && !rate) soon();
      v.requestVideoFrameCallback(next);
    };
    v.requestVideoFrameCallback(next);
  }
  function fps(v) {
    if (v.paused || v.seeking || v.ended || v !== watched) { frames = []; return rate = 0; }
    const first = frames[0], last = frames[frames.length - 1];
    if (frames.length < 13 || last.t - first.t < 0.4) return rate;     // nothing yet, or what was known before
    const gaps = [];
    for (let i = 1; i < frames.length; ++i) gaps.push({s: frames[i].t - frames[i - 1].t, n: frames[i].n - frames[i - 1].n});
    const one = gaps.map(g => g.s / g.n).sort((a, b) => a - b)[gaps.length >> 1];
    let count = 0;
    for (const g of gaps) {
      const n = Math.max(1, Math.round(g.s / one));                    // a frame that was dropped leaves a gap of two
      if (Math.abs(g.s / n - one) > Math.max(one * 0.1, 0.0015)) return rate = 0;   // the video's own rate varies
      count += n;
    }
    let f = count / (last.t - first.t);
    // The times are often in whole milliseconds, so f wavers a little: the usual rate it stands for, or the one from before.
    const usual = [24, 25, 30, 48, 50, 60, 120].flatMap(r => [r, r / 1.001]).reduce((a, b) => Math.abs(b - f) < Math.abs(a - f) ? b : a);
    if (Math.abs(usual / f - 1) < 0.001) f = usual;
    f *= v.playbackRate;
    if (!rate || Math.abs(f / rate - 1) > 0.0008) rate = f;
    return rate;
  }
  function report() {
    const v = document.visibilityState === "visible" ? best() : null;
    watch(v);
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
      m = {video: true, exact, x: n(x), y: n(y), w: n(w), h: n(h), iw: n(f.innerWidth), ih: n(f.innerHeight), vw: v.videoWidth, vh: v.videoHeight, paused: v.paused, fps: Math.round(fps(v) * 1000) / 1000};
    }
    const s = JSON.stringify(m), now = Date.now();
    if (s === last && !(m.video && now - sent > 2000)) return;
    if (!m.video && last === "") return;   // nothing here, and nothing said so far
    last = s; sent = now;
    try { chrome.runtime.sendMessage(m).catch(() => {}); } catch (e) { clearInterval(timer); }   // the helper was reloaded
  }
  const soon = () => requestAnimationFrame(report);
  for (const e of ["play", "pause", "loadedmetadata", "resize", "emptied", "seeking", "ratechange"]) document.addEventListener(e, soon, true);
  for (const e of ["scroll", "fullscreenchange"]) document.addEventListener(e, soon, {capture: true, passive: true});
  addEventListener("resize", soon);
  document.addEventListener("visibilitychange", report);
  addEventListener("pagehide", () => { if (last) { try { chrome.runtime.sendMessage({video: false}).catch(() => {}); } catch (e) {} } });
  const timer = setInterval(report, 500);
})();
