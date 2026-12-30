#include "controller.hpp"
#include "data.hpp"
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusReply>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QRegularExpression>
#include <QSize>
#include <QStandardPaths>
#include <cstdio>

static const QHash<QString, QVariant> kDefaults = {
    {"upscaler", "fsr4"}, {"super", "auto"}, {"video", 1080}, {"sharpness", 0.0}, {"nr", true}, {"quality", 6}, {"network", "efficient"}, {"strength", 1.0}, {"steady", true}, {"compare", 0.0}, {"sound", true}, {"frames", 1}, {"quiet", true}, {"hdr", false}, {"peak", 600}, {"paper", 203},
    {"browsers", QStringList{"google-chrome", "chromium", "chromium-browser", "brave-browser", "microsoft-edge", "vivaldi-stable", "firefox", "librewolf", "zen"}},
    {"players", QStringList{"mpv", "vlc", "org.kde.haruna", "haruna", "org.kde.dragonplayer", "dragonplayer", "io.github.celluloid_player.celluloid", "smplayer", "mpc-qt", "org.gnome.totem", "org.gnome.showtime", "com.github.rafostar.clapper"}}};
static const QStringList kEngineKeys = {"upscaler", "super", "video", "sharpness", "nr", "quality", "network", "strength", "steady", "compare", "frames", "quiet", "hdr", "peak", "paper"};

static QString runtimeDir() { return QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation); }

Controller::Controller(QObject* parent) : QObject(parent), settings_("nr-video", "nr-video") {
    QDBusConnection::sessionBus().registerObject("/Windows", this, QDBusConnection::ExportScriptableSlots);
    const QString sock = runtimeDir() + "/nr-video.sock";
    QLocalServer::removeServer(sock);
    server_.setSocketOptions(QLocalServer::UserAccessOption);
    server_.listen(sock);
    connect(&server_, &QLocalServer::newConnection, this, [this] {
        while (auto* s = server_.nextPendingConnection()) {
            connect(s, &QLocalSocket::readyRead, this, [this, s] { while (s->canReadLine()) page(s->readLine()); });
            connect(s, &QLocalSocket::disconnected, s, &QObject::deleteLater);
        }
    });
    engine_.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    connect(&engine_, &QProcess::readyReadStandardOutput, this, [this] {
        buffer_ += engine_.readAllStandardOutput();
        for (qsizetype e; (e = buffer_.indexOf('\n')) >= 0; ) { const auto l = QString::fromUtf8(buffer_.left(e)); buffer_.remove(0, e + 1); line(l); }
    });
    connect(&engine_, &QProcess::finished, this, [this] {
        ready_ = false; forget();
        if (engine_.exitStatus() == QProcess::CrashExit) QProcess::startDetached(engine_.program(), {"--restore-clock"});   // the GPU's own clock again
        if (!on_ || restarting_) return;
        if (!failed_ && ++crashes_ <= 3) { say("The engine stopped, starting it again"); startEngine(); }
        else { on_ = false; loadScript(false); if (!failed_) say("Error", "The engine keeps stopping"); Q_EMIT changed(); }
    });
    connect(&engine_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) { on_ = false; loadScript(false); say("Error", "The engine program is missing: " + engine_.program()); Q_EMIT changed(); }
    });
    say("Off");
}

Controller::~Controller() { if (on_) { on_ = false; loadScript(false); } stopEngine(); }

QVariant Controller::value(const QString& k) const {
    const QVariant v = settings_.value(k, kDefaults.value(k));
    if (k == "quality" && v.toInt() != 1) return 6;   // Performance, also for the modes there used to be
    return v;
}

QVariant Controller::used(const QString& k) const {
    const QVariant v = value(k);
    if (k == "network" && !fullOffered()) return "efficient";
    if (quiet() && k == "quality") return 6;
    if (quiet() && k == "frames") return std::min(2, v.toInt());
    return v;
}

bool Controller::fullOffered() const { return nrv::full_here(); }

void Controller::setValue(const QString& k, const QVariant& v) {
    if (value(k) == v) return;
    settings_.setValue(k, v);
    if (k == "frames" && v.toInt() > 1 && !frames_ && engine_.state() != QProcess::NotRunning) {   // lsfg-vk can only be there from the start
        restarting_ = true; stopEngine(); restarting_ = false;
        say("Starting"); startEngine();
        return;
    }
    if (kEngineKeys.contains(k)) sendSettings(); else choose();
}

