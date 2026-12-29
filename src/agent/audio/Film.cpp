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
#include <QImage>
#include <QPainter>
#include <QBuffer>
#include <array>
#include <iterator>
#include <optional>
#include <set>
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
// This low-resolution pass is only a motion and discontinuity detector. The
// observations themselves are decoded by source frame number in original aspect.
constexpr int side=48;
constexpr int block=6;
constexpr int cells=side/block;
constexpr int area=side*side;
constexpr int stride=3*area;

struct Difference {
    double mean=0, peak=0, coverage=0;
    std::array<double,cells*cells> local{};
    bool abrupt() const {return mean>32 && coverage>.50;}
};
Difference difference(const uchar* first,const uchar* last) {
    Difference result;
    for(int y=0;y<side;++y)for(int x=0;x<side;++x) {
        const int p=3*(y*side+x);
        int distance=0;
        for(int c=0;c<3;++c)distance+=std::abs(int(last[p+c])-int(first[p+c]));
        result.mean+=distance;
        result.coverage+=distance>3*24;
        result.local[(y/block)*cells+x/block]+=distance;
    }
    result.mean/=3*area;
    result.coverage/=area;
    for(auto& v:result.local) {
        v/=3*block*block;
        result.peak=std::max(result.peak,v);
    }
    return result;
}


// Measure only coherent image-plane translation. A pan can produce the
// same signal as subject motion, so this never establishes causality,
// contact, identity or a real-world direction. Ambiguous matches abstain.
std::optional<QPoint> displacement(const QImage& a,const QImage& b) {
    auto error=[&](int dx,int dy) {
        const int left=std::max(0,-dx),right=std::min(side,side-dx);
        const int top=std::max(0,-dy),bottom=std::min(side,side-dy);
        int sum=0;
        for(int y=top;y<bottom;++y) {
            const auto u=a.constScanLine(y),v=b.constScanLine(y+dy);
            for(int i=3*left;i<3*right;++i)sum+=std::abs(int(u[i])-v[i+dx*3]);
        }
        return double(sum)/(3*(bottom-top)*(right-left));
    };
    const double raw=error(0,0);
    if(raw<1.)return {};
    constexpr int extent=side/3;
    double best=raw;
    QPoint match;
    std::vector<std::pair<QPoint,double>> scores;
    for(int y=-extent;y<=extent;++y)for(int x=-extent;x<=extent;++x) {
        auto distance=error(x,y);
        scores.emplace_back(QPoint(x,y),distance);
        if(distance<best) {
            best=distance;
            match=QPoint(x,y);
        }
    }
    if(best>raw*.30 || std::abs(match.x())==extent || std::abs(match.y())==extent)return {};
    for(const auto& [pos,value]:scores)
        if((pos-match).manhattanLength()>2 && value<best+raw*.12)return {};
    return match;
}

