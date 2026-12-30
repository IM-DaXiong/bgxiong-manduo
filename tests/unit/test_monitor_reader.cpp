// Default: 4k.mp4 from test_scrub_latency.py. With --hd: 1920x1080 24 fps counter.
#include "media/MonitorReader.h"
#include "media/PlaybackTrace.h"
#include "media/AudioEnvelope.h"
#include "ui/workspace/MonitorPictures.h"
#include "ui/workspace/MonitorClock.h"
#include "ui/workspace/PreviewCache.h"
#include <QTemporaryDir>
#include <QCoreApplication>
#include "ui/workspace/ThumbnailSchedule.h"
#include "ui/workspace/MonitorStart.h"
#include <future>
#include <cmath>
#include <iostream>
#include <string_view>
using namespace manduo;

// Use a 50 fps camera file with original sound. Exercise source offsets,
// a silent picture lane, a cut and a live fader after pre-roll.
static int monitorSound(const std::filesystem::path& camera) {
    Sequence seq;
    seq.width=3840; seq.height=2160; seq.frameRate={50,1};
    Track pic,audio;
    pic.trackId="V1"; pic.kind=TrackKind::Video;
    audio.trackId="A1"; audio.kind=TrackKind::Audio;
    pic.clips.push_back({"picture","id","V1",{0,80},{0,{1,50}},{80,{1,50}}});
    pic.clips.front().pictureOnly=true;
    audio.clips.push_back({"left","id","A1",{0,40},{0,{1,50}},{40,{1,50}}});
    audio.clips.push_back({"right","id","A1",{40,80},{73,{1,50}},{113,{1,50}}});
    audio.clips.back().audio.channel="right";
    seq.audioTracks.push_back(audio);
    seq.videoTracks.push_back(pic);
    media::Engine reference,monitor;
    for (auto* engine:{&reference,&monitor}) {
        engine->setMinFrames(80);
        engine->setMediaInputs({{"id",{camera,"video",true}}});
        if (!engine->buildGraph(seq,{},true,engine==&reference?-1:0)) return 24;
    }
    int maxDiff=0,peak[2]{};
    for (int n=0;n<80;++n) {
        std::vector<int16_t> a,b;
        int hz=0,ch=0;
        if (n==36 && (!reference.setListenClipGain("right",-6) || !monitor.setListenClipGain("right",-6)))
            return 25;
        if (!reference.getAudioS16(n,hz,ch,a) || !monitor.getAudioS16(n,hz,ch,b) ||
            hz!=48000 || ch!=2 || a.size()!=1920 || a.size()!=b.size()) return 26;
        for (size_t i=0;i<a.size();++i) {
            maxDiff=std::max(maxDiff,std::abs(int(a[i])-b[i]));
            peak[n>=40]=std::max(peak[n>=40],std::abs(int(a[i])));
        }
    }
    std::cout<<"50 fps reference vs monitor PCM: max delta "<<maxDiff<<" peaks "<<peak[0]<<"/"<<peak[1]<<"\n";
    return maxDiff>1 || !peak[0] || !peak[1] ? 27 : 0;
}

