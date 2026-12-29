// No project, models or user material. All frames and PCM are made in memory.
#include "agent/audio/DeliveryAudit.h"
#include <QCoreApplication>
#include <QDataStream>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QProcess>
#include <QTemporaryDir>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>

using namespace manduo::agent;
namespace {
constexpr int rate=16000;
using Signal=std::vector<qint16>;

void check(bool condition,const char* message) {
    if(!condition)throw std::runtime_error(message);
}

ListeningClip wave(const Signal& pcm) {
    QByteArray bytes;
    QDataStream stream(&bytes,QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    const auto count=quint32(pcm.size()*2);
    stream.writeRawData("RIFF",4);
    stream<<quint32(36+count);
    stream.writeRawData("WAVEfmt ",8);
    stream<<quint32(16)<<quint16(1)<<quint16(1)<<quint32(rate)<<quint32(rate*2)<<quint16(2)<<quint16(16);
    stream.writeRawData("data",4);
    stream<<count;
    for(auto sample:pcm)stream<<sample;
    return {bytes,-20.,-6.,double(pcm.size())/rate};
}

// Two different, repeatable, band-limited noise bursts with quiet edges.
Signal cue(int seed) {
    std::minstd_rand rng(seed);
    Signal pcm(6*rate/5);
    double value=0;
    for(int i=rate/20;i<int(pcm.size())-rate/20;++i) {
        value=.8*value+.2*(int(rng()%26001)-13000);
        pcm[i]=qint16(value);
    }
    return pcm;
}

ListeningClip mix(const Signal& a,const Signal& b,int lag,bool muteCenter=false) {
    std::minstd_rand rng(18);
    Signal pcm(6*rate);
    for(auto& value:pcm)value=qint16(int(rng()%601)-300);
    auto add=[&](const Signal& line,int start) {
        for(int i=0;i<int(line.size());++i) {
            const int sample=start+lag+i;
            if(!muteCenter || std::abs(sample-rate*8/5)>rate/6)pcm.at(sample)+=line[i];
        }
    };
    add(a,rate);
    add(b,rate*17/5);
    return wave(pcm);
}

void encode(const QString& ffmpeg,QStringList args,const QByteArray& input={}) {
    QProcess process;
    process.start(ffmpeg,QStringList{"-nostdin","-v","error"}+args);
    check(process.waitForStarted(5000),"cannot start fixture encoder");
    if(!input.isEmpty())check(process.write(input)==input.size(),"cannot feed fixture encoder");
    process.closeWriteChannel();
    if(!process.waitForFinished(30000) || process.exitStatus()!=QProcess::NormalExit || process.exitCode())
        throw std::runtime_error("cannot encode fixture "+process.readAllStandardError().toStdString());
}

void video(const QString& ffmpeg,const QString& path,int fixedFrame=-1,int shift=0) {
    QByteArray data;
    QImage pixels(320,180,QImage::Format_RGB888);
    for(int i=0;i<150;++i) {
        pixels.fill(Qt::white);
        {
            QPainter painter(&pixels);
            const int index=fixedFrame<0?std::min(149,i+shift):fixedFrame;
            painter.fillRect((3*index)%240,44,64,86,Qt::blue);
        }
        data.append(reinterpret_cast<const char*>(pixels.constBits()),pixels.sizeInBytes());
    }
    encode(ffmpeg,{"-f","rawvideo","-pixel_format","rgb24","-video_size","320x180","-framerate","25",
                   "-i","pipe:0","-c:v","libx264","-preset","ultrafast","-pix_fmt","yuv420p","-qp","0",path},data);
}

void exercise(const QString& data,const QString& ffmpeg) {
    QTemporaryDir temp;
    check(temp.isValid(),"temporary directory unavailable");
    const auto source=temp.filePath("source.mp4"),draft=temp.filePath("render.mp4");
    const auto shifted=temp.filePath("shift.mp4"),frozen=temp.filePath("freeze.mp4");
    video(ffmpeg,source);
    const auto a=cue(22),b=cue(39);
    // Include 23.8 ms of transport delay, resampling, a background and AAC.
    encode(ffmpeg,{"-i",source,"-f","s16le","-ar","16000","-ac","1","-i","pipe:0",
        "-c:v","libx264","-crf","24","-preset","ultrafast","-ar","48000","-ac","2",
        "-c:a","aac","-b:a","160k",draft},mix(a,b,381).wav.mid(44));
    // Generate exactly 150 exposures even when the content is identical.
    // A trim of one frame cannot supply a stable input cadence to tpad.
    video(ffmpeg,shifted,-1,6);
    video(ffmpeg,frozen,40);
    Film film(data,source,[]{return false;});
    const auto rendered=film.listen({draft});
    const J lines=J::array({{{"eventId",8},{"frame",40}},{{"eventId",11},{"frame",100}}});
    const QList<Stem> voices={{wave(a),1.,0.},{wave(b),3.4,0.}};
    auto audit=[&](const QString& path,const ListeningClip& sound) {
        const auto report=auditDelivery(film,source,path,lines,voices,sound);
        check(report.at("checks").size()==2 && report.at("ok")==report.at("issues").empty(),
              "audit status or cue count");
        return report;
    };
    const auto correct=audit(draft,rendered);
    std::cout<<correct.dump()<<std::endl;
    check(correct.at("ok")==true,"aligned AAC mix rejected");
    for(int i=0;i<2;++i) {
        const auto& row=correct.at("checks").at(i);
        const auto& visual=row.at("video");
        check(row.at("eventId")==lines.at(i).at("eventId") && row.at("frame")==lines.at(i).at("frame") &&
              visual.at("frames").size()==5 && visual.at("frames").at(2)==row.at("frame") &&
              visual.at("activePairs")>0 && visual.at("sourceSha256").size()==5 &&
              visual.at("renderSha256").size()==5,"missing five-frame provenance");
        check(std::abs(row.at("audio").at("delayMs").get<double>()-381000./rate)<5.,
              "incorrect AAC delay");
    }
    const auto late=audit(draft,mix(a,b,rate/5));
    check(late.at("ok")==false && late.at("checks").at(0).at("audio").at("delayMs")>150,"late voice");
    const auto swapped=audit(draft,mix(b,a,0));
    check(swapped.at("ok")==false && swapped.at("checks").at(0).at("audio").at("ok")==false &&
          swapped.at("checks").at(1).at("audio").at("ok")==false,"exchanged cues");
    const auto missing=audit(draft,mix(a,{},0));
    check(missing.at("ok")==false && missing.at("checks").at(0).at("ok")==true &&
          missing.at("checks").at(1).at("audio").at("ok")==false,"bed counted as missing narration");
    const auto gap=audit(draft,mix(a,b,0,true));
    check(gap.at("ok")==false && gap.at("checks").at(0).at("audio").at("voicedAtEvent")==false,
          "silence at event accepted");
    const auto offset=audit(shifted,rendered);
    check(offset.at("ok")==false && offset.at("checks").at(0).at("video").at("ok")==false,"shifted frames");
    const auto still=audit(frozen,rendered);
    check(still.at("ok")==false && still.at("checks").at(0).at("video").at("minMotionAgreement")<.45,
          "freeze with correct central frame");
    Film staticFilm(data,frozen,[]{return false;});
    check(auditDelivery(staticFilm,frozen,frozen,lines,voices,rendered).at("ok")==true,"static original rejected");
}
}

int main(int argc,char** argv) try {
    QCoreApplication app(argc,argv);
    const auto args=app.arguments();
    if(args.size()!=2)return 2;
    QFile active(args[1]+"/runtimes/active.json");
    check(active.open(QIODevice::ReadOnly),"missing active.json");
    const auto version=QString::fromStdString(J::parse(active.readAll().toStdString()).at("ffmpeg").get<std::string>());
    check(!version.isEmpty() && !version.contains('/') && !version.contains('\\') && !version.contains(".."),
          "invalid FFmpeg version");
    exercise(args[1],args[1]+"/runtimes/ffmpeg/"+version+"/ffmpeg");
    std::cout<<"PASS delivery frames, AAC, timing, silence, swap and freeze"<<std::endl;
    return 0;
} catch(const std::exception& error) {
    std::cerr<<error.what()<<std::endl;
    return 1;
}
