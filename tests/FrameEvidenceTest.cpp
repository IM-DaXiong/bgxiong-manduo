// Offline frame verification. Only the local FFmpeg runtime and synthetic
// material created inside a temporary directory are used.
#include "agent/audio/Film.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QProcess>
#include <QTemporaryDir>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace manduo::agent;

namespace {
void check(bool condition,const char* message) {
    if(!condition)throw std::runtime_error(message);
}
std::string digest(const QByteArray& data) {
    return QCryptographicHash::hash(data,QCryptographicHash::Sha256).toHex().toStdString();
}
template<class Operation>
void rejects(Operation operation) {
    try { operation(); }
    catch(const std::runtime_error&) { return; }
    throw std::runtime_error("invalid/cancelled request succeeded");
}

template<class Paint>
void encode(const QString& ffmpeg,const QString& source,int width,int height,int num,int den,int count,Paint paint) {
    QProcess encoder;
    encoder.start(ffmpeg,{"-nostdin","-v","error","-f","rawvideo","-pixel_format","rgb24",
        "-video_size",QString("%1x%2").arg(width).arg(height),
        "-framerate",QString("%1/%2").arg(num).arg(den),"-i","pipe:0","-an","-c:v","libx264",
        "-threads","1","-preset","ultrafast","-qp","0","-pix_fmt","yuv420p",source});
    check(encoder.waitForStarted(5000),"cannot start FFmpeg");
    QImage pixels(width,height,QImage::Format_RGB888);
    check(pixels.bytesPerLine()==width*3,"unexpected row padding");
    for(int frame=0;frame<count;++frame) {
        paint(frame,pixels);
        const auto n=pixels.sizeInBytes();
        check(encoder.write(reinterpret_cast<const char*>(pixels.constBits()),n)==n,"cannot write frame");
    }
    encoder.closeWriteChannel();
    check(encoder.waitForFinished(30000) && encoder.exitStatus()==QProcess::NormalExit &&
          !encoder.exitCode(),"cannot encode fixture");
}

void exercise(const QString& data,const QString& ffmpeg,int width,int height,int num,int den) {
    QTemporaryDir temp;
    check(temp.isValid(),"missing temporary directory");
    const auto source=temp.filePath("fixture.mp4");
    const int count=int(std::lround(8.75*num/den)),cut=count/2;
    const int first=count/6,second=(count*5)/6;
    const QRect region(width/8,height/3,width/5,height/5);
    // Two identical short changes plus a full-frame cut to a different shot.
    encode(ffmpeg,source,width,height,num,den,count,[&](int frame,QImage& pixels) {
        pixels.fill(frame>=cut && frame<cut+num/den?Qt::white:Qt::black);
        if(std::abs(frame-first)<=2 || std::abs(frame-second)<=2) {
            QPainter painter(&pixels);
            painter.fillRect(region,Qt::green);
        }
    });

    bool cancelled=false;
    Film film(data,source,[&](){return cancelled;});
    check(film.frames==count && !film.hasSound,"fixture metadata");
    const auto overview=film.plotFrames(source);
    check(overview.size()>=10 && overview.size()<=36 && overview.front().frame==0 &&
          overview.back().frame==count-1,"overview endpoints");
    int previous=-1;
    bool sawFirst=false,sawSecond=false;
    for(const auto& sample:overview) {
        check(sample.frame>previous && sample.frame-previous<=film.at(1.1),"overview gap");
        previous=sample.frame;
        if(std::abs(sample.frame-first)<=3)sawFirst=true;
        if(std::abs(sample.frame-second)<=3)sawSecond=true;
    }
    check(sawFirst && sawSecond,"repeated short motion not sampled");
    const QList<int> ids{second,first,cut,0,count-1,first+film.at(.4)};
    const auto windows=film.evidenceWindows(source,ids);
    check(windows.size()==ids.size(),"missing windows");
    for(int i=0;i<windows.size();++i) {
        const auto& window=windows[i];
        const auto& proof=window.evidence;
        check(window.center==ids[i] && window.frames.size()==5 && window.fullFrames.size()==5,
              "window sizes or requested order");
        const auto centerIndex=proof.at("centerIndex").get<int>();
        check(window.frames.at(centerIndex)==window.center && proof.at("center")==window.center,"center mismatch");
        check(proof.at("sheetSha256")==digest(window.jpeg) && !QImage::fromData(window.jpeg).isNull(),
              "window JPEG");
        int last=-1;
        for(int j=0;j<window.frames.size();++j) {
            const int number=window.frames[j];
            check(number>last && number<count && std::abs(number-window.center)<=film.at(1.2),
                  "window order or radius");
            last=number;
            const auto& jpeg=window.fullFrames[j];
            check(proof.at("frameSha256").at(j)==digest(jpeg),"frame SHA");
            check(proof.at("frames").at(j)==number &&
                  proof.at("timesMs").at(j)==std::llround(1000.*number*den/num),"source timing");
            const auto image=QImage::fromData(jpeg);
            check(image.width()==width && image.height()==height,"unexpected aspect or upscaling");
            const bool changed=std::abs(number-first)<=2 || std::abs(number-second)<=2;
            const auto rgb=image.pixelColor(region.center());
            check((rgb.green()>rgb.red()+100)==changed,"decoded frame not at requested index");
            if(i<2)check(proof.at("cutBefore").at(j)==false,"local motion misidentified as a shot cut");
        }
        if(i<2) {
            const auto& crop=proof.at("crop");
            const double x=crop.at("x"),y=crop.at("y"),w=crop.at("width"),h=crop.at("height");
            check(x>=0 && x+w<=1.000001 && y>=0 && y+h<=1.000001 &&
                  x*width<=region.center().x() && (x+w)*width>=region.center().x() &&
                  y*height<=region.center().y() && (y+h)*height>=region.center().y(),"motion crop");
        }
    }
    check(windows[2].evidence.at("cutBefore").at(2)==true,"hard cut not identified");
    check(!windows[2].evidence.contains("translation"),"hard cut reported as translation");
    check(windows[1].fullFrames[3]==windows[5].fullFrames[2],"overlapping frame mismatch");
    rejects([&]{film.evidenceWindows(source,{-1});});
    rejects([&]{film.evidenceWindows(source,{count});});
    cancelled=true;
    rejects([&]{film.evidenceWindows(source,{first});});
    std::cout<<"PASS "<<width<<"x"<<height<<" "<<num<<"/"<<den
             <<" "<<overview.size()<<" overview frames, "<<windows.size()<<" windows\n";
}

void translations(const QString& data,const QString& ffmpeg) {
    QTemporaryDir temp;
    check(temp.isValid(),"missing temporary directory");
    const auto source=temp.filePath("directions.mp4");
    constexpr int width=320,height=240,span=75;
    // Displacements in pixels over the full 2.4-second window. In the last
    // window the five sampled positions look like a continuous rightward
    // translation, but a brief cut separates the third and fourth samples.
    struct Motion {int dx,dy; const char* axis;};
    const QList<Motion> motions={{60,0,"right"},{-60,0,"left"},{0,-48,"up"},{0,48,"down"},
                                 {0,0,nullptr},{60,0,nullptr}};
    encode(ffmpeg,source,width,height,25,1,span*int(motions.size()),[&](int frame,QImage& pixels) {
        const int index=frame/span,t=frame%span-span/2;
        const auto& m=motions[index];
        pixels.fill(Qt::white);
        if(index==motions.size()-1 && t>=2 && t<=6) {
            pixels.fill(Qt::black);
            return;
        }
        QPainter painter(&pixels);
        painter.fillRect(124+t*m.dx/60,80+t*m.dy/60,72,80,Qt::blue);
    });
    Film film(data,source,[]{return false;});
    film.plotFrames(source);
    QList<int> centers;
    for(int i=0;i<motions.size();++i)centers.append(i*span+span/2);
    const auto windows=film.evidenceWindows(source,centers);
    check(windows.size()==motions.size(),"missing direction window");
    check(windows.back().evidence.at("cutBefore").at(3)==true,"missed intervening cut");
    for(int i=0;i<windows.size();++i) {
        const auto& proof=windows[i].evidence;
        const auto& m=motions[i];
        if(!m.axis) {
            check(!proof.contains("translation"),"static or interrupted motion reported as translation");
            continue;
        }
        check(proof.contains("translation"),"slow motion undetected");
        const auto& offset=proof.at("translation");
        check(offset.at("axis")==m.axis,"incorrect direction");
        const auto& patch=offset.at("patchXYPercent");
        check(patch.size()==3 && offset.at("alignedError")<offset.at("fixedError"),"patch evidence");
        for(int j=0;j<2;++j) {
            const double expected=offset.at(j?"dyPct":"dxPct");
            check(std::abs(patch.back().at(j).get<int>()-patch.front().at(j).get<int>()-expected)<=1.01,
                  "patch coordinate displacement");
        }
        check(std::abs(offset.at("dxPct").get<double>()-100.*m.dx/width)<2. &&
              std::abs(offset.at("dyPct").get<double>()-100.*m.dy/height)<2.,"incorrect displacement");
    }
    std::cout<<"PASS four directions, still frame and cut between samples\n";
}
}

int main(int argc,char** argv) try {
    QCoreApplication app(argc,argv);
    const auto args=app.arguments();
    if(args.size()!=2)return 2;
    const auto data=args.at(1);
    QFile active(data+"/runtimes/active.json");
    check(active.open(QIODevice::ReadOnly),"missing active.json");
    const auto version=QString::fromStdString(J::parse(active.readAll().toStdString()).at("ffmpeg").get<std::string>());
    check(!version.isEmpty() && !version.contains('/') && !version.contains('\\') &&
          !version.contains(".."),"invalid FFmpeg version");
    const auto ffmpeg=data+"/runtimes/ffmpeg/"+version+"/ffmpeg";
    exercise(data,ffmpeg,320,180,25,1);
    exercise(data,ffmpeg,180,320,30000,1001);
    translations(data,ffmpeg);
    return 0;
} catch(const std::exception& error) {
    std::cerr<<error.what()<<std::endl;
    return 1;
}
