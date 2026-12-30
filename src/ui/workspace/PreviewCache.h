#pragma once
#include "media/MonitorReader.h"
#include "media/ProxyFrame.h"
#include "common/PathUtf8.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QLockFile>
#include <QSaveFile>
#include <QMap>
#include <atomic>

// A single replaceable preview per project. No source path or destination
// comes from a cache receipt. The indexed picture payload and its identity
// are committed together, so cancellation cannot expose a partial movie.
class PreviewCache {
public:
    QString root;
    manduo::Sequence sequence;
    manduo::media::MediaInputs originals;
    QMap<QString,QByteArray> sources;
    QByteArray identity;
    int count=0;
    std::atomic_bool cancelled{};
    std::atomic_int progress{};

    static QString path(const QString& root) {
        if (root.isEmpty()) return {};
        QDir dir(root);
        for (const auto* node:{"cache","cache/preview","cache/preview/program-v1.mdp"}) {
            const QFileInfo f(dir.filePath(node));
            if (f.isSymLink() || f.isJunction()) return {};
        }
        return dir.filePath("cache/preview/program-v1.mdp");
    }
    QString run(bool rebuild) {
        try {
            const auto file=path(root);
            if (file.isEmpty() || count<1 || count>10000000 || identity.size()!=32 ||
                !QDir().mkpath(QFileInfo(file).absolutePath())) return "请检查预览缓存目录和时间线长度";
            QLockFile lock(file+".lock");
            if (!lock.tryLock(0)) return "缓存正在写入，请稍后重试";
            for (auto it=sources.cbegin();it!=sources.cend();++it) {
                QFile in(it.key());
                QCryptographicHash hash(QCryptographicHash::Sha256);
                if (!in.open(QIODevice::ReadOnly) || !readAll(in,hash) || hash.result().toHex()!=it.value())
                    return "原片离线或已变更，请重新链接";
            }
            if (cancelled) return {};
            if (!rebuild && verified(file)) {progress=100;return {};}
            QSaveFile out(file);
            if (!out.open(QIODevice::WriteOnly) || out.write("MDP1",4)!=4) return "无法创建时间线缓存";
            QDataStream stream(&out);
            stream<<qint32(count);
            if (!out.seek(dataStart())) return "无法预留缓存索引";
            QByteArray table;
            QDataStream offsets(&table,QIODevice::WriteOnly);
            QCryptographicHash hash(QCryptographicHash::Sha256);
            manduo::media::MonitorReader reader(manduo::media::MonitorReader::Mode::Playback);
            std::unique_ptr<manduo::media::Engine> engine;
            const auto stop=[this]{return cancelled.load();};
            std::vector<uint8_t> pixels;
            for (int n=0;n<count;++n) {
                if (stop()) return {};
                auto image=reader.program(sequence,originals,n,960,stop);
                if (stop()) return {};
                if (image.isNull()) {
                    // Effects, overlays and gaps use the same composition
                    // as the original monitor. Never cache a failed frame.
                    if (!engine) {
                        engine=std::make_unique<manduo::media::Engine>();
                        engine->setMediaInputs(originals);
                        engine->setMinFrames(count);
                        if (!engine->ok() || !engine->buildGraph(sequence)) return "无法读取时间线，请检查素材";
                    }
                    int w=0,h=0;
                    if (!engine->getFrameRgb(n,w,h,pixels,960) || w<=0 || h<=0 ||
                        pixels.size()<size_t(w)*h*3) return QString("第 %1 帧无法生成，请检查素材").arg(n);
                    image=QImage(pixels.data(),w,h,w*3,QImage::Format_RGB888);
                }
                const auto bytes=manduo::media::encodeLightFrame(image,sequence.frameRate.toDouble());
                offsets<<out.pos();
                if (bytes.isEmpty() || out.write(bytes)!=bytes.size()) return "缓存写入失败，请检查磁盘空间";
                hash.addData(bytes);
                progress=99*(n+1)/count;
            }
            offsets<<out.pos();
            hash.addData(table);
            if (cancelled) return {};
            if (offsets.status()!=QDataStream::Ok || stream.status()!=QDataStream::Ok ||
                !out.seek(8) || out.write(table)!=table.size() || out.write(identity)!=32 ||
                out.write(hash.result())!=32 || cancelled || !out.commit()) return "缓存保存失败，请检查磁盘空间";
            if (!verified(file)) return "缓存校验失败，请重新生成";
            progress=100;
            return {};
        } catch (...) {return "时间线缓存生成失败，请检查素材和磁盘空间";}
    }
private:
    // MDP1 offsets are absolute and allow private metadata before picture 0.
    qint64 dataStart() const {return 8+8LL*(count+1)+64;}
    bool readAll(QFile& f,QCryptographicHash& hash) const {
        while (!f.atEnd() && !cancelled) {
            const auto bytes=f.read(1024*1024);
            if (bytes.isEmpty()) return false;
            hash.addData(bytes);
        }
        return !cancelled && f.error()==QFileDevice::NoError;
    }
    bool verified(const QString& file) const {
        QFile in(file);
        if (!in.open(QIODevice::ReadOnly) || in.size()<=dataStart() || !in.seek(8)) return false;
        const auto table=in.read(8LL*(count+1));
        if (in.read(32)!=identity) return false;
        const auto digest=in.read(32);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        if (!readAll(in,hash)) return false;
        hash.addData(table);
        if (hash.result()!=digest) return false;
        for (int n:{0,count-1}) {
            const auto picture=manduo::media::proxyFrame(file,n,count);
            if (picture.isNull() || std::max(picture.width(),picture.height())>960) return false;
        }
        return true;
    }
};
