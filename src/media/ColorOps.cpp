#include "ColorOps.h"
#include <QColor>
namespace manduo::media {
namespace {
using RGB=project::Cube::RGB;
RGB rgb(const std::string& name) {
    QColor c(QString::fromStdString(name));
    return {c.redF(),c.greenF(),c.blueF()};
}
double curve(const FxPoints& points,double x) {
    if (points.empty()) return x;
    auto next=std::upper_bound(points.begin(),points.end(),x,[](double v,const FxPoint& p){return v<p[0];});
    if (next==points.end()) return points.back()[1];
    if (next==points.begin()) return points.front()[1];
    const auto& a=*std::prev(next);
    return a[1]+(x-a[0])*(next->at(1)-a[1])/(next->at(0)-a[0]);
}
uchar byteOf(double v) {return uchar(std::clamp(v,0.,1.)*255+.5);}
}
void keyChroma(QImage& image,const VisualEffects& f) {
    if (f.chroma.empty()) return;
    const auto key=rgb(f.chroma);
    for (int y=0;y<image.height();++y) {
        auto p=image.scanLine(y);
        for (int x=0;x<image.width();++x,p+=4) {
            double d=0;
            for (int c=0;c<3;++c) {auto v=p[c]/255.-key[c];d+=v*v;}
            const auto u=std::clamp((std::sqrt(d)-f.tolerance)/std::max(1.e-12,f.softness),0.,1.);
            p[3]=uchar(p[3]*u*u*(3-2*u)+.5);
        }
    }
}
void gradeImage(QImage& image,const Transform& t,const project::Cube& cube) {
    const auto& f=t.effects;
    if (f.red.empty() && f.green.empty() && f.blue.empty() && f.luma.empty() && !cube.edge && f.whiteBalance.empty()) return;
    RGB scale{1,1,1};
    if (!f.whiteBalance.empty()) {
        auto neutral=rgb(f.whiteBalance);
        const double l=(neutral[0]+neutral[1]+neutral[2])/3;
        for (int c=0;c<3;++c) scale[c]=l/std::max(neutral[c],1./255.);
    }
    double table[3][256];
    const FxPoints* line[]{&f.red,&f.green,&f.blue};
    for (int c=0;c<3;++c) for (int j=0;j<256;++j)
        table[c][j]=curve(*line[c],std::clamp(j/255.*scale[c],0.,1.));
    // Exact, frame-local RGB memoization. Alpha stays untouched and collisions
    // recompute the original trilinear transform. No history across grade changes.
    struct Entry { unsigned key=0; uchar r=0,g=0,b=0; };
    std::vector<Entry> cache(cube.edge && image.width()>=320 ? 65536 : 0);
    for (int y=0;y<image.height();++y) {
        auto p=image.scanLine(y);
        for (int x=0;x<image.width();++x,p+=4) {
            const unsigned key = 1u + ((unsigned(p[0])<<16) | (unsigned(p[1])<<8) | p[2]);
            Entry* slot = cache.empty() ? nullptr : &cache[(key*2654435761u)>>16];
            if (slot && slot->key==key) {
                p[0]=slot->r; p[1]=slot->g; p[2]=slot->b;
                continue;
            }
            RGB v{table[0][p[0]],table[1][p[1]],table[2][p[2]]};
            if (!f.luma.empty()) {
                const double l=.2126*v[0]+.7152*v[1]+.0722*v[2],delta=curve(f.luma,l)-l;
                for (auto& a:v) a=std::clamp(a+delta,0.,1.);
            }
            if (cube.edge) {
                const auto lut=cube.map(v);
                for (int c=0;c<3;++c) v[c]+=f.strength*(lut[c]-v[c]);
            }
            for (int c=0;c<3;++c) p[c]=byteOf(v[c]);
            if (slot) *slot={key,p[0],p[1],p[2]};
        }
    }
}
void compositeImage(QImage& base,const QImage& top,const std::string& mode) {
    if (base.size()!=top.size()) return;
    const int op=mode=="multiply"?1:mode=="screen"?2:mode=="overlay"?3:0;
    for (int y=0;y<base.height();++y) {
        auto a=base.scanLine(y);
        auto b=top.constScanLine(y);
        for (int x=0;x<base.width();++x,a+=4,b+=4) {
            if (!b[3]) continue;
            const double da=a[3]/255.,sa=b[3]/255.,alpha=sa+da*(1-sa);
            for (int c=0;c<3;++c) {
                const double d=a[c]/255.,s=b[c]/255.;
                const double blend=op==1 ? d*s : op==2 ? 1-(1-d)*(1-s) :
                    op==3 ? (d<=.5?2*d*s:1-2*(1-d)*(1-s)) : s;
                a[c]=byteOf((sa*((1-da)*s+da*blend)+da*(1-sa)*d)/alpha);
            }
            a[3]=byteOf(alpha);
        }
    }
}
}
