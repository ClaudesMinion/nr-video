// Passes what the pages report on to the app, through its small native helper.
let port = null, retry = 0;
function connect() {
  if (port || Date.now() < retry) return port;
  try {
    port = chrome.runtime.connectNative("org.nrvideo.host");
    port.onDisconnect.addListener(() => { void chrome.runtime.lastError; port = null; retry = Date.now() + 5000; });
  } catch (e) { port = null; retry = Date.now() + 5000; }
  return port;
}
function send(m) { const p = connect(); if (p) try { p.postMessage(m); } catch (e) { port = null; } }
chrome.runtime.onMessage.addListener((m, from) => {
  if (!from.tab) return;
  send({...m, tab: from.tab.id, frame: from.frameId, title: from.tab.title || ""});
});
chrome.tabs.onRemoved.addListener(tab => send({tab, frame: -1, video: false}));
