#include "ProxyQueue.h"
#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QThread>
#include <QtConcurrentRun>
#include "common/PathUtf8.h"
#include "media/Engine.h"
#include "media/ProxyFrame.h"
#include "media/MonitorReader.h"
#include "project/SourceIdentity.h"

namespace {
QString digest(const QByteArray& bytes) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());
}
QString queueFile(const QString& root) {return QDir(root).filePath("cache/proxy/jobs.json");}
QString profile(const ProxyQueue::Request& request,int width,int height) {
    if (request.light) return QStringLiteral("960-light-v1");
    return std::max(width,height)>1920 ? QStringLiteral("1920-v1") : QStringLiteral("960-v1");
}
}

QString ProxyQueue::Request::route() const {
    return audio || channel!="stereo" ? "|audio-"+QString::number(audio)+"-"+channel : QString{};
}
QString ProxyQueue::Request::key() const {
    // Preserve the original field order and tag for existing queue receipts.
    const auto tag=light ? QStringLiteral("MDP1-light-v1") : QStringLiteral("MDP1");
    return digest(QJsonDocument(QJsonArray{id,hash,audio,channel,width,height,tag}).toJson(QJsonDocument::Compact));
}

QString ProxyQueue::cache(const QString& root,const Request& r,manduo::Rational rate,int width,int height) {
    const auto identity=r.id+r.route()+"|"+r.hash+"|"+QString::number(rate.num)+"/"+QString::number(rate.den)
        +"|"+QString::number(width)+"x"+QString::number(height)+"|"+profile(r,width,height);
    return QDir(root).filePath("cache/proxy/"+digest(identity.toUtf8())+".mdp");
}

void ProxyQueue::open(const QString& project,Resolve resolve,Finish finish,std::function<void()> changed) {
    close();
    project_=project;
    resolve_=std::move(resolve);
    finish_=std::move(finish);
    changed_=std::move(changed);
    pool_.setMaxThreadCount(1);
    connect(&timer_,&QTimer::timeout,this,[this]{changed_();});
    QFile saved(queueFile(project_));
    if (saved.open(QIODevice::ReadOnly)) {
        const auto entries=QJsonDocument::fromJson(saved.readAll()).array();
        for (const auto& entry:entries) {
            const auto o=entry.toObject();
            auto request=resolve_(o["id"].toString());
            request.audio=o["audio"].toInt();
            request.channel=o["channel"].toString("stereo");
            request.light=o["light"].toBool(false);
            if (request.id.isEmpty() || request.key()!=o["key"].toString() || lookup(request.key())) continue;
            auto job=std::make_shared<Job>();
            job->request=request;
            job->mode=o["mode"].toString();
            if (job->mode!="auto" && job->mode!="use") job->mode="build";
            job->status=o["status"].toString();
            if (job->status=="ready") job->status="cached";
            if (job->status!="failed" && job->status!="cached") job->status="paused";
            job->error=o["error"].toString();
            const int n=o["rateNum"].toInt(),d=o["rateDen"].toInt();
            if (n>0 && d>0 && request.width>0 && request.height>0) {
                job->cachedRate={n,d};
                job->target=cache(project_,request,job->cachedRate,request.width,request.height);
            }
            jobs_.push_back(job);
        }
    }
    changed_();
}

void ProxyQueue::close() {
    if (project_.isEmpty()) return;
    timer_.stop();
    timer_.disconnect(this);
    for (const auto& job:jobs_) job->control=-1;
    // Queue receipts already record running jobs. On reopen they become paused.
    jobs_.clear();
    pool_.waitForDone();
    project_.clear();
}

ProxyQueue::Ptr ProxyQueue::lookup(const QString& key) const {
    for (const auto& job:jobs_) if (job->request.key()==key) return job;
    return {};
}
QString ProxyQueue::state(const QString& key) const {
    const auto job=lookup(key);
    if (!job) return {};
    if (job->status=="building" && !job->started) return "queued";
    return job->status;
}
QVariantList ProxyQueue::items() const {
    QVariantList list;
    for (const auto& job:jobs_) {
        const auto& r=job->request;
        list.push_back(QVariantMap{{"id",r.id},{"label",r.label},{"route",r.route()},{"key",r.key()},
            {"light",r.light},
            {"status",job->status=="building" && !job->started?QString("queued"):job->status},
            {"error",job->error},{"progress",job->progress.load()},{"canClean",!job->target.isEmpty()}});
    }
    return list;
}