J translation(const QList<QImage>& images,const QList<bool>& cuts) {
    if(images.size()<3 || cuts.contains(true))return nullptr;
    auto scaled=[](const QImage& image) {
        return image.scaled(side,side,Qt::IgnoreAspectRatio,Qt::SmoothTransformation)
                    .convertToFormat(QImage::Format_RGB888);
    };
    const auto start=scaled(images.front()),middle=scaled(images[images.size()/2]),last=scaled(images.back());
    const auto whole=displacement(start,last);
    if(!whole || whole->manhattanLength()<3)return nullptr;
    const auto first=displacement(start,middle),second=displacement(middle,last);
    if(!first || !second || (*first+*second-*whole).manhattanLength()>1 ||
       QPoint::dotProduct(*first,*second)<=0)return nullptr;
    const int x=whole->x(),y=whole->y();
    if(std::max(std::abs(x),std::abs(y))<2*std::min(std::abs(x),std::abs(y)))return nullptr;
    const char* axis=std::abs(x)>std::abs(y)?(x>0?"right":"left"):(y>0?"down":"up");
    // Compare identical source pixels before and after alignment. Give the
    // reviewer a high-contrast patch it can locate in the three full frames.
    double raw=0,aligned=0,bestGain=0;
    int samples=0;
    QPoint anchor;
    for(int j=1;j<side-1;j+=3)for(int i=1;i<side-1;i+=3) {
        const QPoint p(i,j);
        auto inside=[](QPoint q) {return q.x()>0 && q.x()<side-1 && q.y()>0 && q.y()<side-1;};
        if(!inside(p+*first) || !inside(p+*whole))continue;
        double before=0,after=0;
        for(int row=-1;row<=1;++row) {
            auto patch=[&](const QImage& image,QPoint q) {
                return image.constScanLine(q.y()+row)+(q.x()-1)*3;
            };
            const auto a=patch(start,p),b=patch(middle,p),c=patch(last,p);
            const auto movedB=patch(middle,p+*first),movedC=patch(last,p+*whole);
            for(int n=0;n<9;++n) {
                before+=std::abs(a[n]-b[n])+std::abs(a[n]-c[n]);
                after+=std::abs(a[n]-movedB[n])+std::abs(a[n]-movedC[n]);
            }
        }
        raw+=before;
        aligned+=after;
        samples+=54;
        if(before-after>bestGain) {
            anchor=p;
            bestGain=before-after;
        }
    }
    if(!samples || bestGain<=0 || aligned>=raw*.35)return nullptr;
    auto point=[](QPoint p){return J::array({std::lround(100.*(p.x()+.5)/side),std::lround(100.*(p.y()+.5)/side)});};
    return {{"dxPct",100.*x/side},{"dyPct",100.*y/side},{"axis",axis},
            {"patchXYPercent",{point(anchor),point(anchor+*first),point(anchor+*whole)}},
            {"fixedError",std::round(raw*100/samples)/100.},{"alignedError",std::round(aligned*100/samples)/100.}};
}

QList<int> nearbyFrames(const Film& film,int center) {
    if(center<0 || center>=film.frames)throw std::runtime_error("候选时刻超出视频范围");
    const int radius=std::max(1,film.at(1.2));
    const int inside=std::max(1,film.at(.4));
    const int begin=std::max(0,center-radius),end=std::min(film.frames-1,center+radius);
    std::set<int> positions{begin,std::max(begin,center-inside),center,std::min(end,center+inside),end};
    // At either end fill the largest available gap, never repeat/reflect an
    // image to suggest a preceding or subsequent state that was not observed.
    while(positions.size()<5) {
        int best=1,next=0,prev=begin;
        for(int p:positions) {
            if(p-prev>best) {
                best=p-prev;
                next=prev+best/2;
            }
            prev=p;
        }
        if(best<=1)break;
        positions.insert(next);
    }
    return QList<int>(positions.begin(),positions.end());
}

// Accumulate local motion within the center shot. A fixed square through the
// entire strip keeps movement in scene coordinates, without following a hand
// or changing its apparent movement by re-centering each image.
QRect motionCrop(QSize image,const QList<Difference>& changes,const QList<bool>& cutBefore,int center) {
    int a=center,b=center;
    while(a>0 && !cutBefore[a])--a;
    while(b+1<cutBefore.size() && !cutBefore[b+1])++b;
    std::array<double,cells*cells> weights{};
    for(int i=a+1;i<=b;++i) {
        const auto& change=changes[i];
        const double weight=(i==center || i==center+1)?1.:.5;
        for(size_t n=0;n<weights.size();++n)
            weights[n]+=weight*std::max(0.,change.local[n]-change.mean-2.);
    }
    const int w=image.width(),h=image.height(),edge=std::max(1,int(.78*std::min(w,h)));
    QPoint focus(w/2,h/2);
    double best=0;
    for(int y=0;y<cells;++y)for(int x=0;x<cells;++x) {
        double score=0;
        for(int v=0;v<cells;++v)for(int u=0;u<cells;++u) {
            const auto dx=double(x-u)*w/(cells*edge),dy=double(y-v)*h/(cells*edge);
            score+=weights[v*cells+u]*std::max(0.,1.-4.*(dx*dx+dy*dy));
        }
        if(score>best) {
            best=score;
            focus=QPoint((2*x+1)*w/(2*cells),(2*y+1)*h/(2*cells));
        }
    }
    return QRect(std::clamp(focus.x()-edge/2,0,w-edge),std::clamp(focus.y()-edge/2,0,h-edge),edge,edge);
}

