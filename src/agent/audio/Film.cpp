#include "Film.h"
#include <QProcess>
#include <QDir>
#include <QDataStream>
#include <QElapsedTimer>
#include <QCryptographicHash>
#include <QFile>
#include <QtEndian>
#include <cmath>
#include <algorithm>
#include <map>
#include <vector>
#include <stdexcept>

namespace manduo::agent {
QString hashBytes(const QByteArray& bytes) {
    return QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex();
}
double ListeningClip::gain(double targetRms) const {
    if(peak < -55 || seconds<0.25)throw std::runtime_error("候选音频无有效声音");
    return std::round(std::clamp(std::min(targetRms-rms,-4.-peak),-60.,24.)*10.)/10.;
}
J ListeningClip::evidence() const {
    return {{"seconds",seconds},{"rmsDb",rms},{"peakDb",peak},{"wavSha256",hashBytes(wav).toStdString()}};
}
QByteArray Film::exec(const QString& name,QStringList args) {
    if(cancel_())throw std::runtime_error("已停止");
    QProcess p;
    p.setWorkingDirectory(bin_);
    p.start(bin_+"/"+name,QStringList{"-v","error"}+args);
    if(!p.waitForStarted(6000))throw std::runtime_error("无法启动已登记的媒体组件");
    QElapsedTimer timer;timer.start();
    while(!p.waitForFinished(200) && p.state()!=QProcess::NotRunning) {
        if(cancel_() || timer.elapsed()>120000) {
            p.kill();p.waitForFinished(3000);
            throw std::runtime_error(cancel_()?"已停止":"媒体分析超时");
        }
    }
    auto bytes=p.readAllStandardOutput();
    if(p.exitStatus()!=QProcess::NormalExit || p.exitCode() || bytes.isEmpty())
        throw std::runtime_error("无法解码完整媒体，请检查文件是否损坏");
    return bytes;
}

namespace {
// Use a low-resolution, uniformly sampled pass only to locate short actions.
// Keep local motion visible even with a still background. Broad cuts/flashes
// can dominate full-frame differences, so discount uniform global changes.
constexpr int side = 96, area = side*side;
double activity(const uchar* before,const uchar* now) {
    constexpr int block = 16;
    int total=0,local=0;
    for(int y=0;y<side;y+=block)for(int x=0;x<side;x+=block) {
        int delta=0;
        for(int j=y;j<y+block;++j)for(int i=x;i<x+block;++i) {
            const int k=j*side+i;
            delta+=std::abs(int(before[k])-int(now[k]));
        }
        total+=delta;
        local=std::max(local,delta);
    }
    return double(local)/(block*block)-.75*total/area;
}
}

QList<PlotFrame> Film::plotFrames(const QString& path) {
    const int step=std::max(1,at(.125));
    const int count=1+(frames-1)/step;
    const auto filter=QString("select=not(mod(n\\,%1)),scale=%2:%2:flags=area,format=gray").arg(step).arg(side);
    const auto raw=exec("ffmpeg",{"-nostdin","-i",path,"-map","0:v:0","-an","-vf",filter,
        "-fps_mode","passthrough","-frames:v",QString::number(count),"-f","rawvideo","pipe:1"});
    if(raw.size()!=qsizetype(count)*area)throw std::runtime_error("时序抽样与源片帧数不一致");

    // Always include both endpoints and the intervening timeline. Add up to
    // three distinct bursts, showing a lead-in, the change and its aftermath.
    std::map<int,QString> picks;
    for(int i=0;i<=6;++i)picks.emplace(int(std::lround((frames-1)*i/6.)),"timeline");
    std::vector<std::pair<double,int>> peaks;
    const auto pixels=reinterpret_cast<const uchar*>(raw.constData());
    for(int i=1;i<count;++i) {
        const auto score=activity(pixels+(i-1)*area,pixels+i*area);
        if(score>3.)peaks.emplace_back(score,i*step);
    }
    std::stable_sort(peaks.begin(),peaks.end(),[](auto a,auto b){return a.first>b.first;});
    std::vector<int> centers;
    const int distance=std::max(step*5,frames/10);
    for(const auto& [score,center]:peaks) {
        if(std::any_of(centers.begin(),centers.end(),[&](int t){return std::abs(t-center)<distance;}))continue;
        centers.push_back(center);
        picks[center-step]="before";
        picks[center]="motion";
        picks[std::min(frames-1,center+step*2)]="after";
        if(centers.size()==3)break;
    }
    if(picks.size()<2)throw std::runtime_error("缺少可比较的时序画面");
    QStringList selected;
    for(const auto& item:picks)selected.append(QString("eq(n\\,%1)").arg(item.first));
    const auto decode="select="+selected.join('+')+",scale=448:448:force_original_aspect_ratio=decrease:force_divisible_by=2";
    // Select by decode index, without seeking or fps duplication. Only the
    // analysis frames are scaled. The project still imports the original.
    const auto bytes=exec("ffmpeg",{"-nostdin","-i",path,"-map","0:v:0","-an","-vf",decode,
        "-fps_mode","passthrough","-frames:v",QString::number(selected.size()),"-q:v","2",
        "-f","image2pipe","-c:v","mjpeg","pipe:1"});
    qsizetype offset=0;
    QList<PlotFrame> result;
    for(const auto& [frame,reason]:picks) {
        auto end=bytes.indexOf("\xff\xd9",offset);
        if(end<0 || bytes.mid(offset,2)!="\xff\xd8")throw std::runtime_error("时序画面解码不完整");
        result.append(PlotFrame{frame,bytes.mid(offset,end+2-offset),reason});
        offset=end+2;
    }
    if(offset!=bytes.size())throw std::runtime_error("时序画面与取证位置不一致");
    return result;
}
Film::Film(const QString& data,const QString& source,std::function<bool()> cancel): cancel_(std::move(cancel)) {
    QFile active(data+"/runtimes/active.json");
    if(!active.open(QIODevice::ReadOnly))throw std::runtime_error("找不到当前本机运行时");
    auto version=QString::fromStdString(J::parse(active.readAll().toStdString()).at("ffmpeg").get<std::string>());
    if(version.isEmpty() || version.contains('/') || version.contains('\\') || version.contains(".."))
        throw std::runtime_error("媒体运行时版本无效");
    bin_=data+"/runtimes/ffmpeg/"+version;
    auto info=J::parse(exec("ffprobe",{"-show_streams","-of","json",source}).toStdString());
    J v;
    for(const auto& stream:info.at("streams")) {
        if(stream.at("codec_type")=="audio")hasSound=true;
        if(stream.at("codec_type")=="video" && v.is_null())v=stream;
    }
    if(!v.is_object())throw std::runtime_error("请选择含画面的视频");
    auto rate=QString::fromStdString(v.at("r_frame_rate").get<std::string>()).split('/');
    int num=rate.value(0).toInt(),den=rate.value(1).toInt();
    frames=QString::fromStdString(v.value("nb_frames","")).toInt();
    if(num<=0 || den<=0 || frames<=0 || v.value("avg_frame_rate","")!=v.value("r_frame_rate",""))
        throw std::runtime_error("请选择有完整帧数的恒定帧率短片");
    metadata={{"width",v.at("width")},{"height",v.at("height")},{"frameRate",{{"num",num},{"den",den}}},
              {"frames",frames},{"kbps",int(std::clamp(QString::fromStdString(v.value("bit_rate","0")).toDouble()/1000.,500.,150000.))},
              {"sourceAudio",hasSound}};
    if(duration()<5.99 || duration()>60.05)throw std::runtime_error("请选择 6 至 60 秒的短片");
}
int Film::at(double seconds) const {return int(std::lround(seconds*frames/duration()));}
double Film::duration() const {
    auto& f=metadata.at("frameRate");
    return double(frames)*f.at("den").get<int>()/f.at("num").get<int>();
}
QByteArray Film::storyboard(const QString& path) {
    auto filter=QString("fps=6/%1,scale=288:288:force_original_aspect_ratio=decrease,pad=288:288:(ow-iw)/2:(oh-ih)/2,tile=3x2")
        .arg(duration(),0,'f',6);
    return exec("ffmpeg",{"-nostdin","-i",path,"-an","-vf",filter,"-frames:v","1","-f","image2pipe","-c:v","mjpeg","pipe:1"});
}
ListeningClip Film::listen(const QStringList& files) {
    QByteArray pcm;
    for(const auto& file:files) {
        if(cancel_())throw std::runtime_error("已停止");
        pcm+=exec("ffmpeg",{"-nostdin","-i",file,"-map","0:a:0","-vn","-ar","16000","-ac","1","-f","s16le","pipe:1"});
        if(pcm.size()>32000*90)throw std::runtime_error("音频超出短片听评长度");
    }
    if(pcm.isEmpty() || pcm.size()%2)throw std::runtime_error("听评没有完整的 PCM");
    double sum=0,peak=0;
    for(qsizetype i=0;i<pcm.size();i+=2) {
        double x=qFromLittleEndian<qint16>(pcm.constData()+i)/32768.;
        sum+=x*x;peak=std::max(peak,std::abs(x));
    }
    QByteArray wav;
    QDataStream out(&wav,QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData("RIFF",4);out<<quint32(pcm.size()+36);
    out.writeRawData("WAVEfmt ",8);out<<quint32(16)<<quint16(1)<<quint16(1)<<quint32(16000)<<quint32(32000)<<quint16(2)<<quint16(16);
    out.writeRawData("data",4);out<<quint32(pcm.size());wav+=pcm;
    auto db=[](double x){return 20*std::log10(std::max(0.000001,x));};
    return {wav,db(std::sqrt(sum/(pcm.size()/2))),db(peak),pcm.size()/32000.};
}
}
