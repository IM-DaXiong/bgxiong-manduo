// Default: 4k.mp4 from test_scrub_latency.py. With --hd: 1920x1080 24 fps counter.
#include "media/MonitorReader.h"
#include "ui/workspace/MonitorPictures.h"
#include <cmath>
#include <iostream>
#include <string_view>
using namespace manduo;

int main(int argc,char** argv) {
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
