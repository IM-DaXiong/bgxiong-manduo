// Dedicated visible-window acceptance. A requested playhead is not a displayed frame.
// Queue the id of the image QML actually fetched, latch it at scene synchronization,
// and record the swap of that scene. No per-frame file I/O or screenshots.
#include <memory>
#include <mutex>
#include <vector>
#include <QTimer>
#include "media/PlaybackTrace.h"
#include <thread>

namespace {
struct RealCadenceTrace {
    struct Image { int frame=-1,width=0; };
    struct Row { qint64 usec; const char* key; bool program; int frame; qint64 detail; };
    QElapsedTimer clock;
    std::mutex lock;
    Image pending[2],synced[2],displayed[2];
    std::vector<Row> rows;
    RealCadenceTrace() { rows.reserve(24000);clock.start(); }
    void event(const char* key,bool program,int frame,qint64 detail=0) {
        std::lock_guard guard(lock);
        rows.push_back({clock.nsecsElapsed()/1000,key,program,frame,detail});
    }
    void fetched(bool program,int frame,int width) {
        std::lock_guard guard(lock);
        pending[program]={frame,width};
        rows.push_back({clock.nsecsElapsed()/1000,"fetch",program,frame,width});
    }
    void sync() {
        std::lock_guard guard(lock);
        for(bool p:{false,true}) {
            synced[p]=pending[p];
            pending[p]={};
            if(synced[p].width)rows.push_back({clock.nsecsElapsed()/1000,"sync",p,synced[p].frame,synced[p].width});
        }
    }
    void swap() {
        std::lock_guard guard(lock);
        for(bool p:{false,true}) {
            if(synced[p].width) {
                displayed[p]=synced[p];
                rows.push_back({clock.nsecsElapsed()/1000,"swap",p,synced[p].frame,synced[p].width});
            }
            synced[p]={};
        }
    }
    bool full(bool program,int frame) {
        std::lock_guard guard(lock);
        return displayed[program].frame==frame && displayed[program].width==3840;
    }
    bool save(const QString& path) {
        std::lock_guard guard(lock);
        QByteArray out;
        for(const auto& r:rows) {
            out+=QByteArray::number(r.usec)+'\t'+r.key+'\t'+(r.program?'1':'0')+'\t'+
                QByteArray::number(r.frame)+'\t'+QByteArray::number(r.detail)+'\n';
        }
        QSaveFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(out)==out.size() && file.commit();
    }
};

// MANDUO_TEST_ROOT/project must be a disposable copy of the editing project.
// Measure actual shortcut dispatch, SDL consumption and Qt swaps separately.
int spaceStart(Backend& backend,QQuickWindow* win,QQuickItem* flow,const QString& root,
               const std::shared_ptr<RealCadenceTrace>& trace) {
    const QDir dir(root);
    const auto project=dir.filePath("project");
    if(!win || !trace || !dir.exists("project/project.manduo") ||
       QFileInfo(project).canonicalPath()!=dir.canonicalPath() ||
       QGuiApplication::platformName()=="offscreen" || QGuiApplication::platformName()=="minimal")return 571;
    using Audio=manduo::media::PlaybackTrace;
    static Audio audio;
    const auto zero=Audio::now()-trace->clock.nsecsElapsed()/1000;
    Audio::capture=&audio;
    QObject lifetime;
    QObject::connect(win,&QQuickWindow::beforeSynchronizing,&lifetime,[trace]{trace->sync();},Qt::DirectConnection);
    QObject::connect(win,&QQuickWindow::frameSwapped,&lifetime,[trace]{trace->swap();},Qt::DirectConnection);
    QObject::connect(&backend,&Backend::playbackStarted,&lifetime,[&]{trace->event("start",true,backend.playhead());});
    auto finish=[&](int code) {
        Audio::capture=nullptr;
        if(backend.playing())backend.pause();
        trace->save(dir.filePath("events.tsv"));
        std::cerr<<"space-start result="<<code<<" frame="<<backend.playhead()<<std::endl;
        return code;
    };
    auto wait=[](auto ready,int timeout=10000){
        QElapsedTimer elapsed;elapsed.start();
        while(!ready() && elapsed.elapsed()<timeout){
            QEventLoop loop;
            QTimer::singleShot(5,&loop,&QEventLoop::quit);
            loop.exec();
        }
        return ready();
    };
    auto space=[&]{
        for(auto type:{QEvent::KeyPress,QEvent::KeyRelease}){
            QKeyEvent key(type,Qt::Key_Space,Qt::NoModifier);
            QCoreApplication::sendEvent(win,&key);
        }
    };
    win->resize(1440,900);
    win->show();
    if(!backend.openProject(project))return finish(573);
    QMetaObject::invokeMethod(flow,"skip");
    backend.activateMonitor("program");
    const int revision=backend.revision();
    if (QCoreApplication::arguments().contains("--bench-zoom")) {
        auto* line=win->findChild<QQuickItem*>("timeline");
        if (!line || !wait([&]{return win->isExposed() && line->width()>500;})) return finish(580);
        auto settle=[&](int ms){QEventLoop loop;QTimer::singleShot(ms,&loop,&QEventLoop::quit);loop.exec();};
        const QVariant anchor=line->property("nameWidth");
        auto zoom=[&](double value) {
            return QMetaObject::invokeMethod(line,"zoomAt",Q_ARG(QVariant,value),Q_ARG(QVariant,anchor));
        };
        if (!zoom(.8)) return finish(581);
        settle(800);
        QFile samples(dir.filePath("zoom.tsv"));
        if (!samples.open(QIODevice::WriteOnly)) return finish(582);
        for (int i=0;i<40;i++) {
            QElapsedTimer tick; tick.start();
            if (!zoom(.8-.15*(i%10<5?i%10+1:9-i%10))) return finish(583);
            auto usec=tick.nsecsElapsed()/1000;
            settle(16);
            samples.write(QByteArray::number(usec)+'\t'+QByteArray::number(tick.nsecsElapsed()/1000)+'\n');
        }
        settle(1000);
        win->grabWindow().save(dir.filePath("zoom.png"));
        // Optional known cut on the disposable fixture. Require selection to
        // change during normal playback, without a second seek or mouse click.
        const auto cut=qEnvironmentVariableIntValue("MANDUO_TEST_FOLLOW_CUT");
        if (cut>2) {
            line->setProperty("selectionFollows",true);
            backend.monitorOptions(true,0,0,true);
            backend.setPlayhead(cut-2);
            win->requestActivate();
            if (!wait([&]{return win->isActive() && !backend.selectedClipId().isEmpty();})) return finish(593);
            const auto first=backend.selectedClipId();
            space();
            if (!wait([&]{return backend.playhead()>=cut+3;})) return finish(594);
            const auto second=backend.selectedClipId();
            std::cerr<<"playback selection changed="<<(second!=first)<<" at "<<backend.playhead()<<std::endl;
            if (second.isEmpty() || second==first) return finish(595);
            space();
        }
        return finish(backend.revision()==revision ? 0 : 584);
    }
    QFile data(dir.filePath("space.tsv"));
    if(!data.open(QIODevice::WriteOnly|QIODevice::Truncate))return finish(580);
    data.write("case\tframe\treturn_us\taudio_us\tswap_us\tpause_us\tend_frame\n");
    for(int target:{0,-1,-1,-1,400,5400,14000,140,1312}){
        if(target>=0)backend.setPlayhead(target);
        const int frame=backend.playhead();
        win->requestActivate();
        if(!wait([&]{
            std::lock_guard guard(trace->lock);
            return win->isExposed() && win->isActive() && trace->displayed[1].frame==frame;
        },20000))return finish(575);
        backend.monitorOptions(true,0,0,true); // Keep the output path active at zero gain.
        const auto first=audio.callbacks.count.load();
        const auto begin=Audio::now();
        trace->event("play",true,frame);
        space();
        const auto returned=Audio::now()-begin;
        if(!backend.playing() || backend.activeMonitor()!="program")return finish(578);
        if(!wait([&]{
            std::lock_guard guard(trace->lock);
            return trace->displayed[1].frame>=frame+5 && backend.deviceSamples()>0;
        }))return finish(579);
        const auto stop=Audio::now();
        trace->event("pause",true,backend.playhead());
        space();
        const auto paused=Audio::now()-stop;
        if(backend.playing() || backend.revision()!=revision)return finish(589);
        qint64 sample=-1,swap=-1;
        const auto last=audio.callbacks.count.load();
        if(last>audio.callbacks.entries.size())return finish(591);
        for(auto i=first;i<last;++i){
            const auto& entry=audio.callbacks.entries[i];
            if(entry.ready.load() && entry.row.extra>0 && entry.row.time>=begin){
                sample=entry.row.time-begin;
                break;
            }
        }
        {
            std::lock_guard guard(trace->lock);
            for(const auto& row:trace->rows)
                if(row.program && row.usec+zero>=begin && row.frame>frame && !qstrcmp(row.key,"swap")){
                    swap=row.usec+zero-begin;
                    break;
                }
        }
        QByteArray line(target==0?"first":target<0?"resume":"seek");
        for(qint64 v:{qint64(frame),qint64(returned),sample,swap,qint64(paused),qint64(backend.playhead())})
            line+='\t'+QByteArray::number(v);
        std::cerr<<line.constData()<<std::endl;
        if(data.write(line+'\n')!=line.size()+1 || !data.flush())return finish(580);
        if(sample<0 || swap<0)return finish(592);
    }
    if (!wait([&]{return trace->full(true,backend.playhead());})) return finish(593);
    // A second Space during preparation must cancel before the audio clock starts.
    const auto stoppedAt=backend.playhead();
    space();
    space();
    QEventLoop settle;
    QTimer::singleShot(700,&settle,&QEventLoop::quit);
    settle.exec();
    if (backend.playing() || backend.playhead()!=stoppedAt || backend.deviceSamples()>0) return finish(594);
    return finish(0);
}

int realCadence(Backend& backend,QQuickWindow* win,QQuickItem* flow,const QString& root,
                const QStringList& args,const std::shared_ptr<RealCadenceTrace>& trace) {
    if(!win || !trace || args.size()!=6 || root.isEmpty() ||
       QGuiApplication::platformName()=="offscreen" || QGuiApplication::platformName()=="minimal" ||
       QFileInfo(args[0]).canonicalPath()!=QFileInfo(root).canonicalFilePath())return 571;
    using AudioTrace=manduo::media::PlaybackTrace;
    static AudioTrace audio;
    const auto zero=AudioTrace::now()-trace->clock.nsecsElapsed()/1000;
    AudioTrace::capture=&audio;
    std::jthread watchdog([](std::stop_token done){
        while (!done.stop_requested()) {
            const auto before=AudioTrace::now();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            const auto span=AudioTrace::now()-before;
            if (span>=4000) audio.wakes.put({before,"wake",0,0,span,0,0});
        }
    });
    QObject lifetime;
    const auto out=QDir(root).filePath("events.tsv");
    auto fail=[&](int rc){
        trace->save(out);
        std::cerr<<"real-cadence error="<<rc<<" status="<<backend.statusText().toStdString()<<std::endl;
        return rc;
    };
    QObject::connect(win,&QWindow::activeChanged,&lifetime,[&] {
        trace->event("active",backend.activeMonitor()=="program",win->isActive(),win->isExposed());
    });
    QObject::connect(win,&QQuickWindow::beforeSynchronizing,&lifetime,[trace]{trace->sync();},Qt::DirectConnection);
    QObject::connect(win,&QQuickWindow::frameSwapped,&lifetime,[trace]{trace->swap();},Qt::DirectConnection);
    QObject::connect(&backend,&Backend::playbackStarted,&lifetime,[&]{
        const bool p=backend.activeMonitor()=="program";
        trace->event("start",p,p?backend.playhead():backend.sourcePlayhead(),backend.playedSamples());
    });
    QObject::connect(&backend,&Backend::playingChanged,&lifetime,[&]{
        const bool p=backend.activeMonitor()=="program";
        trace->event(backend.playing()?"requested":"stop",p,p?backend.playhead():backend.sourcePlayhead(),backend.playedSamples());
    });
    QObject::connect(&backend,&Backend::playheadChanged,&lifetime,[&]{
        trace->event("clock",true,backend.playhead(),backend.playedSamples());
    });
    QObject::connect(&backend,&Backend::sourcePlayheadChanged,&lifetime,[&]{
        trace->event("clock",false,backend.sourcePlayhead(),backend.playedSamples());
    });
    auto settle=[](int ms) {
        QEventLoop wait;
        QTimer::singleShot(ms, &wait, &QEventLoop::quit);
        wait.exec();
    };
    auto waitFor=[&](auto ready,int timeout){
        QElapsedTimer elapsed;elapsed.start();
        while(!ready() && elapsed.elapsed()<timeout)settle(10);
        return ready();
    };
    win->resize(1440,900);
    win->show();
    if(!waitFor([&]{return win->isExposed();},5000))return fail(572);
    bool requested=false;
    const int cold=qEnvironmentVariableIntValue("MANDUO_TEST_COLD_MONITOR",&requested);
    if(requested && (cold<0 || cold>=3))return fail(593);
    trace->event("open",false,requested?cold:-1);
    if(!backend.openProject(args[0]) || backend.sequenceSize()!=QSize(3840,2160))return fail(573);
    const int revision=backend.revision();
    QMetaObject::invokeMethod(flow,"skip");
    if(!requested)settle(400);
    trace->event("screen",false,qRound(win->screen()->refreshRate()*1000.),revision);
    auto find=[](QQuickItem* parent,const QString& name)->QQuickItem* {
        if(!parent)return nullptr;
        QVector<QQuickItem*> list;
        collectNamed(parent,name,list);
        for(auto* item:list)if(item->isVisible() && item->width()>0 && item->height()>0)return item;
        return nullptr;
    };
    for(int run=0;run<3;++run) {
        if(requested && run!=cold)continue;
        const bool p=run==1;
        trace->event("case",p,run);
        if(!p) {
            const auto id=args[run==0?1:2];
            backend.selectAsset(id);
            if(backend.selectedAssetId()!=id || std::abs(backend.sourceFps()-50.)>.001)return fail(574);
        }
        backend.activateMonitor(p?"program":"source");
        if(p)backend.setPlayhead(0);else backend.setSourcePlayhead(0);
        QMetaObject::invokeMethod(flow,"skip");
        auto position=[&]{return p?backend.playhead():backend.sourcePlayhead();};
        auto exact=[&](int f){
            return waitFor([&]{
                return !backend.playing() && position()==f && backend.monitorImageIndex(p)==f &&
                       trace->full(p,f) && (p?backend.programFrame():backend.sourceFrame()).size()==QSize(3840,2160);
            },8000);
        };
        if(!requested) {
            if(!exact(0))return fail(575);
            settle(250);
        }
        auto* deck=find(win->contentItem(),p?"programMonitor":"sourceMonitor");
        if(!deck)return fail(576);
        const int length=deck->property("endFrame").toInt()+1;
        const int target=args[3+run].toInt();
        if(target<60 || target+2>=length)return fail(577);
        trace->event("play",p,length);
        backend.togglePlay();
        trace->event("returned",p,position());
        if(!backend.playing())return fail(578);
        QEventLoop loop;
        QObject::connect(&backend,&Backend::playingChanged,&loop,[&]{if(!backend.playing())loop.quit();});
        QTimer::singleShot(length*40+5000,&loop,&QEventLoop::quit);
        loop.exec();
        if(backend.playing() || !win->isExposed() || !exact(length-1))return fail(579);
        trace->event("tail",p,position(),backend.playedSamples());
        if(!trace->save(out))return fail(580);
        settle(160);
        auto* timeline=find(win->contentItem(),"timeline");
        auto* track=p?find(timeline,"timelineRuler"):find(deck,"monitorScrubMouse");
        if(!track || !track->isEnabled())return fail(581);
        double x0=0.,stride=0.;
        if(p) {
            x0=timeline->property("nameWidth").toReal();
            stride=std::min(2.,(track->width()-x0-18)/length);
            timeline->setProperty("pixelsPerFrame",stride);
            timeline->setProperty("scrollX",0);
            settle(100);
        } else {
            auto* slider=track->parentItem();
            auto* handle=slider->property("handle").value<QQuickItem*>();
            if(!handle || slider->property("mirrored").toBool())return fail(582);
            x0=slider->property("leftPadding").toReal()+handle->width()/2.;
            stride=(slider->property("availableWidth").toReal()-handle->width())/(length-1);
        }
        if(stride<=0)return fail(583);
        auto mouse=[&](QEvent::Type type,int frame){
            const auto pos=track->mapToScene({x0+stride*frame,p?5.:track->height()/2.});
            QMouseEvent action(type,pos,pos,win->mapToGlobal(pos),
                type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,
                type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton,Qt::NoModifier);
            trace->event(type==QEvent::MouseButtonPress?"press":type==QEvent::MouseMove?"move":"release",p,frame);
            QCoreApplication::sendEvent(win,&action);
            trace->event("dispatch",p,position());
            if (position()!=frame)
                trace->event("mismatch",p,win->mouseGrabberItem()==track,win->isActive());
            return position()==frame && !backend.playing() && backend.activeMonitor()==(p?"program":"source");
        };
        const int start=p?42:14;
        const int turn=std::min(length-2,target+std::max(20,length/10));
        if(!mouse(QEvent::MouseButtonPress,start))return fail(584);
        for(int leg=0;leg<2;++leg) {
            const int from=leg?turn:start,to=leg?target:turn,steps=leg?24:64;
            for(int i=1;i<=steps;++i) {
                settle(16);
                if(leg && i==1)trace->event("reverse",p,turn);
                if(!mouse(QEvent::MouseMove,from+qRound(double(to-from)*i/steps)))return fail(585);
            }
        }
        if(!mouse(QEvent::MouseButtonRelease,target) || !exact(target))return fail(586);
        settle(300);
        if(!trace->full(p,target) || backend.monitorImageIndex(p)!=target)return fail(587);
        for(int step:{-1,1}) {
            const auto next=position()+step;
            trace->event("step",p,next);
            backend.step(step);
            if(!exact(next))return fail(588);
            settle(150);
        }
        trace->event("end",p,position(),backend.revision());
        if (run==2) {
            backend.togglePlay();
            backend.pause();
            settle(1800);
            if (backend.playing() || position()!=target || backend.deviceSamples()>=0 || !exact(target))
                return fail(590);
            trace->event("cancelled",p,position());
        }
        if(backend.revision()!=revision || !trace->save(out))return fail(589);
    }
    AudioTrace::capture=nullptr;
    watchdog.request_stop();
    watchdog.join();
    // Only the self-test owns audio and all tested streams have stopped.
    QByteArray table("us\tkind\tsample\tavailable\tduration\tvalue\textra\n");
    for (const auto* lane:{&audio.mixes,&audio.callbacks,&audio.wakes,&audio.closes}) {
        const auto count=lane->count.load();
        if (count>lane->entries.size()) return fail(591);
        for (size_t i=0;i<count;++i) {
            if (!lane->entries[i].ready.load(std::memory_order_acquire)) return fail(591);
            const auto& row=lane->entries[i].row;
            table+=QByteArray::number(row.time-zero)+'\t'+row.kind;
            for (auto n:{row.position,row.available,row.duration,row.value,row.extra})
                table+='\t'+QByteArray::number(n);
            table+='\n';
        }
    }
    QSaveFile measurements(QDir(root).filePath("audio.tsv"));
    if (!measurements.open(QIODevice::WriteOnly) || measurements.write(table)!=table.size() ||
        !measurements.commit()) return fail(592);
    return 0;
}
}
