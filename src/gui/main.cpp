// NR Video: the window with the settings, and the icon in the taskbar.
#include "controller.hpp"
#include <QAbstractButton>
#include <QApplication>
#include <QButtonGroup>
#include <QCloseEvent>
#include <QDBusConnection>
#include <QDBusInterface>
#include <QDesktopServices>
#include <QFocusEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QSlider>
#include <QSystemTrayIcon>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidget>

// Neutral grays with one accent, the same as the Everlit menu
static const char* kStyle = R"(
QWidget#window { background: #202022; }
QLabel { color: #f0f0f1; }
QLabel#status { font-size: 15pt; font-weight: 600; }
QLabel#detail, QLabel#value, QLabel#state { color: #a0a0a6; }
QLabel#caps { color: #a0a0a6; font-size: 8pt; font-weight: 600; letter-spacing: 1px; }
QLabel#name { color: #c4c4c9; }
QLabel#name:disabled, QLabel#value:disabled { color: #606066; }
QFrame#rule { background: #404044; max-height: 1px; min-height: 1px; border: none; }
QPushButton#pill { color: #a0a0a6; background: transparent; border: 1px solid #404044; border-radius: 6px; padding: 0 8px; min-height: 26px; max-height: 26px; }
QPushButton#pill:hover { background: #2e2e31; color: #f0f0f1; }
QPushButton#pill:checked { background: #46464b; border-color: #46464b; color: #f0f0f1; }
QPushButton#pill:disabled { color: #606066; border-color: #303034; background: transparent; }
QPushButton#pill:checked:disabled { background: #303034; }
QPushButton#flat { color: #c4c4c9; background: transparent; border: 1px solid #404044; border-radius: 6px; padding: 0 12px; min-height: 26px; max-height: 26px; }
QPushButton#flat:hover { background: #2e2e31; color: #f0f0f1; }
QSlider { min-height: 26px; max-height: 26px; }
QSlider::groove:horizontal { height: 4px; border-radius: 2px; background: #404044; }
QSlider::sub-page:horizontal { height: 4px; border-radius: 2px; background: #ed1c24; }
QSlider::handle:horizontal { width: 14px; height: 14px; margin: -5px 0; border-radius: 7px; background: #f0f0f1; }
QSlider::sub-page:horizontal:disabled { background: #606066; }
QSlider::handle:horizontal:disabled { background: #808086; }
QToolTip { color: #f0f0f1; background: #303034; border: 1px solid #404044; padding: 6px; }
QMenu { color: #f0f0f1; background: #303034; border: 1px solid #404044; padding: 4px; }
QMenu::item { padding: 6px 22px; border-radius: 4px; }
QMenu::item:selected { background: #46464b; }
QMenu::separator { height: 1px; background: #404044; margin: 4px 8px; }
)";

// An on/off switch, red when on
class Switch : public QAbstractButton {
public:
    explicit Switch(bool large = false) : w_(large ? 52 : 40), h_(large ? 28 : 22) { setCheckable(true); setCursor(Qt::PointingHandCursor); setFocusPolicy(Qt::TabFocus); }
    QSize sizeHint() const override { return {w_ + 4, h_ + 4}; }
protected:
    void focusInEvent(QFocusEvent* e) override { keys_ = e->reason() == Qt::TabFocusReason || e->reason() == Qt::BacktabFocusReason; QAbstractButton::focusInEvent(e); }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this); p.setRenderHint(QPainter::Antialiasing);
        const QRectF r((width() - w_) / 2.0, (height() - h_) / 2.0, w_, h_);
        const bool on = isChecked(), live = isEnabled();
        p.setPen(Qt::NoPen);
        p.setBrush(!live ? QColor(0x30, 0x30, 0x34) : on ? QColor(0xed, 0x1c, 0x24) : QColor(0x46, 0x46, 0x4b));
        p.drawRoundedRect(r, h_ / 2.0, h_ / 2.0);
        const qreal d = h_ - 6;
        p.setBrush(!live ? QColor(0x60, 0x60, 0x66) : on ? QColor(0xf0, 0xf0, 0xf1) : QColor(0xc4, 0xc4, 0xc9));
        p.drawEllipse(QRectF(on ? r.right() - d - 3 : r.left() + 3, r.top() + 3, d, d));
        if (hasFocus() && keys_) { p.setBrush(Qt::NoBrush); p.setPen(QPen(QColor(0xf0, 0xf0, 0xf1), 1)); p.drawRoundedRect(r.adjusted(-1.5, -1.5, 1.5, 1.5), h_ / 2.0 + 1.5, h_ / 2.0 + 1.5); }
    }
private:
    int w_, h_;
    bool keys_ = false;
};

class Window : public QWidget {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.nrvideo.Window")
public:
    explicit Window(Controller& c) : c_(c) {
        setObjectName("window");
        setWindowTitle("NR Video");
        setWindowIcon(QIcon(":/on.svg"));
        all_ = new QVBoxLayout(this);
        all_->setSpacing(6); all_->setContentsMargins(20, 18, 20, 18);

        auto* head = new QHBoxLayout;
        auto* text = new QVBoxLayout; text->setSpacing(2);
        status_ = named(new QLabel, "status"); detail_ = named(new QLabel, "detail");
        detail_->setMinimumHeight(detail_->fontMetrics().height() * 2 + 2);
        detail_->setAlignment(Qt::AlignTop);
        text->addWidget(status_); text->addWidget(detail_);
        power_ = new Switch(true);
        power_->setToolTip("Enhance videos");
        connect(power_, &QAbstractButton::clicked, &c_, &Controller::setOn);
        head->addLayout(text, 1); head->addWidget(power_, 0, Qt::AlignTop);
        all_->addLayout(head);

        section("UPSCALING");
        row("Method", pills("upscaler", {{"FSR 4", "fsr4"}, {"Simple", "spatial"}, {"Off", "off"}}),
            "FSR 4, a simple Lanczos enlargement, or none.");
        row("Super resolution", pills("super", {{"Auto", "auto"}, {"Off", "1"}, {"1.25×", "1.25"}, {"1.5×", "1.5"}, {"2×", "2"}}),
            "FSR 4 enlarges the video past the size it is shown at, then it is shrunk back.\nAuto: 1.5×, less when the video's frame rate leaves no time for it.");
        row("Sharpening", slider("sharpness"));
        row("Assumed size", pills("video", {{"480p", 480}, {"720p", 720}, {"1080p", 1080}, {"1440p", 1440}, {"4K", 2160}}),
            "Used only when the video's own resolution is not known.\nLocal files, and browsers with the helper, tell it by themselves.");

        section("NEURAL RENDERING");
        auto* nr = toggle("nr");
        row("Neural rendering", nr, "One pass of neural rendering on the video.");
        needNr_ << (network_ = row("Network", pills("network", {{"Efficient", "efficient"}, {"Full", "full"}})));
        needNr_ << row("Quality", quality_ = pills("quality", {{"Performance", 6}, {"Native", 1}}),
            "Performance: a smaller network picture, much less work.\nNative: every pixel, about five times the work.");
        needNr_ << row("Strength", slider("strength"));
        needNr_ << row("Steady lighting", toggle("steady"), "Less flicker.");
        connect(nr, &QAbstractButton::toggled, this, &Window::dim);

        section("FRAME GENERATION");
        row("LSFG", frames_ = pills("frames", {{"Off", 1}, {"2×", 2}, {"3×", 3}}),
            "Lossless Scaling makes frames in between: 30 a second become 60 or 90.\nThe picture comes a little later for it; the sound is held back to match.\nNeeds Lossless Scaling from Steam and lsfg-vk 2.");

        section("PLAYBACK");
        row("Sound in step", toggle("sound"), "Holds the sound back by the picture's delay.\nMeasured all the time and adjusted over four seconds.\nIn a browser it applies to the sound of all its tabs.");
        quiet_ = row("Quiet", toggle("quiet"));
        connect(quiet_->findChild<QAbstractButton*>(), &QAbstractButton::toggled, this, &Window::dim);
        row("Compare", slider("compare"), "Left of the line: the player's own picture.");

        section("HDR");
        hdr_ = row("Auto HDR", toggle("hdr"));
        connect(hdr_->findChild<QAbstractButton*>(), &QAbstractButton::toggled, this, &Window::dim);
        needHdr_ << row("Peak", slider("peak", 300, 2000), "Your display's brightest white");
        needHdr_ << row("Paper white", slider("paper", 80, 500), "Match the brightness of the page around the video");

        all_->addSpacing(8); all_->addWidget(rule()); all_->addSpacing(4);
        auto* open = named(new QPushButton("Show folder"), "flat");
        open->setCursor(Qt::PointingHandCursor);
        connect(open, &QPushButton::clicked, this, [] { QDesktopServices::openUrl(QUrl::fromLocalFile(QCoreApplication::applicationDirPath() + "/extension")); });
        helper_ = named(new QLabel, "state");
        auto* foot = new QWidget; auto* fl = new QHBoxLayout(foot); fl->setContentsMargins(0, 0, 0, 0); fl->setSpacing(10);
        fl->addWidget(helper_, 1); fl->addWidget(open);
        row("Browser helper", foot, "Tells the app where the video is in a page and how large it really is.\nWithout it, a video in a page is found by its movement.");
        all_->addStretch();

        toggle_ = menu_.addAction("Enhance videos");
        toggle_->setCheckable(true);
        connect(toggle_, &QAction::triggered, &c_, &Controller::setOn);
        connect(menu_.addAction("Settings…"), &QAction::triggered, this, &Window::present);
        menu_.addSeparator();
        connect(menu_.addAction("Quit"), &QAction::triggered, qApp, &QApplication::quit);
        tray_.setContextMenu(&menu_);
        connect(&tray_, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason r) {
            if (r == QSystemTrayIcon::Trigger) { if (isVisible() && isActiveWindow()) hide(); else present(); }
            else if (r == QSystemTrayIcon::MiddleClick) c_.setOn(!c_.on());
        });
        connect(&c_, &Controller::changed, this, &Window::refresh);
        refresh();
        tray_.show();
        setFixedWidth(500);
    }

public Q_SLOTS:
    Q_SCRIPTABLE void present() { show(); raise(); activateWindow(); }
    Q_SCRIPTABLE void toggle() { c_.setOn(!c_.on()); }
    Q_SCRIPTABLE void quit() { qApp->quit(); }

protected:
    void closeEvent(QCloseEvent* e) override { if (QSystemTrayIcon::isSystemTrayAvailable()) { hide(); e->ignore(); } else qApp->quit(); }

private:
    template <class T> static T* named(T* w, const char* name) { w->setObjectName(name); return w; }
    static QWidget* rule() { auto* r = new QFrame; r->setObjectName("rule"); return r; }
    void section(const char* title) {
        all_->addSpacing(10);
        all_->addWidget(named(new QLabel(title), "caps"));
        all_->addWidget(rule());
        all_->addSpacing(2);
    }
    // One line: a name on the left, its control on the right. The explanation is the tooltip.
    QWidget* row(const QString& name, QWidget* control, const QString& tip = {}) {
        auto* w = new QWidget; auto* l = new QHBoxLayout(w); l->setContentsMargins(0, 0, 0, 0); l->setSpacing(12);
        auto* n = named(new QLabel(name), "name"); n->setFixedWidth(128);
        l->addWidget(n);
        if (qobject_cast<QAbstractButton*>(control)) { l->addStretch(1); l->addWidget(control); }
        else l->addWidget(control, 1);
        w->setFixedHeight(30);
        if (!tip.isEmpty()) w->setToolTip(tip);
        all_->addWidget(w);
        return w;
    }
    QWidget* pills(const QString& key, const QList<QPair<QString, QVariant>>& items) {
        auto* w = new QWidget; auto* l = new QHBoxLayout(w); l->setContentsMargins(0, 0, 0, 0); l->setSpacing(6);
        auto* g = new QButtonGroup(w);
        for (auto& [t, v] : items) {
            auto* b = named(new QPushButton(t), "pill");
            b->setCheckable(true); b->setCursor(Qt::PointingHandCursor);
            b->setChecked(v.toString() == c_.value(key).toString());
            g->addButton(b); l->addWidget(b, 1);
            const QVariant value = v;
            b->setProperty("value", v);
            connect(b, &QPushButton::clicked, this, [this, key, value] { c_.setValue(key, value); });
        }
        return w;
    }
    Switch* toggle(const QString& key) {
        auto* b = new Switch;
        b->setChecked(c_.value(key).toBool());
        connect(b, &QAbstractButton::toggled, this, [this, key](bool v) { c_.setValue(key, v); });
        return b;
    }
    QWidget* slider(const QString& key) {
        auto* w = new QWidget; auto* l = new QHBoxLayout(w); l->setContentsMargins(0, 0, 0, 0); l->setSpacing(10);
        auto* s = new QSlider(Qt::Horizontal); auto* n = named(new QLabel, "value");
        s->setRange(0, 100); s->setValue(qRound(c_.value(key).toDouble() * 100));
        n->setFixedWidth(n->fontMetrics().horizontalAdvance("100 %")); n->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        const auto show = [n](int v) { n->setText(v ? QString::number(v) + " %" : QString("Off")); };
        show(s->value());
        connect(s, &QSlider::valueChanged, this, [this, key, show](int v) { show(v); c_.setValue(key, v / 100.0); });
        l->addWidget(s, 1); l->addWidget(n);
        return w;
    }
    QWidget* slider(const QString& key, int from, int to) {   // nits
        auto* w = new QWidget; auto* l = new QHBoxLayout(w); l->setContentsMargins(0, 0, 0, 0); l->setSpacing(10);
        auto* s = new QSlider(Qt::Horizontal); auto* n = named(new QLabel, "value");
        s->setRange(from, to); s->setPageStep(50); s->setValue(c_.value(key).toInt());
        n->setFixedWidth(n->fontMetrics().horizontalAdvance("2000 nits")); n->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        const auto show = [n](int v) { n->setText(QString::number(v) + " nits"); };
        show(s->value());
        connect(s, &QSlider::valueChanged, this, [this, key, show](int v) { show(v); c_.setValue(key, v); });
        l->addWidget(s, 1); l->addWidget(n);
        return w;
    }
    void dim() {
        for (auto* w : needNr_) w->setEnabled(c_.value("nr").toBool());
        for (auto [w, key, out] : {std::tuple{quality_, "quality", 1}, {frames_, "frames", 3}})   // out of reach with Quiet; the own choice comes back after it
            for (auto* b : w->findChildren<QPushButton*>("pill")) {
                const int v = b->property("value").toInt();
                b->setEnabled(!(c_.quiet() && v == out) && (w != quality_ || c_.value("nr").toBool()));
                if (v == c_.used(key).toInt()) b->setChecked(true);
            }
        const bool full = c_.fullOffered();
        network_->setToolTip(full ? "Full: NVIDIA's larger network. A stronger change for about 1.7 times the GPU time.\nSwitches while the video plays; the first time it may take a while to get ready." : "Set Everlit up again to add the Full network");
        for (auto* b : network_->findChildren<QPushButton*>("pill")) {
            const QString v = b->property("value").toString();
            b->setEnabled(c_.value("nr").toBool() && (full || v != "full"));
            if (v == c_.used("network").toString()) b->setChecked(true);
        }
        quiet_->setEnabled(c_.quietOffered());
        quiet_->setToolTip(c_.quietOffered() ? "Runs the GPU no faster than the video needs: less heat, slower fans.\nNR stays at Performance and LSFG at 2× or less.\nIts own clock comes back when the video stops, or while a game runs." : "Needs permission to set the GPU's clock (the Legion app's installer gives it)");
        const bool can = c_.hdrOffered();
        hdr_->setEnabled(can);
        hdr_->setToolTip(can ? "Shows SDR video in HDR" : "Turn on HDR in the display settings");
        for (auto* w : needHdr_) w->setEnabled(can && c_.value("hdr").toBool());
    }
    void refresh() {
        dim();
        status_->setText(c_.status());
        detail_->setText(c_.detail());
        power_->setChecked(c_.on());
        toggle_->setChecked(c_.on());
        helper_->setText(c_.helperSeen() ? "Connected" : "Not seen yet");
        if (icon_ != int(c_.on())) { icon_ = c_.on(); tray_.setIcon(QIcon(c_.on() ? ":/on.svg" : ":/off.svg")); }
        tray_.setToolTip("NR Video: " + c_.status());
    }
    Controller& c_;
    QVBoxLayout* all_;
    QLabel *status_, *detail_, *helper_;
    Switch* power_;
    QList<QWidget*> needNr_, needHdr_;
    QWidget *hdr_, *quiet_, *quality_, *network_, *frames_;
    QMenu menu_;
    QAction* toggle_;
    QSystemTrayIcon tray_;
    int icon_ = -1;
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setApplicationName("nr-video"); app.setApplicationDisplayName("NR Video"); app.setDesktopFileName("nr-video");
    app.setQuitOnLastWindowClosed(false);
    app.setStyle("Fusion");
    app.setStyleSheet(kStyle);
    auto bus = QDBusConnection::sessionBus();
    if (!bus.registerService("org.nrvideo.App")) {   // already running: bring that one up
        QDBusInterface("org.nrvideo.App", "/Window", "org.nrvideo.Window").call(app.arguments().contains("--toggle") ? "toggle" : "present");
        return 0;
    }
    Controller c;
    Window w(c);
    bus.registerObject("/Window", &w, QDBusConnection::ExportScriptableSlots);
    if (app.arguments().contains("--on") || app.arguments().contains("--toggle")) c.setOn(true);
    if (!app.arguments().contains("--hidden")) w.present();
    return app.exec();
}
#include "main.moc"
