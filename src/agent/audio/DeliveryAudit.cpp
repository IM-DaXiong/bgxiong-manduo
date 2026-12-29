#include "DeliveryAudit.h"
#include <QImage>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace manduo::agent {
namespace {
constexpr int rate=16000;
constexpr int block=rate/50; // Same 20 ms activity grid as timedStart.
constexpr int range=240*rate/1000;
using Samples=std::vector<double>;

QImage picture(const QByteArray& bytes) {
    const auto image=QImage::fromData(bytes,"JPEG");
    if(image.isNull())throw std::runtime_error("成片核对无法解码取证帧");
    return image.scaled(96,96,Qt::IgnoreAspectRatio,Qt::SmoothTransformation)
        .convertToFormat(QImage::Format_RGB888);
}

J comparePictures(const EvidenceWindow& original,const EvidenceWindow& render,J& issues) {
    if(original.frames!=render.frames || original.frames.size()<3)
        throw std::runtime_error("成片核对缺少同步的前后画面");
    double maxMae=0.,maxRms=0.,minAgreement=1.;
    int activePairs=0;
    QImage prevA,prevB;
    for(int i=0;i<original.frames.size();++i) {
        const auto a=picture(original.fullFrames.at(i)),b=picture(render.fullFrames.at(i));
        double error=0.,squared=0.,ref=0.,out=0.,dot=0.;
        for(int j=0;j<a.sizeInBytes();++j) {
            const int d=int(a.constBits()[j])-b.constBits()[j];
            error+=std::abs(d);
            squared+=d*d;
            if(!i)continue;
            // Only follow pixels that changed in the source. New pixels in
            // the export, such as captions, cannot substantiate an action.
            const int x=int(a.constBits()[j])-prevA.constBits()[j];
            if(std::abs(x)<16)continue;
            const int y=int(b.constBits()[j])-prevB.constBits()[j];
            ref+=x*x;
            out+=y*y;
            dot+=x*y;
        }
        maxMae=std::max(maxMae,error/a.sizeInBytes());
        maxRms=std::max(maxRms,std::sqrt(squared/a.sizeInBytes()));
        // Static originals are legitimate. For visible motion compare both
        // the direction and magnitude of the temporal difference images.
        if(ref>=16.*a.sizeInBytes()) {
            ++activePairs;
            minAgreement=std::min(minAgreement,std::clamp(2.*dot/(ref+out),0.,1.));
        }
        prevA=a;
        prevB=b;
    }
    const bool same=maxMae<=14. && maxRms<=26.;
    const bool continuous=minAgreement>=.45;
    if(!same)issues.push_back("动作时刻或前后画面与原片不符");
    if(!continuous)issues.push_back("成片未保留原片画面变化，可能存在冻结或错位");
    return {{"ok",same && continuous},{"frames",original.evidence.at("frames")},
            {"timesMs",original.evidence.at("timesMs")},{"sourceSha256",original.evidence.at("frameSha256")},
            {"renderSha256",render.evidence.at("frameSha256")},{"maxMae",maxMae},{"maxRms",maxRms},
            {"activePairs",activePairs},{"minMotionAgreement",minAgreement}};
}

// Read only the canonical 16 kHz mono PCM emitted by Film::listen.
Samples samples(const ListeningClip& clip) {
    const auto& wav=clip.wav;
    const auto* p=wav.constData();
    if(wav.size()<=44 || wav.size()%2 || !wav.startsWith("RIFF") || wav.mid(8,8)!="WAVEfmt " ||
       wav.mid(36,4)!="data" || qFromLittleEndian<quint16>(p+20)!=1 ||
       qFromLittleEndian<quint16>(p+22)!=1 || qFromLittleEndian<quint32>(p+24)!=rate ||
       qFromLittleEndian<quint16>(p+34)!=16 || qFromLittleEndian<quint32>(p+40)!=wav.size()-44 ||
       !(clip.seconds>0 && clip.seconds<=90))return {};
    const int size=int(std::lround(clip.seconds*rate));
    if(size>(wav.size()-44)/2)return {};
    Samples result(size);
    for(int i=0;i<size;++i)result[i]=qFromLittleEndian<qint16>(p+44+2*i)/32768.;
    return result;
}

struct Match {
    double xx=0.,yy=0.,xy=0.;
    double score() const {return xx>0 && yy>0 ? std::clamp(xy/std::sqrt(xx*yy),-1.,1.) : 0.;}
};

Match compare(const Samples& voice,const Samples& mix,int start,int first,int stop) {
    Match match;
    for(int i=first;i<stop;++i) {
        const int j=start+i;
        const double a=voice[i],b=j>=0 && j<int(mix.size())?mix[j]:0.;
        match.xx+=a*a;
        match.yy+=b*b;
        match.xy+=a*b;
    }
    return match;
}

Samples reduced(const Samples& wave) {
    Samples out(wave.size()/4);
    for(size_t i=0;i<out.size();++i)
        out[i]=(wave[4*i]+wave[4*i+1]+wave[4*i+2]+wave[4*i+3])*.25;
    return out;
}

// Search beyond the permitted delay so a shifted copy fails on timing
// instead of accepting a coincidental earlier correlation peak.
int delay(const Samples& voice,const Samples& mix,int start) {
    auto best=[](const Samples& a,const Samples& b,int expected,int center,int radius) {
        double score=-1.;
        int lag=0;
        for(int i=center-radius;i<=center+radius;++i) {
            const double value=compare(a,b,expected+i,0,int(a.size())).score();
            if(value>score || (value==score && std::abs(i)<std::abs(lag))) {
                score=value;
                lag=i;
            }
        }
        return lag;
    };
    const int coarse=best(reduced(voice),reduced(mix),start/4,0,range/4);
    return best(voice,mix,start,4*coarse-start%4,6);
}

J compareSpeech(const Stem& stem,const Samples& mix,double eventSec,J& issues) {
    const auto voice=samples(stem.clip);
    if(voice.empty() || mix.empty() || !(stem.startSec>=0 && stem.startSec<90)) {
        issues.push_back("旁白原件或成片听评音频缺失、格式或时间无效");
        return {{"ok",false}};
    }
    const int start=int(std::lround(stem.startSec*rate)),size=int(voice.size());
    const int lag=delay(voice,mix,start);
    const double correlation=compare(voice,mix,start+lag,0,size).score();
    std::vector<Match> blocks;
    double peak=0.;
    for(int i=0;i<size;i+=block) {
        const int end=std::min(i+block,size);
        const auto match=compare(voice,mix,start+lag,i,end);
        peak=std::max(peak,match.xx/(end-i));
        blocks.push_back(match);
    }
    int active=0,found=0;
    bool atEvent=false;
    for(int i=0;i<int(blocks.size());++i) {
        const auto& m=blocks[i];
        const int n=std::min(block,size-i*block);
        if(m.xx/n<std::max(1e-6,.01*peak))continue;
        ++active;
        // Energy alone could be supplied by the original track or music.
        if(m.yy/n<1e-6 || m.score()<.30)continue;
        ++found;
        const double time=(start+lag+i*block+n*.5)/rate;
        if(std::abs(time-eventSec)<=.13)atEvent=true;
    }
    const double ratio=active?double(found)/active:0.;
    const bool identified=correlation>=.52 && ratio>=.65;
    const bool timely=std::abs(lag)<=rate*80/1000;
    if(!identified)issues.push_back("成片声音缺失或与入选旁白原件不匹配");
    if(!timely)issues.push_back("成片旁白相对入轨时间偏离超过 80 毫秒");
    if(!atEvent)issues.push_back("动作时刻附近没有匹配的旁白发声");
    return {{"ok",identified && timely && atEvent},{"startSec",stem.startSec},{"correlation",correlation},
            {"delayMs",lag*1000./rate},{"activeRatio",ratio},{"activeBlocks",active},{"matchedBlocks",found},
            {"voicedAtEvent",atEvent}};
}
} // namespace