void ProxyQueue::save() {
    QJsonArray entries;
    bool busy=false;
    for (const auto& job:jobs_) {
        const auto& r=job->request;
        entries.append(QJsonObject{{"id",r.id},{"key",r.key()},{"audio",r.audio},{"channel",r.channel},
            {"light",r.light},
            {"rateNum",int(job->cachedRate.num)},{"rateDen",int(job->cachedRate.den)},
            {"status",job->status},{"mode",job->mode},{"error",job->error}});
        busy|=job->status=="building";
    }
    if (busy) timer_.start(350); else timer_.stop();
    QSaveFile saved(queueFile(project_));
    const auto data=QJsonDocument(entries).toJson(QJsonDocument::Compact);
    if (!QDir().mkpath(QFileInfo(saved.fileName()).absolutePath()) || !saved.open(QIODevice::WriteOnly) ||
        saved.write(data)!=data.size() || !saved.commit()) qWarning("Cannot persist proxy queue");
    changed_();
}

void ProxyQueue::enqueue(const Request& source,const QString& mode) {
    if (project_.isEmpty() || source.id.isEmpty()) return;
    if (const auto old=lookup(source.key())) {
        if (old->status=="building" || old->status=="paused") return;
        jobs_.removeOne(old);
    }
    auto job=std::make_shared<Job>();
    job->request=source;
    job->mode=mode;
    jobs_.push_back(job);
    schedule(job);
}

bool ProxyQueue::action(const QString& key,const QString& action) {
    auto job=lookup(key);
    if (!job) return false;
    if (action=="pause" && job->status=="building") {
        job->control=1;
        job->status="paused";
    } else if ((action=="resume" && job->status=="paused") ||
               (action=="retry" && job->status=="failed") ||
               (action=="use" && (job->status=="cached" || job->status=="ready"))) {
        if (job->control==1) {
            job->status="building";
            job->control=0;
        } else {
            auto request=resolve_(job->request.id);
            request.audio=job->request.audio;
            request.channel=job->request.channel;
            request.light=job->request.light;
            if (request.key()!=key) return false;
            jobs_.removeOne(job);
            enqueue(request,action=="resume"?job->mode:action=="use"?"use":"build");
            return true;
        }
    } else if (action=="cancel" || action=="clear") {
        if (action=="clear" && !job->target.isEmpty()) {
            for (const QString& f:{job->target,job->target+".json"})
                if (QFileInfo::exists(f) && !QFile::remove(f)) return false;
        }
        job->control=-1;
        jobs_.removeOne(job);
    } else return false;
    save();
    return true;
}

void ProxyQueue::schedule(const Ptr& job) {
    job->status="building";
    save();
    auto* watcher=new QFutureWatcher<Result>(this);
    connect(watcher,&QFutureWatcher<Result>::finished,this,[this,job,watcher] {
        const auto result=watcher->result();
        watcher->deleteLater();
        if (!jobs_.contains(job)) return;
        job->error=result.error;
        job->status=job->error.isEmpty()?"ready":"failed";
        job->target=result.target;
        if (!result.target.isEmpty() && result.target==cache(project_,job->request,result.rate,
                job->request.width,job->request.height)) job->cachedRate=result.rate;
        save();
        finish_(job->request,result);
    });
    watcher->setFuture(QtConcurrent::run(&pool_,[root=project_,job,pool=&pool_]{return render(root,job,pool);}));
}