void Controller::sendSettings() {
    for (const auto& k : kEngineKeys) {
        const QVariant v = used(k);
        const bool flag = k == "nr" || k == "steady" || k == "hdr" || k == "quiet";
        send("set " + k + " " + (flag ? QString(v.toBool() ? "1" : "0") : v.toString()));
    }
}

void Controller::say(const QString& s, const QString& d) {
    if (s == status_ && d == detail_) return;
    status_ = s; detail_ = d;
    Q_EMIT changed();
}

void Controller::setOn(bool on) {
    if (on == on_) return;
    on_ = on; crashes_ = 0; failed_ = false;
    if (on) { say("Starting"); startEngine(); loadScript(true); }
    else { loadScript(false); stopEngine(); say("Off"); }
    Q_EMIT changed();
}

void Controller::startEngine() {
    buffer_.clear(); problem_.clear();
    frames_ = value("frames").toInt() > 1;
    engine_.start(QCoreApplication::applicationDirPath() + "/nr-video-engine", frames_ ? QStringList{"--frames"} : QStringList{});
}

void Controller::stopEngine() {
    if (engine_.state() == QProcess::NotRunning) return;
    send("quit");
    engine_.closeWriteChannel();
    if (!engine_.waitForFinished(3000)) { engine_.kill(); engine_.waitForFinished(1000); }
    ready_ = false; forget();
}

void Controller::send(const QString& l) {
    static const bool log = qEnvironmentVariableIsSet("NR_VIDEO_LOG");
    if (log) std::fprintf(stderr, "> %s\n", qUtf8Printable(l));
    if (engine_.state() == QProcess::Running) engine_.write(l.toUtf8() + '\n'); }

void Controller::loadScript(bool load) {
    QDBusInterface kwin("org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting");
    kwin.call("unloadScript", "nrvideo");
    if (!load) return;
    const QString path = runtimeDir() + "/nr-video-windows.js";
    QFile in(":/windows.js"), out(path);
    if (in.open(QIODevice::ReadOnly) && out.open(QIODevice::WriteOnly | QIODevice::Truncate)) { out.write(in.readAll()); out.close(); }
    const QDBusReply<int> id = kwin.call("loadScript", path, "nrvideo");
    if (id.isValid()) QDBusInterface("org.kde.KWin", "/Scripting/Script" + QString::number(id.value()), "org.kde.kwin.Script").asyncCall("run");
    else say("Error", "KWin did not answer. KDE Plasma 6 on Wayland is needed");
}

void Controller::line(const QString& l) {
    static const bool log = qEnvironmentVariableIsSet("NR_VIDEO_LOG");
    if (log) std::fprintf(stderr, "%s\n", qUtf8Printable(l));
    if (l == "ready") { ready_ = true; sendSettings(); say("Waiting for a video"); choose(); }
    else if (l.startsWith("hdr ")) { hdr_ = l.mid(4) == "1"; Q_EMIT changed(); }
    else if (l.startsWith("quiet ")) { quiet_ = l.mid(6) == "1"; if (ready_) sendSettings(); Q_EMIT changed(); }
    else if (l.startsWith("error ")) { failed_ = true; say("Error", l.mid(6)); }
    else if (l.startsWith("problem ")) { problem_ = l.mid(8); if (!problem_.isEmpty()) say("Problem", problem_); }
    else if (l.startsWith("stats ")) {
        crashes_ = 0; failed_ = false;
        QHash<QString, QString> v;
        for (const auto& p : l.mid(6).split(' ')) v[p.section('=', 0, 0)] = p.section('=', 1);
        const auto x = [&](const char* k) { return QString(v[k]).replace('x', QChar(0x00D7)); };
        const QString size = x("video").section('+', 0, 0);
        QString path = x("source");
        if (v["enlarged"] == "1") path += (x("super") != size ? QString(" → ") + x("super") : QString()) + " → " + size;
        else if (x("super") != size) path = size + " → " + x("super") + " → " + size;
        else path = size + ", NR only";
        const int times = std::max(1, v["times"].toInt());
        const QString fps = QString::number(qRound(v["fps"].toDouble())) + (times > 1 ? " → " + QString::number(qRound(v["fps"].toDouble() * times)) : QString());
        const QString less = v["asked"].toInt() > times && problem_.isEmpty() ? QString("  ·  %1× is more than %2 Hz shows").arg(v["asked"], QString::number(qRound(v["hz"].toDouble()))) : QString();
        if (v["making"] == "1" && v["network"] != used("network").toString() && value("nr").toBool()) path = "Getting the " + QString(used("network") == "full" ? "Full" : "Efficient") + " network ready";
        if (!problem_.isEmpty()) path = problem_;
        say("Enhancing " + name_, path + "\n" + fps + " fps" + less + "  ·  " + v["total"] + " ms" + (v["clock"].toInt() ? "  ·  GPU " + v["clock"] + " MHz" : QString()) + (v["held"].toInt() ? "  ·  sound +" + QString::number(qRound(v["sound"].toDouble())) + " ms" : QString()));
        choose();
    }
}

