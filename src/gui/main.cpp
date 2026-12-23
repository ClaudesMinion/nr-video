// NR Video: the window with the settings, and the icon in the taskbar.
#include "controller.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDBusConnection>
#include <QDBusInterface>
#include <QDesktopServices>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QSlider>
#include <QSystemTrayIcon>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidget>

class Window : public QWidget {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.nrvideo.Window")
public:
    explicit Window(Controller& c) : c_(c) {
        setWindowTitle("NR Video");
        setWindowIcon(QIcon(":/on.svg"));
        auto* all = new QVBoxLayout(this);
        all->setSpacing(12); all->setContentsMargins(18, 18, 18, 18);

        auto* head = new QHBoxLayout;
        auto* text = new QVBoxLayout;
        status_ = new QLabel; detail_ = new QLabel;
        QFont f = status_->font(); f.setPointSizeF(f.pointSizeF() * 1.35); f.setBold(true); status_->setFont(f);
        detail_->setMinimumHeight(detail_->fontMetrics().height() * 2 + 2);
        detail_->setAlignment(Qt::AlignTop); detail_->setWordWrap(true);
        text->addWidget(status_); text->addWidget(detail_);
        power_ = new QPushButton; power_->setCheckable(true); power_->setMinimumSize(110, 44);
        connect(power_, &QPushButton::clicked, &c_, &Controller::setOn);
        head->addLayout(text, 1); head->addWidget(power_, 0, Qt::AlignTop);
        all->addLayout(head);

        auto* up = new QGroupBox("Upscaling");
        auto* uf = new QFormLayout(up);
        uf->addRow("Method", choice("upscaler", {{"FSR 4", "fsr4"}, {"Simple (Lanczos)", "spatial"}, {"Off", "off"}}));
        auto* su = choice("super", {{"Automatic", "auto"}, {"Off", "1"}, {"1.25×", "1.25"}, {"1.5×", "1.5"}, {"2×", "2"}});
        su->setToolTip("FSR 4 enlarges the video past the size it is shown at, then it is shrunk back.\nAutomatic: 1.5×, less when the video's frame rate leaves no time for it.");
        uf->addRow("Super resolution", su);
        uf->addRow("Sharpening", slider("sharpness"));
        auto* vr = choice("video", {{"480p", 480}, {"720p", 720}, {"1080p", 1080}, {"1440p", 1440}, {"2160p (4K)", 2160}});
        vr->setToolTip("Used only when the video's own resolution is not known.\nLocal files, and browsers with the helper, tell it by themselves.");
        uf->addRow("Video size if unknown", vr);
        all->addWidget(up);

        auto* nr = new QGroupBox("Neural rendering, one pass");
        auto* nf = new QFormLayout(nr);
        nf->addRow("", check("nr", "Apply NR to the video"));
        nf->addRow("Quality", choice("quality", {{"Fastest", 5}, {"Fast", 4}, {"Balanced", 3}, {"High", 2}, {"Native", 1}}));
        nf->addRow("Strength", slider("strength"));
        nf->addRow("", check("steady", "Steady lighting (less flicker)"));
        all->addWidget(nr);

        auto* so = check("sound", "Keep the sound in step (holds it by the picture's delay)");
        so->setToolTip("Measured all the time and adjusted over four seconds.\nIn a browser it applies to the sound of all its tabs.");
        all->addWidget(so);

        auto* cmp = new QGroupBox("Compare");
        auto* cf = new QFormLayout(cmp);
        auto* cs = slider("compare");
        cs->setToolTip("Left of the line: the player's own picture");
        cf->addRow("Original up to", cs);
        all->addWidget(cmp);

        auto* help = new QHBoxLayout;
        helper_ = new QLabel; helper_->setWordWrap(true);
        auto* open = new QPushButton("Show folder");
        connect(open, &QPushButton::clicked, this, [] { QDesktopServices::openUrl(QUrl::fromLocalFile(QCoreApplication::applicationDirPath() + "/extension")); });
        help->addWidget(helper_, 1); help->addWidget(open);
        all->addLayout(help);
        all->addStretch();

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
        setMinimumWidth(460);
    }

public Q_SLOTS:
    Q_SCRIPTABLE void present() { show(); raise(); activateWindow(); }
    Q_SCRIPTABLE void toggle() { c_.setOn(!c_.on()); }
    Q_SCRIPTABLE void quit() { qApp->quit(); }

protected:
    void closeEvent(QCloseEvent* e) override { if (QSystemTrayIcon::isSystemTrayAvailable()) { hide(); e->ignore(); } else qApp->quit(); }

private:
    QComboBox* choice(const QString& key, const QList<QPair<QString, QVariant>>& items) {
        auto* b = new QComboBox;
        for (auto& [t, v] : items) b->addItem(t, v);
        for (int i = 0; i < b->count(); ++i) if (b->itemData(i).toString() == c_.value(key).toString()) b->setCurrentIndex(i);
        connect(b, &QComboBox::currentIndexChanged, this, [this, b, key] { c_.setValue(key, b->currentData()); });
        return b;
    }
    QCheckBox* check(const QString& key, const QString& text) {
        auto* b = new QCheckBox(text);
        b->setChecked(c_.value(key).toBool());
        connect(b, &QCheckBox::toggled, this, [this, key](bool v) { c_.setValue(key, v); });
        return b;
    }
    QWidget* slider(const QString& key) {
        auto* w = new QWidget; auto* l = new QHBoxLayout(w); l->setContentsMargins(0, 0, 0, 0);
        auto* s = new QSlider(Qt::Horizontal); auto* n = new QLabel;
        s->setRange(0, 100); s->setValue(qRound(c_.value(key).toDouble() * 100));
        n->setMinimumWidth(n->fontMetrics().horizontalAdvance("100 %")); n->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        const auto show = [n](int v) { n->setText(v ? QString::number(v) + " %" : QString("Off")); };
        show(s->value());
        connect(s, &QSlider::valueChanged, this, [this, key, show](int v) { show(v); c_.setValue(key, v / 100.0); });
        l->addWidget(s, 1); l->addWidget(n);
        return w;
    }
    void refresh() {
        status_->setText(c_.status());
        detail_->setText(c_.on() || !c_.detail().isEmpty() ? c_.detail() : QString("Videos look the way the player shows them"));
        power_->setChecked(c_.on()); power_->setText(c_.on() ? "Turn off" : "Turn on");
        toggle_->setChecked(c_.on());
        helper_->setText(c_.helperSeen() ? "Browser helper: connected" : "Browser helper: not seen yet. Without it, a video in a page is found by its movement.");
        if (icon_ != int(c_.on())) { icon_ = c_.on(); tray_.setIcon(QIcon(c_.on() ? ":/on.svg" : ":/off.svg")); }
        tray_.setToolTip("NR Video: " + c_.status());
    }
    Controller& c_;
    QLabel *status_, *detail_, *helper_;
    QPushButton* power_;
    QMenu menu_;
    QAction* toggle_;
    QSystemTrayIcon tray_;
    int icon_ = -1;
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setApplicationName("nr-video"); app.setApplicationDisplayName("NR Video"); app.setDesktopFileName("nr-video");
    app.setQuitOnLastWindowClosed(false);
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
