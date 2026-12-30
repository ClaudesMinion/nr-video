// Clicks every control of the settings window and looks whether its setting followed. Runs without a screen and without the engine.
#define main app_main
#include "main.cpp"
#undef main
#include <cstdio>
#include <QTemporaryDir>
#include <QDir>

static int bad = 0, done = 0;
static void expect(bool ok, const QString& what) { ++done; if (!ok) { ++bad; std::printf("WRONG: %s\n", qUtf8Printable(what)); } }

int main(int argc, char** argv) {
    QTemporaryDir own;   // settings, socket and message bus of its own: the real app is not touched
    for (const char* v : {"XDG_CONFIG_HOME", "XDG_RUNTIME_DIR", "HOME"}) qputenv(v, own.path().toUtf8());
    qputenv("QT_QPA_PLATFORM", "offscreen"); qputenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent");
    QApplication app(argc, argv);
    app.setStyle("Fusion"); app.setStyleSheet(kStyle);
    Controller c;
    Window w(c);
    w.show();
    const auto row = [&](const QString& name) -> QWidget* {
        for (auto* l : w.findChildren<QLabel*>("name")) if (l->text() == name) return l->parentWidget();
        expect(false, "no row " + name);
        return nullptr;
    };
    const auto pills = [&](const QString& name, const char* key, const QStringList& values) {
        auto* r = row(name); if (!r) return;
        const auto b = r->findChildren<QPushButton*>("pill");
        expect(b.size() == values.size(), name + ": number of buttons");
        for (int i = 0; i < std::min(b.size(), values.size()); ++i) {
            b[i]->click();
            int checked = 0; for (auto* q : b) checked += q->isChecked();
            expect(c.value(key).toString() == values[i] && b[i]->isChecked() && checked == 1, name + " = " + values[i]);
            expect(b[i]->fontMetrics().horizontalAdvance(b[i]->text()) <= b[i]->width() - 4, name + ": text cut off: " + b[i]->text());
        }
    };
    const auto flip = [&](const QString& name, const char* key) {
        auto* r = row(name); if (!r) return;
        auto* b = r->findChild<QAbstractButton*>(); const bool was = c.value(key).toBool();
        b->click(); expect(c.value(key).toBool() == !was && b->isChecked() == !was, name + " flips");
        b->click(); expect(c.value(key).toBool() == was && b->isChecked() == was, name + " flips back");
    };
    const auto slide = [&](const QString& name, const char* key) {
        auto* r = row(name); if (!r) return;
        for (int v : {0, 37, 100}) { r->findChild<QSlider*>()->setValue(v); expect(std::abs(c.value(key).toDouble() * 100 - v) < 0.01, name + " = " + QString::number(v)); }
    };
    pills("Method", "upscaler", {"fsr4", "spatial", "off"});
    pills("Super resolution", "super", {"auto", "1", "1.25", "1.5", "2"});
    pills("Assumed size", "video", {"480", "720", "1080", "1440", "2160"});
    expect(c.value("quiet").toBool(), "Quiet is on by default");
    row("Quiet")->findChild<QAbstractButton*>()->click();
    pills("LSFG", "frames", {"1", "2", "3"});
    pills("Quality", "quality", {"6", "1"});
    {   // Full only where its files are; Quiet does not hold it back
        const auto b = row("Network")->findChildren<QPushButton*>("pill");
        expect(c.value("network") == "efficient" && b[0]->isChecked() && !b[1]->isEnabled(), "Efficient by default, Full greyed without its files");
        c.setValue("network", "full"); expect(c.used("network") == "efficient", "Full without its files: Efficient is used"); c.setValue("network", "efficient");
        const QString d = own.path() + "/.local/share/everlit/", n = "CC_SILVER_AARDWOLD_OPTIMIZED";
        for (const QString& p : {d + "root/dlssnr-amd/" + n, d + "root/dlssnr-amd/" + n + "-ultra", d + "weights/310.9.16/" + n + ".bin", d + "weights/310.9.16/" + n + "_INT4.bin"}) QDir().mkpath(p);
        c.line("quiet 1");   // the window looks again
        pills("Network", "network", {"efficient", "full"});
        expect(c.used("network") == "full", "Full is used");
        row("Quiet")->findChild<QAbstractButton*>()->click(); expect(c.used("network") == "full" && b[1]->isEnabled(), "Full with Quiet"); row("Quiet")->findChild<QAbstractButton*>()->click();
        b[0]->click();
    }
    flip("Neural rendering", "nr"); flip("Steady lighting", "steady"); flip("Sound in step", "sound");
    slide("Sharpening", "sharpness"); slide("Strength", "strength"); slide("Compare", "compare");
    if (auto* r = row("Neural rendering")) {   // without NR its settings are out of reach
        auto* b = r->findChild<QAbstractButton*>();
        if (!b->isChecked()) b->click();
        expect(row("Quality")->isEnabled(), "quality usable with NR");
        b->click(); expect(!row("Quality")->isEnabled() && !row("Network")->isEnabled() && !row("Strength")->isEnabled(), "quality greyed out without NR");
    }
    for (int old : {5, 4, 3, 2, 6}) { c.setValue("quality", old); expect(c.value("quality").toInt() == 6, "an old mode becomes Performance"); }
    {   // Quiet holds two of them down, and gives the own choice back
        const auto pill = [&](const char* r, const QString& t) -> QPushButton* { for (auto* b : row(r)->findChildren<QPushButton*>("pill")) if (b->text() == t) return b; return nullptr; };
        auto* q = row("Quiet")->findChild<QAbstractButton*>();
        if (auto* n = row("Neural rendering")->findChild<QAbstractButton*>(); !n->isChecked()) n->click();
        if (q->isChecked()) q->click();
        pill("Quality", "Native")->click(); pill("LSFG", "3×")->click();
        expect(c.used("quality").toInt() == 1 && c.used("frames").toInt() == 3, "Native and 3x without Quiet");
        q->click();
        expect(c.used("quality").toInt() == 6 && c.used("frames").toInt() == 2, "Performance and 2x with Quiet");
        expect(pill("Quality", "Performance")->isChecked() && !pill("Quality", "Native")->isEnabled() && pill("LSFG", "2×")->isChecked() && !pill("LSFG", "3×")->isEnabled(), "the window shows it");
        pill("LSFG", "Off")->click(); expect(c.used("frames").toInt() == 1, "LSFG off stays off"); 
        pill("LSFG", "2×")->click(); expect(c.used("frames").toInt() == 2 && pill("LSFG", "2×")->isEnabled(), "2x usable");
        c.setValue("frames", 3); q->click();
        expect(c.used("quality").toInt() == 1 && c.used("frames").toInt() == 3 && pill("Quality", "Native")->isChecked() && pill("LSFG", "3×")->isChecked() && pill("LSFG", "3×")->isEnabled(), "the own choice is back");
        c.setValue("quality", 6);
    }
    flip("Quiet", "quiet");
    c.line("quiet 0"); expect(!row("Quiet")->isEnabled(), "Quiet greyed without permission"); c.line("quiet 1"); expect(row("Quiet")->isEnabled(), "Quiet usable again");
    flip("Auto HDR", "hdr");
    expect(c.value("peak").toInt() == 600 && c.value("paper").toInt() == 203 && !c.value("hdr").toBool(), "HDR defaults");
    if (auto *r = row("Auto HDR"), *peak = row("Peak"), *paper = row("Paper white"); r && peak && paper) {
        auto* b = r->findChild<QAbstractButton*>();
        expect(!peak->isEnabled() && !paper->isEnabled(), "peak and paper white greyed while Auto HDR is off");
        b->click(); expect(peak->isEnabled() && paper->isEnabled(), "peak and paper white usable with Auto HDR");
        const auto nits = [&](QWidget* w, const char* key, int from, int to) {
            auto* s = w->findChild<QSlider*>(); expect(s->minimum() == from && s->maximum() == to, QString(key) + ": range");
            for (int v : {from, (from + to) / 2, to}) { s->setValue(v); expect(c.value(key).toInt() == v && w->findChild<QLabel*>("value")->text() == QString::number(v) + " nits", QString(key) + " = " + QString::number(v)); }
        };
        nits(peak, "peak", 300, 2000); nits(paper, "paper", 80, 500);
        expect(r->toolTip() == "Shows SDR video in HDR", "tooltip of Auto HDR");
        c.line("hdr 0"); expect(!r->isEnabled() && !peak->isEnabled() && !paper->isEnabled() && r->toolTip() == "Turn on HDR in the display settings", "greyed without HDR");
        c.line("hdr 1"); expect(r->isEnabled() && peak->isEnabled(), "usable again with HDR");
        b->click();
    }
    if (argc > 1) w.grab().save(argv[1]);
    std::printf("%d checks, %d wrong\n", done, bad);
    return bad ? 1 : 0;
}