QByteArray strip(const QList<QImage>& images,const QRect& crop) {
    const QSize whole=images.front().size().scaled(280,280,Qt::KeepAspectRatio);
    constexpr int detail=208, gap=6;
    const int width=std::max(whole.width(),detail);
    QImage page((width+gap)*int(images.size())+gap,whole.height()+detail+3*gap,QImage::Format_RGB32);
    if(page.isNull())throw std::runtime_error("无法创建动作对照图");
    page.fill(Qt::darkGray);
    QPainter painter(&page);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    for(int i=0;i<images.size();++i) {
        int left=gap+i*(width+gap);
        painter.drawImage(QRect(QPoint(left+(width-whole.width())/2,gap),whole),images[i]);
        painter.drawImage(QRect(left+(width-detail)/2,whole.height()+2*gap,detail,detail),images[i],crop);
    }
    painter.end();
    QBuffer out;
    if(!out.open(QIODevice::WriteOnly) || !page.save(&out,"JPEG",95))
        throw std::runtime_error("无法编码动作对照图");
    return out.data();
}
}

QMap<int,QByteArray> Film::decodeFrames(const QString& path,const QList<int>& indices,int bound) {
    const std::set<int> unique(indices.begin(),indices.end());
    if(unique.empty())return {};
    QStringList selected;
    for(int index:unique)selected.append(QString("eq(n\\,%1)").arg(index));
    const auto limit=std::min(bound,std::max(metadata.at("width").get<int>(),metadata.at("height").get<int>()));
    const auto decode="select="+selected.join('+')+QString(",scale=%1:%1:force_original_aspect_ratio=decrease:force_divisible_by=2").arg(limit);
    // Decode each requested position once, even if several windows overlap.
    const auto bytes=exec("ffmpeg",{"-nostdin","-i",path,"-map","0:v:0","-an","-vf",decode,
        "-fps_mode","passthrough","-frames:v",QString::number(selected.size()),"-q:v","2",
        "-f","image2pipe","-c:v","mjpeg","pipe:1"});
    QMap<int,QByteArray> result;
    qsizetype offset=0;
    for(int frame:unique) {
        const auto end=bytes.indexOf("\xff\xd9",offset);
        if(end<0 || bytes.mid(offset,2)!="\xff\xd8")throw std::runtime_error("时序画面解码不完整");
        result.insert(frame,bytes.mid(offset,end+2-offset));
        offset=end+2;
    }
    if(offset!=bytes.size())throw std::runtime_error("时序画面与取证位置不一致");
    return result;
}

QList<PlotFrame> Film::plotFrames(const QString& path) {
    if(frames<2)throw std::runtime_error("缺少可比较的时序画面");
    // Bound the RGB buffer even at unusual input frame rates.
    const int step=std::max(1,1+(frames-1)/7200);
    const int count=1+(frames-1)/step;
    const auto filter=QString("select=not(mod(n\\,%1)),scale=%2:%2:flags=area,format=rgb24").arg(step).arg(side);
    const auto raw=exec("ffmpeg",{"-nostdin","-i",path,"-map","0:v:0","-an","-vf",filter,
        "-fps_mode","passthrough","-frames:v",QString::number(count),"-f","rawvideo","pipe:1"});
    if(raw.size()!=qsizetype(count)*stride)throw std::runtime_error("时序抽样与源片帧数不一致");
    const auto pixels=reinterpret_cast<const uchar*>(raw.constData());
    std::vector<Difference> changes(count);
    for(int i=1;i<count;++i) {
        if(cancel_())throw std::runtime_error("已停止");
        changes[i]=difference(pixels+(i-1)*stride,pixels+i*stride);
    }

    std::vector<std::pair<double,int>> peaks;
    QList<int> cuts;
    for(int i=1;i<count;++i) {
        const auto& delta=changes[i];
        const auto neighbor=std::max(changes[i-1].mean,i+1<count?changes[i+1].mean:0.);
        if(delta.abrupt() && (delta.mean>1.8*neighbor || delta.mean>70)) {
            cuts.append(i*step);
            continue;
        }
        const auto score=delta.peak-delta.mean;
        if(score>5.)peaks.emplace_back(score,i*step);
    }
    // Never move or remove a regular point to make room for a motion peak.
    const int regular=std::min(frames,std::clamp(int(std::ceil(duration()))+1,10,36));
    QMap<int,QString> picks;
    for(int i=0;i<regular;++i)picks.insert(int(std::lround((frames-1.)*i/(regular-1))),"timeline");
    std::stable_sort(peaks.begin(),peaks.end(),[](auto a,auto b){return a.first>b.first;});
    const int room=std::min(36,regular+int(std::ceil(duration()/5.)));
    const int distance=std::max(1,at(.26));
    for(const auto& [score,frame]:peaks) {
        if(picks.size()>=room)break;
        auto next=picks.lowerBound(frame);
        if(next!=picks.end() && next.key()-frame<distance)continue;
        if(next!=picks.begin() && frame-std::prev(next).key()<distance)continue;
        picks.insert(frame,"motion");
    }
    const auto all=decodeFrames(path,picks.keys(),320);
    QList<PlotFrame> result;
    for(auto it=picks.cbegin();it!=picks.cend();++it)
        result.append(PlotFrame{it.key(),all.value(it.key()),it.value()});
    scannedSource_=path;
    cuts_=std::move(cuts);
    return result;
}

