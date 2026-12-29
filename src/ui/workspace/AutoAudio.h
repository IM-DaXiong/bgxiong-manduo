#pragma once
#include <QObject>
#include <QJsonObject>
#include <QProcess>
#include <QTimer>

// The workspace deliberately has no access to creative decisions. The worker
// receives just what the user entered and owns a separate project directory.
class AutoAudio final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool running READ running NOTIFY changed)
    Q_PROPERTY(bool stopping READ stopping NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QString project READ project NOTIFY changed)
    Q_PROPERTY(QString file READ file NOTIFY changed)
public:
    AutoAudio();
    bool running() const { return running_; }
    bool stopping() const { return stopping_; }
    QString status() const { return status_; }
    QString project() const { return project_; }
    QString file() const { return file_; }
    Q_INVOKABLE void start(const QString& source, const QString& output, const QString& brief);
    Q_INVOKABLE void stop();
    Q_INVOKABLE void viewFilm();
    bool driveTest(QObject* window, const QString& request);
signals:
    void changed();
    void eventLine(const QByteArray& line);
private:
    void sendStop();
    void consume(bool flush);
    void complete(const QString& error);
    void notify(const QJsonObject& event);
    QProcess worker_;
    QTimer stopTimer_;
    QString status_, output_, project_, file_;
    QByteArray pending_;
    QJsonObject result_;
    bool running_ = false;
    bool stopping_ = false;
};
