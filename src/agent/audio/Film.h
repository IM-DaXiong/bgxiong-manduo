#pragma once
#include <nlohmann/json.hpp>
#include <QStringList>
#include <QByteArray>
#include <QMap>
#include <functional>

namespace manduo::agent {
using J=nlohmann::json;

struct ListeningClip {
    QByteArray wav;
    double rms,peak,seconds;
    double gain(double targetRms) const;
    J evidence() const;
};

struct PlotFrame {
    int frame;             // zero-based decoded source frame
    QByteArray jpeg;
    QString sampling;
};

struct EvidenceWindow {
    int center;                     // absolute source frame, zero-based
    QList<int> frames;              // strictly increasing, includes center
    QByteArray jpeg;                // columns in time order, overview above detail
    J evidence;
    QList<QByteArray> fullFrames;   // same columns without any crop
};

class Film {
public:
    Film(const QString& data,const QString& source,std::function<bool()> cancel);
    J metadata;
    int frames=0;
    bool hasSound=false;
    int at(double seconds) const;
    double duration() const;
    QByteArray storyboard(const QString& path);
    QList<PlotFrame> plotFrames(const QString& path);
    QList<EvidenceWindow> evidenceWindows(const QString& path,const QList<int>& centers);
    ListeningClip listen(const QStringList& files);
private:
    QString bin_;
    std::function<bool()> cancel_;
    QByteArray exec(const QString& name,QStringList args);
    QMap<int,QByteArray> decodeFrames(const QString& path,const QList<int>& indices,int bound);
    QString scannedSource_;
    QList<int> cuts_;
};
}
