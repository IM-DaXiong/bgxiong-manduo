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

struct EvidenceWindow {
    int center;                     // absolute source frame, zero-based
    QList<int> frames;              // strictly increasing, includes center
    J evidence;
    QList<QByteArray> fullFrames;   // uncropped JPEGs in source frame order
    QList<QByteArray> details;      // follow-up only, fixed crop across frames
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
    QList<EvidenceWindow> storyWindows(const QString& path);
    EvidenceWindow localizeFrames(const QString& path,const EvidenceWindow& segment,int budget);
    QList<EvidenceWindow> evidenceWindows(const QString& path,const QList<int>& centers,double radiusSeconds=1.2);
    EvidenceWindow transitionWindow(const QString& path,int frame,double radiusSeconds);
    ListeningClip listen(const QStringList& files);
private:
    QString bin_;
    std::function<bool()> cancel_;
    QByteArray exec(const QString& name,QStringList args);
    QMap<int,QByteArray> decodeFrames(const QString& path,const QList<int>& indices,int bound);
    void populateWindows(const QString& path,QList<EvidenceWindow>& windows,int bound,bool details);
    QString scannedSource_;
    QList<int> cuts_;
};
}
