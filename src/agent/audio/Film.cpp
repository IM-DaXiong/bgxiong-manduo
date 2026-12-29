#include "Film.h"
#include <QProcess>
#include <QDir>
#include <QDataStream>
#include <QElapsedTimer>
#include <QCryptographicHash>
#include <QtEndian>
#include <cmath>
#include <algorithm>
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
        pcm+=exec("ffmpeg",{"-nostdin","-i",file,"-vn","-ar","16000","-ac","1","-f","s16le","pipe:1"});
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
