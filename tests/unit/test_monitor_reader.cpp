// Supply the 4k.mp4 counter from tests/acceptance/test_scrub_latency.py.
#include "media/MonitorReader.h"
#include <iostream>
using namespace manduo;

int main(int argc,char** argv) {
    if (argc!=2) return 2;
    const std::filesystem::path path(argv[1]);
    media::MonitorReader reader;
    constexpr auto live=[] {return false;};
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
        if (number(exact)!=n || exact.size()!=QSize(3840,2160)) return 4;
    }
    if (!reader.source(path,{24,1},20,960,[]{return true;}).isNull()) return 5;
    if (!reader.source(path,{25,1},20,960,live).isNull()) return 6;
    Sequence seq;
    seq.width=3840; seq.height=2160;
    seq.videoTracks.resize(1);
    auto& clips=seq.videoTracks[0].clips;
    clips.push_back({"one","id","V1",{0,24},{0,{1,24}},{24,{1,24}}});
    clips.push_back({"two","id","V1",{24,48},{72,{1,24}},{96,{1,24}}});
    clips.front().transform.transition={"fx","two","dissolve",8,false};
    media::MediaInputs paths{{"id",{path,"video"}}};
    auto get=[&](int n){return reader.program(seq,paths,n,960,live);};
    if (number(get(16))!=16 || number(get(23))!=71 || number(get(24))!=72) return 7;
    if (!get(48).isNull()) return 8;
    clips.back().transform.scale=1.2;
    if (!get(24).isNull() || !get(20).isNull()) return 9;
    clips.back().transform={};
    paths["id"].proxy.emplace();
    if (!get(24).isNull()) return 10;
    std::cout<<"120 seeks, 9 full size, cancellation, rate, dissolve, cut, gap, effect and proxy OK\n";
}
