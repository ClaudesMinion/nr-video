// Decides which window gets enhanced and drives the engine process.
#pragma once
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QLocalServer>
#include <QProcess>
#include <QSettings>

class Controller : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.nrvideo.Windows")
public:
    explicit Controller(QObject* parent = nullptr);
    ~Controller() override;
    bool on() const { return on_; }
    void setOn(bool on);
    QVariant value(const QString& key) const;
    bool quiet() const { return quiet_ && value("quiet").toBool(); }
    QVariant used(const QString& key) const;                // what the engine gets: Quiet holds NR at Performance and LSFG at 2x
    void setValue(const QString& key, const QVariant& v);   // saved, and used at once
    bool helperSeen() const { return helper_; }
    bool hdrOffered() const { return hdr_; }               // true until the engine says otherwise
    bool quietOffered() const { return quiet_; }           // the same
    bool fullOffered() const;                              // the Full network is installed
    void line(const QString& l);                            // one answer of the engine
    QString status() const { return status_; }
    QString detail() const { return detail_; }

public Q_SLOTS:
    Q_SCRIPTABLE void update(const QString& windows);       // from the script in KWin

Q_SIGNALS:
    void changed();

private:
    void startEngine();
    void stopEngine();
    void send(const QString& line);
    void sendSettings();
    void choose();
    void drop();
    void forget();
    void loadScript(bool load);
    void page(const QByteArray& json);
    QSize fileSize(qint64 pid);
    void say(const QString& status, const QString& detail = {});

    QSettings settings_;
    QProcess engine_;
    QLocalServer server_;
    QJsonArray windows_;
    QHash<QString, QJsonObject> pages_;       // tab:frame -> last report
    QHash<QString, qint64> heard_;
    QHash<QString, QSize> files_;
    QByteArray buffer_;
    QString target_, placed_, cuts_, area_, video_, rate_, game_, sound_, status_, detail_, name_, problem_;
    bool frames_{};          // the engine was started able to generate frames
    bool restarting_{}, hdr_ = true, quiet_ = true;
    bool on_{}, ready_{}, helper_{}, paused_{}, failed_{};
    int crashes_{};
};
