// Runs inside KWin: tells the app, on every change, which windows are where, bottom to top.
function send() {
    const o = [];
    for (const w of workspace.stackingOrder) {
        if (w.deleted || w.desktopWindow) continue;
        const g = w.frameGeometry, c = w.clientGeometry, s = w.output ? w.output.geometry : {x: 0, y: 0, width: 0, height: 0};
        o.push({id: String(w.internalId), cls: String(w.resourceClass), pid: w.pid, cap: String(w.caption), x: g.x - s.x, y: g.y - s.y, w: g.width, h: g.height, cx: c.x - g.x, cy: c.y - g.y, cw: c.width, ch: c.height,
                out: w.output ? w.output.name : "", ow: s.width, oh: s.height, full: w.fullScreen, active: w.active, normal: w.normalWindow, moving: w.move || w.resize,
                shown: !w.minimized && !w.hidden && (w.onAllDesktops || w.desktops.indexOf(workspace.currentDesktop) >= 0)});
    }
    callDBus("org.nrvideo.App", "/Windows", "org.nrvideo.Windows", "update", JSON.stringify(o));
}
function watch(w) {
    for (const s of ["frameGeometryChanged", "fullScreenChanged", "minimizedChanged", "captionChanged", "outputChanged", "desktopsChanged", "hiddenChanged",
                     "interactiveMoveResizeStarted", "interactiveMoveResizeFinished"])
        if (w[s]) w[s].connect(send);
}
for (const w of workspace.stackingOrder) watch(w);
workspace.windowAdded.connect(w => { watch(w); send(); });
workspace.windowRemoved.connect(send);
workspace.windowActivated.connect(send);
if (workspace.stackingOrderChanged) workspace.stackingOrderChanged.connect(send);
workspace.currentDesktopChanged.connect(send);
send();
