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
#include <set>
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

std::set<int> coverage(const Film& film,const QList<EvidenceWindow>& windows) {
    check(!windows.empty(),"no story windows");
    std::set<int> ids;
    int cursor=0,previous=-1;
    for(const auto& window:windows) {
        const auto& proof=window.evidence;
        const int begin=proof.at("coreBegin"),end=proof.at("coreEnd");
        check(begin==cursor && begin<=window.center && window.center<end && end<=film.frames,
              "noncontiguous core or center outside core");
        check(window.frames.size()<=11 && window.frames.size()==window.fullFrames.size() &&
              window.frames.at(proof.at("centerIndex").get<int>())==window.center &&
              proof.at("center")==window.center,"story window or center index");
        check(proof.at("strength")>=0 && proof.at("strength")<=255,"strength outside RGB range");
        check(!begin || window.frames.first()<=previous,"no overlap");
        int last=-1;
        for(int i=0;i<window.frames.size();++i) {
            const auto number=window.frames[i];
            check(number>last && number<film.frames && proof.at("frames").at(i)==number &&
                  proof.at("cutBefore").at(i).is_boolean(),"story ordering");
            const auto& jpeg=window.fullFrames[i];
            const auto image=QImage::fromData(jpeg);
            check(proof.at("frameSha256").at(i)==digest(jpeg) && !image.isNull() &&
                  std::max(image.width(),image.height())<=448,"story JPEG");
            const auto& rate=film.metadata.at("frameRate");
            check(proof.at("timesMs").at(i)==std::llround(1000.*number*rate.at("den").get<int>()/
                  rate.at("num").get<int>()),"incorrect story timestamp");
            last=number;
            ids.insert(number);
        }
        previous=last;
        cursor=end;
    }
    check(cursor==film.frames && *ids.begin()==0 && *ids.rbegin()==film.frames-1,"story endpoints");
    previous=0;
    for(int id:ids) {
        check(id-previous<=film.at(.65),"story gap");
        previous=id;
    }
    return ids;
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
    const auto segments=film.storyWindows(source);
    const auto overview=coverage(film,segments);
    check(overview.size()>=10,"too few full frames");
    bool sawFirst=false,sawSecond=false;
    for(int frame:overview) {
        if(std::abs(frame-first)<=3)sawFirst=true;
        if(std::abs(frame-second)<=3)sawSecond=true;
    }
    check(sawFirst && sawSecond,"repeated short motion not sampled");
    for(int part=0;part<segments.size();++part) {
        const auto& segment=segments[part];
        const int budget=part==1?18:6;
        const auto dense=film.localizeFrames(source,segment,budget);
        const auto& proof=dense.evidence;
        check(dense.frames.size()<=budget && dense.frames.size()==dense.fullFrames.size() &&
              dense.details.empty() && dense.frames.front()==segment.frames.front() &&
              dense.frames.back()==segment.frames.back(),"localized bounds or budget");
        check(proof.at("coreBegin")==segment.evidence.at("coreBegin") &&
              proof.at("coreEnd")==segment.evidence.at("coreEnd") && proof.at("center")==dense.center &&
              dense.frames.at(proof.at("centerIndex").get<int>())==dense.center,"localized center or core");
        int previous=-1;
        for(int i=0;i<dense.frames.size();++i) {
            const int frame=dense.frames[i];
            const auto& bytes=dense.fullFrames[i];
            check(frame>previous && proof.at("frames").at(i)==frame &&
                  proof.at("timesMs").at(i)==std::llround(1000.*frame*den/num) &&
                  proof.at("frameSha256").at(i)==digest(bytes),"localized order, timestamp or checksum");
            const int restored=cut+num/den;
            const bool cutHere=i && ((previous<cut && frame>=cut) || (previous<restored && frame>=restored));
            check(proof.at("cutBefore").at(i)==cutHere,"localized cut mapping");
            const auto image=QImage::fromData(bytes);
            check(image.size()==QSize(width,height) &&
                  (image.pixelColor(0,0).red()>128)==(frame>=cut && frame<restored),"localized image mismatch");
            if(budget==6) {
                const auto expected=dense.frames.front()+std::lround(
                    (dense.frames.back()-dense.frames.front())*i/5.);
                check(dense.frames.size()==6 && frame==expected,"low budget did not cover uniformly");
            } else if(i)check(frame-previous<=int(std::ceil(.3*num/den)),"localization gap");
            previous=frame;
        }
    }
    rejects([&]{film.localizeFrames(source,segments.front(),1);});
    rejects([&]{film.localizeFrames(source,{},6);});
    const auto around=film.transitionWindow(source,first,.8);
    check(around.frames.contains(first-1) && around.frames.contains(first+1) &&
          around.frames.size()>=5,"missing immediate neighbours");
    const auto before=film.transitionWindow(source,cut-1,.6);
    const auto after=film.transitionWindow(source,cut,.6);
    check(before.frames.back()==cut-1 && after.frames.front()==cut,"cross-cut continuity");
    rejects([&]{film.transitionWindow(source,-1,.4);});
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
        check(window.details.size()==window.frames.size(),"missing detail images");
        int last=-1;
        for(int j=0;j<window.frames.size();++j) {
            const int number=window.frames[j];
            check(number>last && number<count && std::abs(number-window.center)<=film.at(1.2),
                  "window order or radius");
            last=number;
            const auto& jpeg=window.fullFrames[j];
            check(proof.at("frameSha256").at(j)==digest(jpeg),"frame SHA");
            const auto detail=QImage::fromData(window.details.at(j));
            check(proof.at("detailSha256").at(j)==digest(window.details.at(j)) &&
                  !detail.isNull() && detail.width()==detail.height(),"detail JPEG or hash");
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
    for(double radius:{.65,1.8}) {
        const auto zoom=film.evidenceWindows(source,{cut},radius).front();
        check(zoom.frames.size()==5 && zoom.frames.front()==cut-film.at(radius) &&
              zoom.frames.back()==cut+film.at(radius) && zoom.frames[2]==cut,"follow-up radius");
    }
    rejects([&]{film.evidenceWindows(source,{cut},0.);});
    rejects([&]{film.evidenceWindows(source,{-1});});
    rejects([&]{film.evidenceWindows(source,{count});});
    cancelled=true;
    rejects([&]{film.storyWindows(source);});
    rejects([&]{film.evidenceWindows(source,{first});});
    std::cout<<"PASS "<<width<<"x"<<height<<" "<<num<<"/"<<den
             <<" "<<overview.size()<<" overview frames, "<<windows.size()<<" windows\n";
}

void shortChanges(const QString& data,const QString& ffmpeg) {
    QTemporaryDir temp;
    check(temp.isValid(),"missing temporary directory");
    const auto source=temp.filePath("brief.mp4");
    constexpr int first=22,second=52,held=106;
    // Two identical two-frame events inside a single window. Both must
    // outrank an even brighter one-frame artifact at the same location.
    encode(ffmpeg,source,768,432,25,1,150,[&](int frame,QImage& pixels) {
        pixels.fill(Qt::black);
        QPainter painter(&pixels);
        if(frame==9 || (frame>=first && frame<=first+1) || (frame>=second && frame<=second+1))
            painter.fillRect(96,108,144,108,frame==9?Qt::white:Qt::green);
        painter.fillRect(480,216,144,108,frame>=held?Qt::yellow:Qt::blue);
    });
    Film film(data,source,[]{return false;});
    const auto windows=film.storyWindows(source);
    const auto ids=coverage(film,windows);
    check(windows.size()==2 && ids.count(first) && ids.count(second),"repeated brief states collapsed");
    const auto& brief=windows.front();
    check((brief.center==first || brief.center==second) && brief.frames.contains(brief.center+1) &&
          brief.evidence.at("strength")>0,"flash outranked two-frame change or missing supporting frame");
    check(windows.back().center>=held && windows.back().center<=held+1 &&
          windows.back().evidence.at("strength")>0,"persistent color change missed");
    const auto details=film.evidenceWindows(source,{brief.center});
    check(QImage::fromData(brief.fullFrames.front()).width()>=384 &&
          QImage::fromData(details.front().fullFrames.front()).size()==QSize(640,360),"frame scales");
    const auto dense=film.localizeFrames(source,brief,18);
    check(dense.center==brief.center && dense.frames.size()<=18 &&
          dense.fullFrames.at(dense.evidence.at("centerIndex").get<int>())==details.front().fullFrames[2],
          "localized peak differs from original 640px frame");
    std::cout<<"PASS 6s repeated two-frame state, flash and persistent change\n";
}

void longCoverage(const QString& data,const QString& ffmpeg) {
    QTemporaryDir temp;
    check(temp.isValid(),"missing temporary directory");
    const auto source=temp.filePath("long.mp4");
    constexpr int count=60*25;
    encode(ffmpeg,source,192,144,25,1,count,[](int frame,QImage& pixels) {
        pixels.fill(Qt::black);
        if(frame>=300 && frame<400) {
            // Frequent global cuts.
            pixels.fill(frame%8<4?Qt::white:Qt::black);
        } else if(frame>=600 && frame<700) {
            // A panning high-contrast background with no local state change.
            QPainter painter(&pixels);
            for(int x=(frame*4)%32-32;x<192;x+=32)painter.fillRect(x,0,16,144,Qt::white);
        } else if(frame==155 || (frame>=954 && frame<958) || (frame>=1454 && frame<1458)) {
            QPainter painter(&pixels);
            painter.fillRect(24,36,48,36,Qt::green);
        }
    });
    Film film(data,source,[]{return false;});
    const auto windows=film.storyWindows(source);
    coverage(film,windows);
    check(windows.size()==15,"60s window count");
    const auto strength=[&](int i){return windows.at(i).evidence.at("strength").get<double>();};
    check(strength(0)==0. && strength(1)==0. && strength(3)==0.,"still, flash or cuts dominated");
    check(strength(9)>strength(6) && strength(14)>strength(6),"global pan outranked local motion");
    check(windows[9].center>=954 && windows[9].center<958 &&
          windows[14].center>=1454 && windows[14].center<1458,"late repeated event skipped");
    std::cout<<"PASS 60s coverage, cuts, pan and late repeated states\n";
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
    coverage(film,film.storyWindows(source));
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
    shortChanges(data,ffmpeg);
    longCoverage(data,ffmpeg);
    return 0;
} catch(const std::exception& error) {
    std::cerr<<error.what()<<std::endl;
    return 1;
}