J auditDelivery(Film& film,const QString& source,const QString& draft,const J& lines,
                const QList<Stem>& speech,const ListeningClip& sound) {
    if(!lines.is_array() || lines.empty() || lines.size()!=size_t(speech.size()))
        throw std::runtime_error("成片核对需要逐句对应的旁白原件");
    QList<int> centers;
    for(const auto& line:lines)centers.append(line.at("frame").get<int>());
    const auto originals=film.evidenceWindows(source,centers,.30);
    const auto renders=film.evidenceWindows(draft,centers,.30);
    const auto mixed=samples(sound);
    J checks=J::array(),issues=J::array();
    for(int i=0;i<speech.size();++i) {
        J problems=J::array();
        const auto video=comparePictures(originals.at(i),renders.at(i),problems);
        const auto audio=compareSpeech(speech.at(i),mixed,centers[i]*film.duration()/film.frames,problems);
        checks.push_back({{"eventId",lines.at(i).at("eventId")},{"frame",centers[i]},{"ok",problems.empty()},
                          {"video",video},{"audio",audio},{"issues",problems}});
        for(const auto& problem:problems)
            issues.push_back("第"+std::to_string(i+1)+"句"+problem.get<std::string>());
    }
    return {{"ok",issues.empty()},{"checks",checks},{"issues",issues}};
}
} // namespace manduo::agent