void Controller::update(const QString& windows) {
    windows_ = QJsonDocument::fromJson(windows.toUtf8()).array();
    choose();
}

void Controller::page(const QByteArray& json) {
    const auto o = QJsonDocument::fromJson(json).object();
    if (o.isEmpty()) return;
    if (!helper_) { helper_ = true; Q_EMIT changed(); }
    const QString tab = QString::number(o["tab"].toInt()) + ":";
    if (o["frame"].toInt() < 0) { for (const auto& k : pages_.keys()) if (k.startsWith(tab)) pages_.remove(k); }
    else {
        const QString k = tab + QString::number(o["frame"].toInt());
        if (o["video"].toBool()) { pages_[k] = o; heard_[k] = QDateTime::currentMSecsSinceEpoch(); } else pages_.remove(k);
    }
    choose();
}

// What the engine has been told: a new one knows none of it.
void Controller::forget() { target_.clear(); placed_.clear(); cuts_.clear(); area_.clear(); video_.clear(); rate_.clear(); game_.clear(); sound_.clear(); paused_ = false; }

void Controller::drop() {
    if (target_.isEmpty()) return;
    forget();
    send("hide");
    if (!failed_) say("Waiting for a video");
}

// The size of the video file a player has open.
QSize Controller::fileSize(qint64 pid) {
    static const QRegularExpression video("\\.(mkv|mp4|m4v|webm|avi|mov|ts|m2ts|mpg|mpeg|wmv|flv|ogv)$", QRegularExpression::CaseInsensitiveOption);
    const QDir d("/proc/" + QString::number(pid) + "/fd");
    for (const auto& f : d.entryInfoList(QDir::Files | QDir::System | QDir::NoDotAndDotDot)) {
        const QString t = f.symLinkTarget();
        if (!video.match(t).hasMatch()) continue;
        if (!files_.contains(t)) {
            QProcess p;
            p.start("ffprobe", {"-v", "error", "-select_streams", "v:0", "-show_entries", "stream=width,height", "-of", "csv=p=0", t});
            QSize s;
            if (p.waitForFinished(2000)) { const auto v = QString::fromUtf8(p.readAllStandardOutput()).trimmed().split(','); if (v.size() >= 2) s = QSize(v[0].toInt(), v[1].toInt()); }
            files_[t] = s;
        }
        return files_[t];
    }
    return {};
}