static int monitorStart() {
    if (MonitorStart::presentationSamples(800,1024,60.,50.)!=1024 ||
        MonitorStart::presentationSamples(800,512,60.,50.)!=512 ||
        MonitorStart::presentationSamples(0,0,60.,50.)!=0 ||
        MonitorStart::presentationSamples(800,4096,120.,50.)!=1200 ||
        MonitorStart::presentationSamples(800,4096,0.,50.)!=800) return 43;
    const auto whole=MonitorStart::range(200,10,90,1);
    const auto loop=MonitorStart::range(200,10,90,2);
    if (whole.begin || whole.end!=200 || whole.forward(199)!=0 ||
        loop.forward(8)!=10 || loop.forward(88)!=88 || loop.forward(89)!=10 ||
        MonitorStart::range(50,10,90,2).end!=50 || MonitorStart::range(50,60,90,2).begin)
        return 30;
    MonitorStart ready{loop,32,false,true,4,"input","a.mp4",{50,1},{}};
    const auto stale=[&](auto change) { auto key=ready;change(key);return key!=ready; };
    if (ready!=ready || !stale([](auto& k){++k.frame;}) ||
        !stale([](auto& k){k.program=true;}) || !stale([](auto& k){k.loop=false;}) ||
        !stale([](auto& k){++k.bounds.begin;}) || !stale([](auto& k){--k.bounds.end;}) ||
        !stale([](auto& k){k.revision+=int64_t{1}<<32;}) ||
        !stale([](auto& k){k.path="b.mp4";}) || !stale([](auto& k){k.asset="other";}) ||
        !stale([](auto& k){k.rate={60,1};}) || !stale([](auto& k){k.route.channel="left";}) ||
        !stale([](auto& k){++k.route.audioStreamIndex;})) return 31;
    std::cout<<"Playback range, selection, revision and audio routing invalidate prepared samples OK\n";
    return 0;
}

static int scheduling() {
    using namespace std::chrono_literals;
    auto schedule=std::make_shared<ThumbnailSchedule>();
    std::promise<void> entered,advance,second;
    auto first=std::async(std::launch::async,[&] {
        ThumbnailSchedule::Decode decoding(schedule);
        entered.set_value();
        advance.get_future().wait();
        return decoding.continueWork();
    });
    entered.get_future().wait();
    schedule->setPlaying(true);
    const bool active=schedule->blocksPlayback(true) && !schedule->blocksPlayback(false);
    advance.set_value();
    auto queued=std::async(std::launch::async,[&] {
        second.set_value();
        ThumbnailSchedule::Decode decoding(schedule);
    });
    second.get_future().wait();
    const auto limit=std::chrono::steady_clock::now()+1s;
    while (!schedule->idle() && std::chrono::steady_clock::now()<limit) std::this_thread::yield();
    const bool held=schedule->idle() && first.wait_for(10ms)==std::future_status::timeout &&
                    queued.wait_for(10ms)==std::future_status::timeout;
    schedule->setPlaying(false);
    const bool resumed=first.get();
    queued.get();
    if (!active || !held || !resumed || !schedule->idle()) return 28;
    schedule->setPlaying(true);
    auto closing=std::async(std::launch::async,[schedule]{
        ThumbnailSchedule::Decode decoding(schedule);
        return decoding.continueWork();
    });
    schedule->close();
    if (closing.get() || !schedule->idle()) return 29;
    std::cout<<"Thumbnail queue, in-flight tile, suspension and resume OK\n";
    return 0;
}