ProxyQueue::Result ProxyQueue::render(const QString& root,const Ptr& job,QThreadPool* pool) {
    Result result;
#ifdef MANDUO_HAS_MEDIA
    const auto fail=[&](const QString& message){result.error=message;return result;};
    const auto running=[&]() {
        if (job->control==1) {
            // A paused encoder keeps its in-flight QSaveFile and index, but frees
            // its worker slot so later assets can continue independently.
            pool->releaseThread();
            while (job->control==1) QThread::msleep(40);
            pool->reserveThread();
        }
        return job->control>=0;
    };
    const auto hashFile=[&](const QString& path) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) return QString{};
        QCryptographicHash sha(QCryptographicHash::Sha256);
        while (!file.atEnd()) {
            if (!running()) return QString{};
            const auto bytes=file.read(1024*1024);
            if (bytes.isEmpty()) return QString{};
            sha.addData(bytes);
        }
        return QString::fromLatin1(sha.result().toHex());
    };
    try {
        const auto& request=job->request;
        job->started=true;
        if (!running()) return fail("已取消");
        if (!QFileInfo(request.file).isFile()) return fail("原片离线，请重新链接后重试");
        if (request.hash.isEmpty() || request.hash!=hashFile(request.file)) return fail("原片已变更，请重新导入");
        manduo::media::Engine engine;
        const auto file=manduo::pathFromUtf8(request.file.toStdString());
        // A fresh decoder has no MLT profile until its first frame request.
        const auto info=manduo::media::probeLocal(file,request.projectRate);
        result.rate=info.fps;
        result.count=info.frames;
        const int count=info.frames;
        if (!info.video || info.still || count<=0 || count>10000000) return fail("无可用视频帧或素材过长");
        const auto target=cache(root,request,info.fps,info.width,info.height);
        result.target=target;
        const auto metadata=target+".json";
        const int limit=!request.light && std::max(info.width,info.height)>1920 ? 1920 : 960;
        auto identity=manduo::project::sourceIdentity(info,file);
        identity["version"]=request.id.toStdString();
        identity["sourceHash"]=request.hash.toStdString();
        identity["profile"]=profile(request,info.width,info.height).toStdString();
        identity["slotCount"]=count;
        if (!request.route().isEmpty()) identity["route"]=request.route().toStdString();
        if (info.variable) {
            auto pts=manduo::media::presentationTimes(file,info);
            if (pts.size()<2) return fail("无法确认原片显示时间，请检查原片");
            identity["presentationTimes"]=std::move(pts);
        }
        const auto readable=[&](int slot) {
            const auto image=manduo::media::proxyFrame(target,slot,count);
            return !image.isNull() && std::max(image.width(),image.height())<=limit;
        };
        if (job->mode!="build") {
            QFile sidecar(metadata);
            if (sidecar.open(QIODevice::ReadOnly) && QFileInfo(target).isFile()) {
                identity["cacheHash"]=hashFile(target).toStdString();
                if (nlohmann::json::parse(sidecar.readAll().toStdString(),nullptr,false)==identity &&
                    readable(0) && readable(count-1)) {
                    job->progress=100;
                    return result;
                }
            }
            if (job->mode=="use") return fail("代理缺失、损坏或原片不匹配，请重建代理");
        }
        QSaveFile out(target);
        if (!running() || !out.open(QIODevice::WriteOnly) || out.write("MDP1",4)!=4)
            return fail("无法创建代理，请检查缓存目录");
        QDataStream stream(&out);
        stream<<qint32(count);
        QVector<qint64> offsets(count+1);
        if (!out.seek(8+8LL*(count+1))) return fail("无法写入代理索引");
        QSize size(info.width,info.height);
        if (std::abs(info.rotation)%180==90) size.transpose();
        if (std::max(size.width(),size.height())>limit) size.scale(limit,limit,Qt::KeepAspectRatio);
        std::vector<uint8_t> rgb;
        int w=0,h=0;
        std::unique_ptr<manduo::media::MonitorReader> reader;
        if (request.light && !info.variable && !info.rotation &&
            manduo::media::MonitorReader::supportsSize(info.width,info.height) &&
            std::max(info.width,info.height)>=limit)
            reader=std::make_unique<manduo::media::MonitorReader>(manduo::media::MonitorReader::Mode::Playback);
        for (int i=0;i<count;++i) {
            if (!running()) return fail("已取消代理");
            QImage image;
            if (reader) {
                image=reader->source(file,info.fps,i,limit,[&]{return job->control<0;},{info.width,info.height});
                if (image.size()!=size) { reader.reset();image={}; }
            }
            if (image.isNull()) {
                if (!running() || !engine.getMediaFrameRgb(file,i,w,h,rgb,size.width(),size.height(),info.fps) ||
                    w<=0 || h<=0 || rgb.size()<size_t(w)*h*3) return fail(QString("原片第 %1 帧不可读").arg(i));
                image=QImage(rgb.data(),w,h,w*3,QImage::Format_RGB888);
            }
            if (std::max(w,h)>limit) image=image.scaled(limit,limit,Qt::KeepAspectRatio,Qt::SmoothTransformation);
            offsets[i]=out.pos();
            QByteArray bytes;
            if (request.light) {
                bytes=manduo::media::encodeLightFrame(image,info.fps.toDouble());
            } else {
                QBuffer buffer(&bytes);
                if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer,"JPEG",86))
                    return fail("代理编码失败，请检查图像格式");
            }
            if (bytes.isEmpty() || out.write(bytes)!=bytes.size()) return fail("代理写入失败，请检查磁盘空间");
            job->progress=99*(i+1)/count;
        }
        offsets[count]=out.pos();
        if (!out.seek(8)) return fail("无法写入代理索引");
        for (auto offset:offsets) stream<<offset;
        if (stream.status()!=QDataStream::Ok || hashFile(request.file)!=request.hash || !running() || !out.commit())
            return fail("代理未完成，请检查原片和缓存空间");
        const auto digest=hashFile(target);
        if (digest.isEmpty() || !readable(0) || !readable(count-1)) return fail("代理校验失败");
        identity["cacheHash"]=digest.toStdString();
        const auto data=QByteArray::fromStdString(identity.dump());
        QSaveFile sidecar(metadata);
        if (!sidecar.open(QIODevice::WriteOnly) || sidecar.write(data)!=data.size() || !running() || !sidecar.commit())
            return fail("代理对应表写入失败，请重建代理");
        job->progress=100;
    } catch (...) {return fail("代理生成失败，请检查原片是否可读");}
#else
    result.error="未启用媒体引擎";
#endif
    return result;
}
