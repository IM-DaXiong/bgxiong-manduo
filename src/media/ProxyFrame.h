#pragma once
#include <QBuffer>
#include <QFile>
#include <QImage>
#include <QDataStream>
#include <algorithm>
#include <cmath>

namespace manduo::media {
// The same indexed JPEG format is used for source proxies and rendered
// previews. Budget each independent picture at the actual playback rate.
inline QByteArray encodeLightFrame(const QImage& frame,double fps) {
    if (frame.isNull() || !(fps>0) || !std::isfinite(fps)) return {};
    const auto image=std::max(frame.width(),frame.height())>960
        ? frame.scaled(960,960,Qt::KeepAspectRatio,Qt::SmoothTransformation) : frame;
    const double target=7000000.0/(8.0*fps);
    QByteArray best;
    double error=0;
    // Keep the nearest result even when a flat shot needs far fewer bytes
    // or a very detailed shot would need unusably low JPEG quality.
    for (int low=12,high=96;low<=high;) {
        const int quality=(low+high)/2;
        QByteArray bytes;
        QBuffer output(&bytes);
        if (!output.open(QIODevice::WriteOnly) || !image.save(&output,"JPEG",quality) || bytes.isEmpty())
            return {};
        output.close();
        const double delta=bytes.size()-target;
        if (best.isEmpty() || std::abs(delta)<error) {
            best.swap(bytes);
            error=std::abs(delta);
        }
        if (error<=target*.1) break;
        if (delta>0) high=quality-1;
        else low=quality+1;
    }
    return best;
}

// Seek by the same source slot used by the original decoder, including VFR.
inline QImage proxyFrame(const QString& path,int slot,int expectedCount=0) {
    if (path.isEmpty() || slot<0) return {};
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.read(4)!="MDP1") return {};
    QDataStream stream(&f);
    qint32 frames=0;
    stream>>frames;
    if (stream.status()!=QDataStream::Ok || slot>=frames || frames>10000000 ||
        (expectedCount && frames!=expectedCount) || !f.seek(8+8LL*slot)) return {};
    qint64 start{},end{};
    stream>>start>>end;
    if (stream.status()!=QDataStream::Ok || start<8+8LL*(frames+1LL) || end<=start || end>f.size() ||
        (slot==frames-1 && end!=f.size()) || end-start>8388608 || !f.seek(start)) return {};
    return QImage::fromData(f.read(end-start),"JPEG");
}

}