int main(int argc,char** argv) {
    QCoreApplication app(argc,argv); // Load JPEG codecs for preview cache tests.
    if (argc==2 && std::string_view(argv[1])=="--clock") {
        using monitor::nextPicture;
        if (nextPicture(103,109,0,712,50,false)!=105 ||
            nextPicture(103,109,0,712,50,false,true)!=104 ||
            nextPicture(103,110,0,712,50,false,true)!=104 ||
            nextPicture(103,111,0,712,50,false,true)!=105 ||
            nextPicture(103,140,0,712,50,false,true)!=140 ||
            nextPicture(103,109,0,712,50,true,true)!=109 ||
            nextPicture(103,103,0,712,50,false)!=103 ||
            nextPicture(103,140,0,712,50,false)!=140 ||
            nextPicture(103,109,0,712,50,true)!=109 ||
            nextPicture(711,712,0,712,50,false)!=712 ||
            nextPicture(710,712,0,712,50,false)!=711 ||
            nextPicture(710,1,0,712,50,true)!=1) return 36;
        std::cout<<"device clock: short delay, starvation, resume, loop and tail OK\n";
        return 0;
    }
    if (argc==2 && std::string_view(argv[1])=="--start") return monitorStart();
    if (argc==2 && std::string_view(argv[1])=="--schedule") return scheduling();
    if (argc==3 && std::string_view(argv[2])=="--monitor-sound") return monitorSound(argv[1]);
    if (argc==3 && std::string_view(argv[2])=="--paused-device") {
        static media::PlaybackTrace trace;
        media::PlaybackTrace::capture=&trace;
        media::Engine engine;
        if (!engine.listeningUsesGraph() || engine.resumeListening(1.)) return 34;
        const auto start=std::chrono::steady_clock::now();
        const bool primed=engine.primeMp4Stereo(argv[1],74,{50,1});
        std::cout<<"Stereo primed="<<primed<<" after "
                 <<std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now()-start).count()<<" ms\n";
        if (!primed || engine.listeningUsesGraph()) return 35;
        if (!engine.openListeningDevice({})) return 76;
        if (engine.openListeningDevice({})) return 77;
        std::this_thread::sleep_for(std::chrono::milliseconds(70));
        if (engine.listenSamples()!=-1 || trace.callbacks.count.load()!=0) return 36;
        engine.stopListening();
        if (engine.resumeListening(1.)) return 37;
        std::cout<<"Paused device consumed zero samples, cancellation OK\n";
        return 0;
    }
    // Two seconds of MP4 video plus 48 kHz AAC, left channel only.
    if (argc==3 && std::string_view(argv[2])=="--stereo") {
        int samples=0;
        double left=0,right=0;
        const bool ok=media::streamMonitorStereo(argv[1],{74,{1,50}},[&](const float* data,int n) {
            samples+=n;
            for (int i=0;i<n;++i) {
                left+=std::abs(data[i*2]);
                right+=std::abs(data[i*2+1]);
            }
            return true;
        });
        std::cout<<"stereo "<<ok<<" samples "<<samples<<" L "<<left<<" R "<<right<<"\n";
        if (!ok || samples!=71040 || left<100 || right>left*.01) return 32;
        int blocks=0;
        if (media::streamMonitorStereo(argv[1],{74,{1,50}},[&](const float*,int) {
                ++blocks;return false;
            }) || blocks!=1) return 33;
        return 0;
    }
    if ((argc==6 || argc==7) && std::string_view(argv[2])=="--reverse") {
        media::MonitorReader plain,warmed;
        auto live=[] {return false;};
        auto exact=[&](auto& r,int n){return r.source(argv[1],{50,1},n,0,live);};
        const int tail=std::stoi(argv[3]),turn=std::stoi(argv[4]),target=std::stoi(argv[5]);
        if (exact(warmed,tail).isNull()) return 38;
        if (argc==7 && warmed.source(argv[6],{50,1},0,0,live).isNull()) return 42;
        int polls=0;
        warmed.prepareReverseSeek(argv[1],{50,1},turn,[&]{++polls;return false;});
        if (polls<3) return 39;
        for (int n:{target,target-1,target+1}) {
            auto expected=exact(plain,n);
            if (expected.isNull() || expected!=exact(warmed,n)) return 40;
        }
        warmed.prepareReverseSeek(argv[1],{50,1},turn,[]{return true;});
        if (exact(plain,turn)!=exact(warmed,turn)) return 41;
        // A cached thumbnail can start an exact seek before release.
        // Compare the released picture and both neighbours after one
        // completed seek and one superseded mid-GOP.
        auto history=media::MonitorReader::makeHistory();
        for (bool cancel:{false,true}) {
            media::MonitorReader drag;
            if (exact(drag,tail).isNull()) return 73;
            int calls=0;
            // In the two-GOP fixture target is less than two seconds
            // past a key. The prefix-only policy would do no work there.
            drag.prepareReverseSeek(argv[1],{50,1},cancel ? turn : target,
                                    [&]{return ++calls>5 && cancel;},history);
            if (calls<3) return 74;
            const int release=target;
            for (int n:{release,release-1,release+1}) {
                const auto expected=exact(plain,n);
                if (expected.isNull() || expected!=drag.source(argv[1],{50,1},n,0,live,{},history)) return 75;
            }
        }
        std::cout<<"Reverse prefix and adjacent full pictures match independent decode\n";
        return 0;
    }
    // 4K50 colour bars. Compare all rows, including each conversion seam,
    // against the existing single-image, unscaled colour conversion.
    if (argc==3 && std::string_view(argv[2])=="--native-colour") {
        media::MonitorReader native(media::MonitorReader::Mode::Native),still;
        const auto live=[] {return false;};
        auto a=native.source(argv[1],{50,1},1,0,live);
        auto b=still.source(argv[1],{50,1},1,0,live);
        if (a.size()!=QSize(3840,2160) || b.size()!=a.size()) return 34;
        int peak=0;
        for (int y=0;y<a.height();++y) for(int x=32;x<a.width();x+=64) {
            const auto left=a.pixel(x,y),right=b.pixel(x,y);
            for (auto component:{16,8,0})
                peak=std::max(peak,std::abs(int((left>>component)&255)-int((right>>component)&255)));
        }
        std::cout<<"4K native colour peak RGB difference "<<peak<<"\n";
        return peak<=3 ? 0 : 35;
    }
    const bool longGop=argc==3 && std::string_view(argv[2])=="--long-gop";
    const bool hd=argc==3 && std::string_view(argv[2])=="--hd";
    const bool portrait=argc==3 && std::string_view(argv[2])=="--portrait-full";
    if (argc!=2 && !hd && !portrait && !longGop) return 2;
    const QSize native=hd?QSize(1920,1080):QSize(3840,2160);
    const std::filesystem::path path(argv[1]);
    media::MonitorReader reader;
    constexpr auto live=[] {return false;};
    if (portrait) {
        // H.264 yuvj420p, BT.709, 24 fps. Neutral chroma, luma 16 left / 235 right.
        // Mistaking this for limited range would produce black and white.
        for (int limit:{960,0,960}) {
            const auto image=reader.source(path,{24,1},3,limit,live,{1080,1920});
            if (image.size()!=(limit?QSize(540,960):QSize(1080,1920))) return 16;
            for (int x:{1,3}) {
                const auto color=image.pixelColor(image.width()*x/4,image.height()/2);
                for (int level:{color.red(),color.green(),color.blue()})
                    if (std::abs(level-(x==1?16:235))>2) return 17;
            }
        }
        std::cout<<"Portrait full-range draft, full size and cached draft OK\n";
        return 0;
    }
    // Repeated playback reads must never evict a not-yet-shown picture.
    MonitorPictures window;
    QImage tile(960,540,QImage::Format_RGB888);
    tile.fill(Qt::black);
    for (int i=0;i<window.lead();++i) window.insert(i,tile);
    for (int i=0;i<712;++i) {
        if (window.lookup(i).isNull() || !window.lookup(i-128).isNull()) return 23;
        window.insert(i+window.lead(),tile);
    }
    MonitorPictures packed;
    QImage pixels=tile.convertToFormat(QImage::Format_RGB32);
    for(int i=0;i<96;++i) packed.insert(i,pixels);
    for(int i=0;i<712;++i) {
        if (packed.lookup(i).isNull()) return 24;
        packed.insert(i+64,pixels);
    }
    // With replay reservation only the opening frames survive a full
    // traversal. Check the boundary and the moving window independently.
    MonitorPictures replay(true);
    for(int i=0;i<64;++i) replay.insert(i,pixels);
    for(int i=0;i<712;++i) {
        if (replay.lookup(i).isNull() || replay.lead()<64) return 25;
        if (i>=148 && !replay.lookup(i-128).isNull()) return 26;
        replay.insert(i+64,pixels);
    }
    for(int i=0;i<20;++i) if (replay.lookup(i).isNull()) return 27;
    if (!replay.lookup(20).isNull()) return 28;
    if (replay.startupLead()!=12) return 71;
    MonitorPictures camera(true), sequence(true,true);
    QImage uhd(3840,2160,QImage::Format_RGB32);
    camera.insert(0,uhd);
    sequence.insert(0,uhd);
    if (camera.startupLead()!=6 || sequence.startupLead()!=8 ||
        camera.lead()<12 || sequence.lead()<16) return 72;
    auto number=[](const QImage& image) {
        if (image.isNull()) return -1;
        int value=0;
        for (int bit=0;bit<8;++bit)
            if (image.pixelColor((2*bit+1)*image.width()/16,image.height()/2).red()>128)
                value|=1<<bit;
        return value;
    };
    if (longGop) {
        auto history=media::MonitorReader::makeHistory();
        media::MonitorReader playing(media::MonitorReader::Mode::Native),seek;
        QImage picture;
        for (int n=0;n<180;++n) {
            playing.recycle(std::move(picture));
            picture=playing.source(path,{50,1},n,0,live,native,history);
            if (picture.size()!=native || number(picture)!=n) return 47;
        }
        if (!seek.source(path,{50,1},27,0,[]{return true;},native,history).isNull()) return 48;
        for (int n:{168,27,26,27,136,84,0,179}) {
            const auto exact=seek.source(path,{50,1},n,0,live,native,history);
            if (exact.size()!=native || number(exact)!=n) return 49;
        }
        std::cout<<"4K50 long GOP: 180 native frames, cancellation and 8 exact seeks OK\n";
        return 0;
    }
    for (int i=0;i<120;++i) {
        const int n=(i*43+11)%120;
        auto draft=reader.source(path,{24,1},n,960,live);
        if (number(draft)!=n || draft.width()!=960) {
            std::cerr<<"wanted "<<n<<" got "<<number(draft)<<"\n";return 3;
        }
    }
    for (int n:{119,118,117,118,119,1,0,1,2}) {
        auto exact=reader.source(path,{24,1},n,0,live);
        if (number(exact)!=n || exact.size()!=native) return 4;
    }
    if (!reader.source(path,{24,1},20,960,[]{return true;}).isNull()) return 5;
    if (!reader.source(path,{25,1},20,960,live).isNull()) return 6;
    Sequence seq;
    seq.width=native.width(); seq.height=native.height();
    seq.videoTracks.resize(1);
    auto& clips=seq.videoTracks[0].clips;
    clips.push_back({"one","id","V1",{0,24},{0,{1,24}},{24,{1,24}}});
    clips.push_back({"two","id","V1",{24,48},{72,{1,24}},{96,{1,24}}});
    clips.front().transform.transition={"fx","two","dissolve",8,false};
    media::MediaInputs paths{{"id",{path,"video"}}};
    if (!hd) {
        QTemporaryDir scratch;
        if (!scratch.isValid()) return 37;
        PreviewCache cache;
        cache.root=scratch.path();
        cache.sequence=seq;
        cache.originals=paths;
        cache.count=48;
        cache.identity=QByteArray(32,'A');
        const auto file=PreviewCache::path(cache.root);
        const auto error=cache.run(false);
        if (!error.isEmpty() || cache.progress!=100) {
            std::cerr<<error.toStdString()<<" at "<<cache.progress<<"%\n";return 38;
        }
        for (int n:{0,16,23,24,47}) {
            const auto image=media::proxyFrame(file,n,48);
            if (image.width()!=960 || number(image)!=(n==23?71:n>=24?n+48:n)) return 39;
        }
        auto cached=paths;
        cached.at("id").proxy=media::ProgramProxy{manduo::pathFromUtf8(file.toStdString()),"hash",{24,1},48};
        media::MonitorReader fromCache(media::MonitorReader::Mode::Native);
        if (number(fromCache.program(seq,cached,7,0,live))!=7 ||
            !fromCache.program(seq,cached,24,0,live).isNull()) return 40;
        // With no readable inputs, only an exact cache hit can succeed.
        const auto saved=cache.originals;
        cache.originals.clear();
        cache.progress=0;
        if (!cache.run(false).isEmpty() || cache.progress!=100) return 41;
        cache.originals=saved;
        cache.sequence.videoTracks.front().clips.front().sourceStart.pts=9;
        cache.identity=QByteArray(32,'B');
        cache.cancelled=true;
        cache.run(true);
        if (number(media::proxyFrame(file,0,48))!=0) return 42;
        cache.cancelled=false;
        if (!cache.run(false).isEmpty() || number(media::proxyFrame(file,0,48))!=9) return 43;
        QFile damaged(file);
        if (!damaged.open(QIODevice::ReadWrite) || !damaged.seek(1536) ||
            damaged.write("invalid",7)!=7) return 44;
        damaged.close();
        cache.sources["missing"]=QByteArray(64,'a');
        if (cache.run(false).isEmpty()) return 45;
        cache.sources.clear();
        if (!cache.run(false).isEmpty() || number(media::proxyFrame(file,0,48))!=9) return 46;
        std::cout<<"Timeline cache: dissolve, reuse, bounds, cancelled edit, invalidation and damage OK\n";
    }
    auto get=[&](int n){return reader.program(seq,paths,n,960,live);};
    if (number(get(16))!=16 || number(get(23))!=71 || number(get(24))!=72) return 7;
    media::MonitorReader playback(media::MonitorReader::Mode::Playback);
    if (!playback.source(path,{24,1},0,0,live).isNull()) return 20;
    for(int n=0;n<120;++n) {
        const auto draft=playback.source(path,{24,1},n,960,live,native);
        if(draft.width()!=960 || number(draft)!=n) return 21;
    }
    for(int n:{75,44,71,31,60,119,2}) {
        auto draft=playback.source(path,{24,1},n,384,live);
        if (draft.width()!=384 || number(draft)!=n) return 22;
    }
    media::MonitorReader nativeReader(media::MonitorReader::Mode::Native);
    QImage old;
    for(int n=0;n<120;++n) {
        nativeReader.recycle(std::move(old));
        old=nativeReader.source(path,{24,1},n,0,live,native);
        if (old.size()!=native || old.format()!=QImage::Format_RGB32 || number(old)!=n) {
            std::cerr<<"native frame "<<n<<" got "<<number(old)<<" at "<<old.width()<<"\n";return 29;
        }
    }
    for (int n:{75,44,71,31,60,119,2}) {
        auto exact=nativeReader.source(path,{24,1},n,0,live,native);
        if (exact.size()!=native || number(exact)!=n) return 30;
    }
    for (int n:{16,23,24}) {
        auto frame=nativeReader.program(seq,paths,n,0,live);
        if (frame.size()!=native || number(frame)!=(n==16?16:n+48)) return 31;
    }
    if (!get(48).isNull()) return 8;
    media::MonitorReader ahead(media::MonitorReader::Mode::ReadAhead);
    for (int i=0;i<48;++i) {
        auto image=ahead.program(seq,paths,i,960,live);
        if (image.size()!=QSize(960,540) || image!=get(i)) return 18;
    }
    if (!ahead.program(seq,paths,0,960,[]{return true;}).isNull()) return 19;
    // Cached source pictures must not include any previous program dissolve.
    if (number(reader.source(path,{24,1},23,960,live))!=23) return 14;
    if (reader.source(path,{24,1},23,640,live).width()!=640) return 15;
    for (int n:{47,44,36,29,25,38,32,30,33}) {
        if (number(get(n))!=n+48) return 11;
        auto still=reader.program(seq,paths,n,0,live);
        if (still.size()!=native || number(still)!=n+48) return 12;
    }
    ++seq.height;
    if (!get(24).isNull()) return 13;
    --seq.height;
    clips.back().transform.scale=1.2;
    if (!get(24).isNull() || !get(20).isNull()) return 9;
    clips.back().transform={};
    paths["id"].proxy.emplace();
    if (!get(24).isNull()) return 10;
    std::cout<<"120 seeks, 18 full size, cache isolation, cancellation, rate, dissolve, cut, gap, effect and proxy OK\n";
}
