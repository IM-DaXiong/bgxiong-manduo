#include "Mask.h"
#include <QPainter>
#include <QPolygonF>
namespace manduo::media {
FxPoints maskAt(const VisualEffects& f,double frame) {
    auto points=f.points;
    sampleEffects(f.shapeKeys,frame,[&](const ShapeKey& a,const ShapeKey& b,double u) {
        for (size_t i=0;i<points.size();++i) for (int j=0;j<2;++j)
            points[i][j]=a.points[i][j]+u*(b.points[i][j]-a.points[i][j]);
    });
    return points;
}
namespace {
// Separable sliding windows, including a clipped kernel at each picture edge.
QImage box(const QImage& src,int radius,int channels) {
    auto pass=[&](const QImage& image,bool vertical) {
        QImage out(image.size(),image.format());
        const int length=vertical?image.height():image.width();
        for (int row=0;row<(vertical?image.width():image.height());++row) {
            auto a=vertical?image.constBits()+row*channels:image.constScanLine(row);
            auto b=vertical?out.bits()+row*channels:out.scanLine(row);
            auto step=vertical?image.bytesPerLine():channels;
            int sum[4]{};
            int start=0,end=0;
            for (int i=0;i<length;++i) {
                while (end<length && end<=i+radius) {
                    for (int c=0;c<channels;++c) sum[c]+=a[end*step+c];
                    ++end;
                }
                while (start<i-radius) {
                    for (int c=0;c<channels;++c) sum[c]-=a[start*step+c];
                    ++start;
                }
                for (int c=0;c<channels;++c) b[i*step+c]=uchar((sum[c]+(end-start)/2)/(end-start));
            }
        }
        return out;
    };
    return pass(pass(src,false),true);
}
}
bool applyMask(QImage& image,const VisualEffects& f,double frame) {
    if (f.shape.empty()) return true;
    const auto points=maskAt(f,frame);
    if (!validShape(f.shape,points)) return false;
    const auto w=image.width(),h=image.height();
    QImage matte(w,h,QImage::Format_Grayscale8);
    if (matte.isNull()) return false;
    matte.fill(0);
    QPolygonF path;
    for (auto p:points) path<<QPointF(p[0]*w,p[1]*h);
    QPainter painter(&matte);
    painter.setPen(Qt::NoPen);
    painter.setBrush(Qt::white);
    painter.setRenderHint(QPainter::Antialiasing);
    if (f.shape=="ellipse") painter.drawEllipse(QRectF(path[0],path[1]));
    else if (f.shape=="rect") painter.drawRect(QRectF(path[0],path[1]));
    else painter.drawPolygon(path);
    painter.end();
    if (f.feather>0) matte=box(matte,std::max(1,qRound(f.feather*std::min(w,h))),1);
    QImage altered;
    if (f.local=="blur") altered=box(image,f.radius,4);
    if (f.local=="mosaic") {
        altered=image.copy();
        const int size=f.radius;
        for (int y=0;y<h;y+=size) for (int x=0;x<w;x+=size) {
            const int bottom=std::min(y+size,h),right=std::min(x+size,w);
            int64_t sum[3]{};
            for (int j=y;j<bottom;++j) {
                auto row=image.constScanLine(j);
                for (int i=x;i<right;++i) for (int c=0;c<3;++c) sum[c]+=row[i*4+c];
            }
            const int count=(bottom-y)*(right-x);
            for (auto& v:sum) v=(v+count/2)/count;
            for (int j=y;j<bottom;++j) {
                auto row=altered.scanLine(j);
                for (int i=x;i<right;++i) for (int c=0;c<3;++c) row[i*4+c]=uchar(sum[c]);
            }
        }
    }
    for (int y=0;y<h;++y) {
        const auto m=matte.constScanLine(y);
        auto dst=image.scanLine(y);
        auto src=altered.isNull()?nullptr:altered.constScanLine(y);
        for (int x=0;x<w;++x,dst+=4) {
            const int opacity=f.inverted?255-m[x]:m[x];
            if (!src) dst[3]=uchar((dst[3]*opacity+127)/255);
            else if (opacity) for (int c=0;c<3;++c)
                dst[c]=uchar((dst[c]*(255-opacity)+src[x*4+c]*opacity+127)/255);
        }
    }
    return true;
}
}
