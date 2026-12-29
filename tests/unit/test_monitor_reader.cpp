// Default: 4k.mp4 from test_scrub_latency.py. With --hd: 1920x1080 24 fps counter.
#include "media/MonitorReader.h"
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

int main(int argc,char** argv) {
    if (argc==3 && std::string_view(argv[2])=="--monitor-sound") return monitorSound(argv[1]);
    const bool hd=argc==3 && std::string_view(argv[2])=="--hd";
    const bool portrait=argc==3 && std::string_view(argv[2])=="--portrait-full";
    if (argc!=2 && !hd && !portrait) return 2;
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
    auto number=[](const QImage& image) {
        if (image.isNull()) return -1;
        int value=0;
        for (int bit=0;bit<8;++bit)
            if (image.pixelColor((2*bit+1)*image.width()/16,image.height()/2).red()>128)
                value|=1<<bit;
        return value;
    };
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
    auto get=[&](int n){return reader.program(seq,paths,n,960,live);};
    if (number(get(16))!=16 || number(get(23))!=71 || number(get(24))!=72) return 7;
    if (!get(48).isNull()) return 8;
    media::MonitorReader ahead(media::MonitorReader::Mode::ReadAhead);
    for (int i=0;i<48;++i) {
        auto image=ahead.program(seq,paths,i,960,live);
        if (image.size()!=QSize(960,540) || image!=get(i)) return 18;
    }
    if (!ahead.program(seq,paths,0,960,[]{return true;}).isNull()) return 19;
    if (!hd) {
        // Both 4k.mp4 and the long-GOP long.mp4 encode the same 120 counters.
        // Compare full images as well as the independently encoded frame ID.
        auto sameFrame=[&](int n,int limit) {
            const auto image=ahead.source(path,{24,1},n,limit,live);
            const auto reference=reader.source(path,{24,1},n,limit,live);
            if (number(image)==n && image.width()==limit && image==reference) return true;
            std::cerr<<"read-ahead wanted "<<n<<" at "<<limit<<" got "<<number(image)
                     <<" reference "<<number(reference)<<"\n";
            return false;
        };
        // Reuse both readers through draining, rewind, and a second full pass.
        for (int pass=0;pass<2;++pass)
            for (int n=0;n<120;++n)
                if (!sameFrame(n,960)) return 20;
        for (int n:{119,118,96,95,96,2,1,0}) {
            if (!sameFrame(n,384) || !sameFrame(n,960)) return 21;
        }
        // Cancel an outstanding forward seek, then reuse the same decoder for
        // both a different request and the previously abandoned target.
        int polls=0;
        if (!ahead.source(path,{24,1},107,960,[&]{return ++polls>=4;}).isNull() || polls<4)
            return 22;
        for (int n:{3,4,107,108,109,0,1})
            if (!sameFrame(n,960)) return 23;
        std::cout<<"4K read-ahead: two 120-frame passes, rewind, resize and cancelled seek recovery OK\n";
    }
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