QList<EvidenceWindow> Film::evidenceWindows(const QString& path,const QList<int>& centers) {
    QList<EvidenceWindow> result;
    QList<int> indices;
    for(int center:centers) {
        EvidenceWindow window;
        window.center=center;
        window.frames=nearbyFrames(*this,center);
        indices.append(window.frames);
        result.append(std::move(window));
    }
    const auto all=decodeFrames(path,indices,640);
    for(auto& window:result) {
        if(cancel_())throw std::runtime_error("已停止");
        const int centerIndex=int(window.frames.indexOf(window.center));
        QList<QImage> images;
        QList<bool> cuts;
        QList<Difference> changes;
        QImage previous;
        J marks=J::array(),times=J::array(),hashes=J::array(),breaks=J::array();
        for(int frame:window.frames) {
            const auto jpeg=all.value(frame);
            const auto image=QImage::fromData(jpeg,"JPEG");
            if(image.isNull() || (!images.empty() && images.front().size()!=image.size()))
                throw std::runtime_error("无法核实动作窗口画面");
            const auto small=image.scaled(side,side,Qt::IgnoreAspectRatio,Qt::SmoothTransformation)
                                  .convertToFormat(QImage::Format_RGB888);
            bool cut=false;
            Difference delta;
            if(!previous.isNull()) {
                delta=difference(previous.constBits(),small.constBits());
                // A full-rate scan, when available, also detects cuts that
                // land between two otherwise similar evidence samples.
                if(path==scannedSource_) {
                    const auto left=window.frames[images.size()-1];
                    const auto it=std::upper_bound(cuts_.cbegin(),cuts_.cend(),left);
                    cut=(it!=cuts_.cend() && *it<=frame);
                } else cut=delta.abrupt();
            }
            previous=small;
            changes.append(delta);
            cuts.append(cut);
            images.append(image);
            window.fullFrames.append(jpeg);
            marks.push_back(frame);
            times.push_back(std::llround(frame*duration()*1000./frames));
            hashes.push_back(hashBytes(jpeg).toStdString());
            breaks.push_back(cut);
        }
        const auto size=images.front().size();
        const auto crop=motionCrop(size,changes,cuts,centerIndex);
        window.jpeg=strip(images,crop);
        window.evidence={{"center",window.center},{"centerIndex",centerIndex},
            {"frames",marks},{"timesMs",times},{"cutBefore",breaks},
            {"crop",{{"x",double(crop.x())/size.width()},{"y",double(crop.y())/size.height()},
                     {"width",double(crop.width())/size.width()},{"height",double(crop.height())/size.height()}}},
            {"frameSha256",hashes},{"sheetSha256",hashBytes(window.jpeg).toStdString()}};
        const auto shift=translation(images,cuts);
        if(!shift.is_null())window.evidence["translation"]=shift;
    }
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