void Controller::choose() {
    if (!on_ || !ready_) return;
    const QStringList browsers = value("browsers").toStringList(), players = value("players").toStringList();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const auto pageOf = [&](const QJsonObject& w) {
        QJsonObject best;
        for (auto i = pages_.cbegin(); i != pages_.cend(); ++i) {
            const auto& p = i.value();
            const QString t = p["title"].toString();
            if (now - heard_[i.key()] > 6000 || t.isEmpty() || !w["cap"].toString().contains(t)) continue;
            const auto rank = [](const QJsonObject& q) { return q["w"].toDouble() * q["h"].toDouble() * (q["paused"].toBool() ? 0.25 : 1); };
            if (best.isEmpty() || rank(p) > rank(best)) best = p;
        }
        return best;
    };
    // The active window if it qualifies, else the one being enhanced, else the topmost that does.
    int pick = -1, score = 0;
    for (int i = 0; i < windows_.size(); ++i) {
        const auto w = windows_[i].toObject();
        const QString c = w["cls"].toString().toLower();
        const bool browser = browsers.contains(c), player = players.contains(c);
        if (!w["shown"].toBool() || !w["normal"].toBool() || (!browser && !player)) continue;
        const bool firefox = c == "firefox" || c == "librewolf" || c == "zen";      // the helper is for Chrome and its relatives
        if (browser && helper_ && !firefox && pageOf(w).isEmpty()) continue;         // the helper says there is no video in it
        const int s = 1 + (w["id"].toString() == target_ ? 2 : 0) + (w["active"].toBool() ? 4 : 0);
        if (s >= score) { score = s; pick = i; }
    }
    if (pick < 0) { drop(); return; }
    const auto w = windows_[pick].toObject();
    const QString id = w["id"].toString(), c = w["cls"].toString().toLower();
    const bool browser = browsers.contains(c);
    if (id != target_) {
        drop();
        target_ = id;
        name_ = browser ? "a video in " + QString(c == "google-chrome" ? "Chrome" : w["cls"].toString()) : w["cls"].toString();
        send("show " + id + " " + w["out"].toString());
    }
    const auto num = [](const QJsonObject& o, const char* k) { return QString::number(o[k].toDouble(), 'f', 3); };
    if (const QString p = "place " + num(w, "x") + " " + num(w, "y") + " " + num(w, "w") + " " + num(w, "h"); p != placed_) send(placed_ = p);
    // A game needs the GPU's full clock: Proton's and Wine's windows, or anything else that fills the screen in front
    bool game = false;
    for (const auto& i : windows_) {
        const auto o = i.toObject(); const QString k = o["cls"].toString().toLower();
        if (!o["shown"].toBool() || !o["normal"].toBool() || browsers.contains(k) || players.contains(k)) continue;
        game |= k.startsWith("steam_app_") || k.endsWith(".exe") || k == "gamescope" || (o["full"].toBool() && o["active"].toBool());
    }
    if (const QString g = game ? "game 1" : "game 0"; g != game_) send(game_ = g);
    // while it is being dragged the overlay would trail behind
    if (const bool m = w["moving"].toBool(); m != paused_) { paused_ = m; send(m ? "pause 1" : "pause 0"); }

    if (const QString s = "sound " + (value("sound").toBool() ? QString::number(qint64(w["pid"].toDouble())) : QString("0")); s != sound_) send(sound_ = s);

    QString area = "area full";
    QSize own;
    const QJsonObject p = browser ? pageOf(w) : QJsonObject();
    if (!p.isEmpty()) {
        own = QSize(p["vw"].toInt(), p["vh"].toInt());
        if (p["exact"].toBool()) {
            area = "area view";
            for (const char* k : {"iw", "ih", "x", "y", "w", "h"}) area += " " + QString::number(p[k].toInt());
        } else area = "area auto";
    } else if (browser) area = w["full"].toBool() ? "area full" : "area auto";
    else {
        own = fileSize(qint64(w["pid"].toDouble()));
        if (!w["full"].toBool()) area = c == "mpv" ? "area inner " + num(w, "cx") + " " + num(w, "cy") + " " + num(w, "cw") + " " + num(w, "ch") : "area auto";   // not the title bar
    }
    if (area != area_) send(area_ = area);
    const QString v = own.isValid() ? "video " + QString::number(own.width()) + " " + QString::number(own.height()) : QString("video 0 0");
    if (v != video_) send(video_ = v);
    if (const QString r = "rate " + QString::number(p["fps"].toDouble(), 'f', 3); r != rate_) send(rate_ = r);   // 0 without the helper

    QString cuts = "cuts";
    for (int i = pick + 1; i < windows_.size(); ++i) {
        const auto o = windows_[i].toObject();
        if (!o["shown"].toBool() || o["out"] != w["out"] || qint64(o["pid"].toDouble()) == engine_.processId()) continue;
        if (!o["normal"].toBool() && o["w"].toDouble() >= o["ow"].toDouble() && o["h"].toDouble() >= o["oh"].toDouble()) continue;   // see-through helpers over the whole screen
        cuts += " " + num(o, "x") + " " + num(o, "y") + " " + num(o, "w") + " " + num(o, "h");
    }
    if (cuts != cuts_) send(cuts_ = cuts);
}
