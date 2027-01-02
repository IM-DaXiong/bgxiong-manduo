#include "Engine.h"
#include "AudioEnvelope.h"
#include "PlaybackTrace.h"
#include "MediaProbe.h"
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/log.h>
#include <libswscale/swscale.h>
}
#include "domain/SpeedMap.h"
#include "CutDetector.h"
#include "SourceClock.h"
#include <mutex>
#include "common/PathUtf8.h"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif
#endif

#include <atomic>
#include <memory>
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <algorithm>
#include <fstream>
#include <chrono>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <sstream>
#include <vector>
#include <thread>
#include <condition_variable>
#include <deque>
#include <cstdarg>
#include <cstring>
#include <limits>
#include <mutex>

#ifdef _WIN32
#include <stdlib.h>
#endif

#if defined(__has_include)
#if __has_include(<mlt-7/framework/mlt.h>)
#include <mlt-7/framework/mlt.h>
#elif __has_include(<framework/mlt.h>)
#include <framework/mlt.h>
#else
#error "MLT headers not found"
#endif
#else
#include <framework/mlt.h>
#endif

#ifdef MANDUO_STILL_IMAGE
#include <QImageReader>
#include "TransformLayers.h"
#include "ColorOps.h"
#include "Mask.h"
#include "ProxyFrame.h"
#include <QGuiApplication>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QPainter>
#endif

namespace manduo::media {
// Only the program listener owns these controls. UI writes the target; the
// decoder alone advances the ramp. Filters borrow them until the tractor closes.
struct MonitorGain {
    double trackLevel = 1;
    Id track;
    double clipDb{},clipPan{};
    bool muted{};
    std::atomic<float> peaks[2]{},pan{};
    std::atomic<float> target{1};
    float applied = 1;
    std::atomic<std::shared_ptr<const Transform>> targetCurve;
    std::shared_ptr<const Transform> appliedCurve;
};

namespace {
// The bundled avformat consumer packs the final planar AAC samples with
// a short stride but submits 1024 samples to the encoder. Complete that
// block in interleaved form before the consumer separates channels.
int padAacTail(mlt_frame frame,void** buffer,mlt_audio_format* fmt,int* rate,int* channels,int* samples) {
    auto filter=static_cast<mlt_filter>(mlt_frame_pop_audio(frame));
    auto props=MLT_FILTER_PROPERTIES(filter);
    const auto rc=mlt_frame_get_audio(frame,buffer,fmt,rate,channels,samples);
    if (rc || !*buffer || *samples<=0) return rc;
    const auto left=mlt_properties_get_int(props,"remaining");
    mlt_properties_set_int(props,"remaining",left-1);
    const int residual=(mlt_properties_get_int(props,"residual")+*samples)%1024;
    mlt_properties_set_int(props,"residual",residual);
    if (left!=1 || !residual) return rc;
    const int n=*samples+1024-residual;
    const int stride=mlt_audio_format_size(*fmt,1,1);
    if (stride<=0 || *channels<1 || *channels>64) return 1;
    const int bytes=n * stride * (*channels);
    auto* padded=static_cast<unsigned char*>(mlt_pool_alloc(bytes));
    if (!padded) return 1;
    std::memset(padded,0,bytes);
    if (*fmt==mlt_audio_float || *fmt==mlt_audio_s32) {
        for (int c=0;c<*channels;++c)
            std::memcpy(padded+c*n*stride,static_cast<unsigned char*>(*buffer)+c * (*samples) * stride, (*samples) * stride);
    } else std::memcpy(padded,*buffer,(*samples) * stride * (*channels));
    *buffer=padded;
    *samples=n;
    return mlt_frame_set_audio(frame,padded,*fmt,bytes,mlt_pool_release);
}

// Route the chosen channel to both speakers before per-clip pan and level.
static int routeChannel(mlt_frame frame,void** buffer,mlt_audio_format* fmt,int* rate,int* channels,int* samples) {
    auto filter=static_cast<mlt_filter>(mlt_frame_pop_audio(frame));
    const int side=mlt_properties_get_int(MLT_FILTER_PROPERTIES(filter),"side");
    *fmt=mlt_audio_f32le;
    const int rc=mlt_frame_get_audio(frame,buffer,fmt,rate,channels,samples);
    if (rc || !*buffer || *channels<2) return rc;
    const bool planar=*fmt==mlt_audio_float || *fmt==mlt_audio_s32;
    const auto stride=*fmt==mlt_audio_s16 ? 2 : *fmt==mlt_audio_u8 ? 1 : 4;
    auto* bytes=static_cast<unsigned char*>(*buffer);
    for (int i=0;i<*samples;++i) {
        const int src=planar ? side * (*samples)+i : i * (*channels)+side;
        for (int c=0;c<*channels;++c) if (c!=side) {
            const int dst=planar ? c * (*samples)+i : i * (*channels)+c;
            std::memcpy(bytes+dst*stride,bytes+src*stride,stride);
        }
    }
    return 0;
}

// Apply the envelope to the decoded samples. No optional MLT volume plugin required.
int envelopeAudio(mlt_frame frame, void** buffer, mlt_audio_format* fmt, int* rate, int* channels, int* samples) {
    auto filter = static_cast<mlt_filter>(mlt_frame_pop_audio(frame));
    auto props = MLT_FILTER_PROPERTIES(filter);
    const double offset = mlt_filter_get_position(filter, frame) - mlt_properties_get_double(props, "start");
    *fmt = mlt_audio_f32le;
    const int rc = mlt_frame_get_audio(frame, buffer, fmt, rate, channels, samples);
    if (rc || !*buffer || *samples <= 0) return rc;
    auto* live = static_cast<MonitorGain*>(mlt_properties_get_data(props,"monitorGain",nullptr));
    const double gain = live ? live->target.load(std::memory_order_relaxed)
                             : mlt_properties_get_double(props, "amplitude");
    const double from = live ? live->applied : gain;
    // The decoder takes one snapshot per frame. A null live curve means that
    // the last point was removed, not that we should reuse the original curve.
    auto snapshot = live ? live->targetCurve.load(std::memory_order_acquire) : nullptr;
    const auto* curve = live ? snapshot.get()
                             : static_cast<const Transform*>(mlt_properties_get_data(props,"automation",nullptr));
    const auto* previous = live ? live->appliedCurve.get() : curve;
    const int ramp = from == gain && previous == curve ? 0 : std::min(*samples, std::max(1,*rate / 200));
    const double pan=live?live->pan.load(std::memory_order_relaxed):mlt_properties_get_double(props,"pan");
    const auto* duck=static_cast<const std::vector<DuckPoint>*>(mlt_properties_get_data(props,"duck",nullptr));
    float peaks[2]{};
    const auto* smap=static_cast<const SpeedMap*>(mlt_properties_get_data(props,"speedMap",nullptr));
    const double source=mlt_properties_get_double(props,"start");
    const double length = mlt_properties_get_double(props, "lengthFrames");
    const double fadeIn = mlt_properties_get_double(props, "attack");
    const double fadeOut = mlt_properties_get_double(props, "release");
    for (int i = 0; i < *samples; ++i) {
        const double x = offset + double(i) / *samples;
        const double srcPos = smap ? smap->sourceAtTimeline(x) : (source + x);
        const auto automation = [srcPos](const Transform* t) {
            return t ? std::pow(10.,motionAt(*t,srcPos).gainDb/20.) : 1.;
        };
        const double factor = automation(curve);
        double levelNow = gain * factor;
        if (i < ramp) {
            const double oldLevel = from * (previous == curve ? factor : automation(previous));
            levelNow = oldLevel + (levelNow - oldLevel) * (i + 1) / ramp;
        }
        const double envelope = levelNow * (duck?std::pow(10.,duckDbAt(*duck,x)/20.):1.)
                                  * (fadeIn > 0 ? std::clamp(x / fadeIn, 0., 1.) : 1.)
                                  * (fadeOut > 0 ? std::clamp((length - x) / fadeOut, 0., 1.) : 1.);
        for (int c = 0; c < *channels; ++c) {
            const double level=envelope*(*channels<2?1.0:c==0?1-std::max(0.,pan):c==1?1+std::min(0.,pan):1.0);
            const int k = (*fmt == mlt_audio_float || *fmt == mlt_audio_s32) ? c * *samples + i : i * *channels + c;
            if (*fmt == mlt_audio_f32le || *fmt == mlt_audio_float)
                static_cast<float*>(*buffer)[k] *= static_cast<float>(level);
            else if (*fmt == mlt_audio_s16)
                static_cast<int16_t*>(*buffer)[k] = static_cast<int16_t>(std::clamp(static_cast<int16_t*>(*buffer)[k]*level,-32768.,32767.));
            else if (*fmt == mlt_audio_s32 || *fmt == mlt_audio_s32le)
                static_cast<int32_t*>(*buffer)[k] = static_cast<int32_t>(std::clamp(static_cast<int32_t*>(*buffer)[k]*level,-2147483648.,2147483647.));
            else return 1;
            if (live && c<2) {
                const float v=(*fmt==mlt_audio_f32le || *fmt==mlt_audio_float)?static_cast<float*>(*buffer)[k]:
                    *fmt==mlt_audio_s16?static_cast<int16_t*>(*buffer)[k]/32768.f:static_cast<int32_t*>(*buffer)[k]/2147483648.f;
                peaks[c]=std::max(peaks[c],std::abs(v));
            }
        }
    }
    if (live) {
        if (*channels==1) peaks[1]=peaks[0];
        for (int i=0;i<2;++i) {
            auto seen=live->peaks[i].load(std::memory_order_relaxed);
            while (peaks[i]>seen && !live->peaks[i].compare_exchange_weak(seen,peaks[i],std::memory_order_relaxed)) {}
        }
        live->applied = static_cast<float>(gain);
        live->appliedCurve = std::move(snapshot);
    }
    return 0;
}

#ifdef MANDUO_STILL_IMAGE
struct VisualLayer {
    Transform t;
    double width,height,start,length,origin;
    std::optional<SpeedMap> speedMap;
    project::Cube cube;
    bool adjustment{};
};

int paintVisual(mlt_frame frame,uint8_t** data,mlt_image_format* format,int* w,int* h,int) {
    auto* filter=static_cast<mlt_filter>(mlt_frame_pop_service(frame));
    auto* layer=static_cast<const VisualLayer*>(mlt_properties_get_data(MLT_FILTER_PROPERTIES(filter),"visual",nullptr));
    const auto at=(layer->adjustment?mlt_frame_get_position(frame):mlt_filter_get_position(filter,frame))-layer->start;
    const double srcPos = layer->speedMap ? layer->speedMap->sourceAtTimeline(at) : (layer->origin + at);
    std::optional<Transform> interpolated;
    if (!layer->t.effects.gradeKeys.empty()) {
        interpolated=layer->t;
        gradeAt(*interpolated,srcPos);
    }
    const auto& t=interpolated?*interpolated:layer->t;
    const auto k=motionAt(t,srcPos);
    *format=mlt_image_rgba;
    if (mlt_frame_get_image(frame,data,format,w,h,1) || !*data || *format!=mlt_image_rgba) return 1;
    QImage output(*data,*w,*h,*w*4,QImage::Format_RGBA8888);
    QImage input=output.copy();
    if (input.isNull()) return 1;
    keyChroma(input,t.effects);
    if (!applyMask(input,t.effects,srcPos)) return 1;
    if (t.brightness || t.contrast!=1 || t.saturation!=1 || t.temperature) {
        for (int y=0;y<*h;++y) {
            auto* p=input.scanLine(y);
            for (int x=0;x<*w;++x,p+=4) {
                const double lum=.2126*p[0]+.7152*p[1]+.0722*p[2];
                for (int ch=0;ch<3;++ch) {
                    auto value=lum+(p[ch]-lum)*t.saturation;
                    value=(value-127.5)*t.contrast+127.5+t.brightness*255+(1-ch)*t.temperature*64;
                    p[ch]=uint8_t(std::clamp(value,0.,255.));
                }
            }
        }
    }
    gradeImage(input,t,layer->cube);
    output.fill(layer->adjustment ? QColor(Qt::black) :
        t.background.empty()?QColor(Qt::transparent):QColor(QString::fromStdString(t.background)));
    QPainter p(&output);
    if (!p.isActive()) return 1;
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    const double fade=std::min(t.fadeIn?std::clamp(at/t.fadeIn,0.,1.):1.,
        t.fadeOut?std::clamp((layer->length-1-at)/t.fadeOut,0.,1.):1.);
    double opacity=k.opacity*fade;
    if (!t.blendPreview.empty()) {
        const auto u=std::clamp(double(at)/std::max(1.,layer->length-1.),0.,1.);
        if (t.blendPreview=="wipe") p.setClipRect(0,0,qRound(u*(*w)),*h);
        else if (t.blendPreview=="black" || t.blendPreview=="white") {
            const auto color=t.blendPreview=="black"?Qt::black:Qt::white;
            p.setOpacity(std::min(1.,2*u));
            p.fillRect(output.rect(),color);
            opacity*=std::max(0.,2*u-1.);
        } else opacity*=u;
    }
    p.setOpacity(opacity);
    QRectF rect(t.cropLeft*(*w),t.cropTop*(*h),(1-t.cropLeft-t.cropRight)*(*w),(1-t.cropTop-t.cropBottom)*(*h));
    if (rect.isEmpty()) return 1;
    const auto scale=k.scale*(t.fill?std::max(*w/rect.width(),*h/rect.height()):1.);
    const auto anchor=QPointF(*w*t.anchorX,*h*t.anchorY);
    p.translate(anchor+QPointF(k.x*(*w)/layer->width,k.y*(*h)/layer->height));
    p.rotate(k.rotationDeg);
    p.scale(t.mirror?-scale:scale,t.flip?-scale:scale);
    p.translate(-anchor);
    p.drawImage(rect,input,rect);
    p.end();
    return 0;
}

bool attachVisual(mlt_producer producer,VisualLayer layer,mlt_field field=nullptr) {
    if (!validEffects(layer.t.effects) || !layer.cube.parse(layer.t.effects)) return false;
    auto* filter=mlt_filter_new();
    if (!filter) return false;
    layer.adjustment=field!=nullptr;
    mlt_properties_set_data(MLT_FILTER_PROPERTIES(filter),"visual",new VisualLayer(std::move(layer)),0,
        [](void* ptr){delete static_cast<VisualLayer*>(ptr);},nullptr);
    filter->process=[](mlt_filter f,mlt_frame frame) {
        auto* active=static_cast<VisualLayer*>(mlt_properties_get_data(MLT_FILTER_PROPERTIES(f),"visual",nullptr));
        if (active->adjustment) {
            const auto pos=mlt_frame_get_position(frame);
            if (pos<active->start || pos>=active->start+active->length) return frame;
        } else mlt_properties_set(MLT_FRAME_PROPERTIES(frame),"manduo.blend",active->t.effects.blend.c_str());
        mlt_frame_push_service(frame,f);
        mlt_frame_push_get_image(frame,paintVisual);
        return frame;
    };
    auto result=field?mlt_field_plant_filter(field,filter,0):mlt_producer_attach(producer,filter);
    mlt_filter_close(filter);
    return result==0;
}

// Force straight RGBA through the layer stack only when a project explicitly
// requests a new compositing operation. The existing stock pipeline stays intact.
int blendFrame(mlt_frame base,uint8_t** data,mlt_image_format* format,int* w,int* h,int) {
    auto top=mlt_frame_pop_frame(base);
    *format=mlt_image_rgba;
    if (!top || mlt_frame_get_image(base,data,format,w,h,1) || !*data || *format!=mlt_image_rgba) return 1;
    uint8_t* pixels=nullptr;
    int width=*w,height=*h;
    auto rgba=mlt_image_rgba;
    if (mlt_frame_get_image(top,&pixels,&rgba,&width,&height,0) || !pixels || rgba!=mlt_image_rgba) return 1;
    QImage under(*data,*w,*h,*w*4,QImage::Format_RGBA8888);
    QImage source(pixels,width,height,width*4,QImage::Format_RGBA8888);
    const auto mode=mlt_properties_get(MLT_FRAME_PROPERTIES(top),"manduo.blend");
    if (source.size()!=under.size()) {
        QImage fit(under.size(),source.format());
        fit.fill(Qt::transparent);
        QPainter painter(&fit);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        auto size=source.size().scaled(fit.size(),Qt::KeepAspectRatio);
        QRect target(QPoint{},size);target.moveCenter(fit.rect().center());
        painter.drawImage(target,source);
        painter.end();
        source=fit;
    }
    compositeImage(under,source,mode?mode:"normal");
    return 0;
}
mlt_transition rgbTransition(mlt_profile profile) {
    auto tr=mlt_transition_new();
    if (!tr) return nullptr;
    mlt_service_set_profile(MLT_TRANSITION_SERVICE(tr),profile);
    mlt_properties_set_int(MLT_TRANSITION_PROPERTIES(tr),"_transition_type",1);
    tr->process=[](mlt_transition,mlt_frame a,mlt_frame b) {
        mlt_frame_push_frame(a,b);
        mlt_frame_push_get_image(a,blendFrame);
        return a;
    };
    return tr;
}

// Keep authored line breaks and title placement intact. For a short
// Chinese subtitle spanning two lines, prefer pauses to isolated glyphs.
// Layout is visual only; SRT/VTT and the editable cue retain the source text.
static QString wrapSubtitle(const QString& text,const QFont& font,double width) {
    if (text.size()<4 || text.size()>100 || text.contains('\n') || text.contains('\r')) return text;
    const auto han=[](QChar c){return c.script()==QChar::Script_Han;};
    if (std::none_of(text.begin(),text.end(),han)) return text;
    QFontMetricsF metrics(font);
    const auto full=metrics.horizontalAdvance(text);
    if (full<=width || full>2*width) return text;
    const QString pauses=QStringLiteral("，。！？；：、…,.!?;:");
    int split=-1;
    double best=3*width;
    for (int i=2;i<=text.size()-2;++i) {
        bool pause=pauses.contains(text[i-1]);
        if (!han(text[i]) || (!pause && !han(text[i-1]))) continue;
        const auto a=metrics.horizontalAdvance(text.left(i));
        const auto b=metrics.horizontalAdvance(text.mid(i));
        if (a>width || b>width) continue;
        const auto cost=std::abs(a-b)+(pause?0.:width*.65);
        if (cost<best) {best=cost;split=i;}
    }
    return split<0?text:text.left(split)+'\n'+text.mid(split);
}

struct LaidOutCaption {
    const Cue* cue{nullptr};
    QFont font;
    QString text;
    int flags{0};
    QRectF box;
    QRectF textRect;
    double anchorX{0};
    double anchorY{0};
    double unit{1.0};
};

static QString resolveDefaultCaptionFont() {
    static const QString kDefaultCaptionFont = []() -> QString {
        const QStringList preferred = {"Microsoft YaHei", "Microsoft YaHei UI", "PingFang SC", "Noto Sans CJK SC", "SimHei", "SimSun"};
        const QStringList avail = QFontDatabase::families();
        for (const auto& name : preferred) {
            if (avail.contains(name, Qt::CaseInsensitive)) return name;
        }
#ifdef _WIN32
        const char* winFonts[] = {"C:/Windows/Fonts/msyh.ttc", "C:/Windows/Fonts/msyhbd.ttc", "C:/Windows/Fonts/simhei.ttf", "C:/Windows/Fonts/simsun.ttc"};
        for (const char* fp : winFonts) {
            const int fid = QFontDatabase::addApplicationFont(QString::fromUtf8(fp));
            if (fid >= 0) {
                const auto fams = QFontDatabase::applicationFontFamilies(fid);
                if (!fams.isEmpty()) return fams.first();
            }
        }
#endif
        return {};
    }();
    return kDefaultCaptionFont;
}

static std::vector<LaidOutCaption> layoutCaptionItems(int width, int height, const std::vector<Cue>& cues, int64_t pos) {
    std::vector<LaidOutCaption> result;
    if (width <= 0 || height <= 0) return result;
    const double unit = std::min(height / 1080., width / 608.);
    std::vector<const Cue*> layers;
    for (const auto& c : cues)
        if (c.visible && pos >= c.begin && pos < c.end) layers.push_back(&c);
    std::stable_sort(layers.begin(), layers.end(), [](const Cue* a, const Cue* b) { return a->layer < b->layer; });
    const QString defaultFont = resolveDefaultCaptionFont();
    for (const auto* item : layers) {
        const auto& c = *item;
        QFont font;
        if (!c.font.empty()) font.setFamily(QString::fromStdString(c.font));
        else if (!defaultFont.isEmpty()) font.setFamily(defaultFont);
        font.setPixelSize(std::max(1, qRound(std::clamp(c.size, 8, 360) * unit)));
        font.setLetterSpacing(QFont::AbsoluteSpacing, std::clamp(c.spacing, 0, 60) * unit);
        font.setBold(c.title || c.role == "title" || c.role == "name");
        auto text = QString::fromStdString(c.text);
        const int flags = (c.align == "left" ? Qt::AlignLeft : c.align == "right" ? Qt::AlignRight : Qt::AlignHCenter)
                          | Qt::AlignTop | Qt::TextWrapAnywhere;
        const double x = width * c.x / 100.;
        const double maxWidth = std::max(1., std::min(width * .88,
            c.align == "left" ? width - x : c.align == "right" ? x : 2. * std::min(x, width - x)));
        if (!c.title && (c.role.empty() || c.role == "subtitle")) text = wrapSubtitle(text, font, maxWidth);
        const double left = c.align == "left" ? x : c.align == "right" ? x - maxWidth : x - maxWidth * .5;
        QFontMetricsF fm(font);
        QRectF bounds = fm.boundingRect(QRectF(left, 0, maxWidth, height), flags, text);
        bounds.moveTop(height * c.y / 100. - bounds.height() * .5);
        if (bounds.bottom() > height * .96) bounds.moveBottom(height * .96);
        if (bounds.top() < height * .04) bounds.moveTop(height * .04);
        QRectF drawRect = bounds;
        drawRect.setLeft(left);
        drawRect.setRight(left + maxWidth);
        QRectF hitBox = bounds.adjusted(-10 * unit, -4 * unit, 10 * unit, 4 * unit);
        result.push_back({item, font, text, flags, hitBox, drawRect, x, height * c.y / 100., unit});
    }
    return result;
}

static std::vector<CaptionBox> layoutCaptionsImpl(int width, int height, const std::vector<Cue>& cues, int64_t pos) {
    std::vector<CaptionBox> out;
    for (const auto& it : layoutCaptionItems(width, height, cues, pos)) {
        CaptionBox box;
        box.id = it.cue->id;
        box.layer = it.cue->layer;
        box.role = it.cue->role;
        box.x = it.box.x();
        box.y = it.box.y();
        box.w = it.box.width();
        box.h = it.box.height();
        box.anchorX = it.anchorX;
        box.anchorY = it.anchorY;
        box.size = it.cue->size;
        out.push_back(std::move(box));
    }
    return out;
}

static int drawCaptions(QImage& image,const std::vector<Cue>& cues,int64_t pos) {
    const auto items = layoutCaptionItems(image.width(), image.height(), cues, pos);
    if (items.empty()) return 0;
    QPainter painter(&image);
    if (!painter.isActive()) return 1;
    painter.setRenderHint(QPainter::TextAntialiasing);
    for (const auto& it : items) {
        const auto& c = *it.cue;
        painter.setFont(it.font);
        if (c.background) {
            const QColor bg(QString::fromStdString(c.backgroundColor));
            if (c.backgroundRadius > 0) {
                painter.save();
                painter.setRenderHint(QPainter::Antialiasing, true);
                painter.setPen(Qt::NoPen);
                painter.setBrush(bg);
                const double rad = std::min({std::clamp(c.backgroundRadius, 0, 60) * it.unit,
                                             it.box.width() * 0.5, it.box.height() * 0.5});
                painter.drawRoundedRect(it.box, rad, rad);
                painter.restore();
            } else {
                painter.fillRect(it.box, bg);
            }
        }
        painter.setPen(QColor(QString::fromStdString(c.outlineColor)));
        if (c.outline > 0) {
            double r = std::clamp(c.outline, 0, 20) * it.unit;
            for (auto dx : {-r, 0., r}) for (auto dy : {-r, 0., r})
                if (dx || dy) painter.drawText(it.textRect.translated(dx, dy), it.flags, it.text);
        }
        painter.setPen(QColor(QString::fromStdString(c.color)));
        painter.drawText(it.textRect, it.flags, it.text);
    }
    return 0;
}

int paintCaptions(mlt_frame frame,uint8_t** data,mlt_image_format* format,int* w,int* h,int) {
    auto* filter=static_cast<mlt_filter>(mlt_frame_pop_service(frame));
    auto* list=static_cast<const std::vector<Cue>*>(mlt_properties_get_data(MLT_FILTER_PROPERTIES(filter),"cues",nullptr));
    const auto pos=mlt_properties_get_int64(MLT_FRAME_PROPERTIES(frame),"md.caption_position");
    *format=mlt_image_rgba;
    if (mlt_frame_get_image(frame,data,format,w,h,1) || !*data || *format!=mlt_image_rgba) return 1;
    QImage image(*data,*w,*h,*w*4,QImage::Format_RGBA8888);
    return drawCaptions(image,*list,pos);
}

bool attachCaptions(mlt_producer producer,const std::vector<Cue>& cues) {
    if (!qobject_cast<QGuiApplication*>(QCoreApplication::instance())) return false;
    auto* filter=mlt_filter_new();
    if (!filter) return false;
    mlt_properties_set_data(MLT_FILTER_PROPERTIES(filter),"cues",new std::vector<Cue>(cues),0,
        [](void* p){delete static_cast<std::vector<Cue>*>(p);},nullptr);
    filter->process=[](mlt_filter f,mlt_frame frame) {
        const auto pos=mlt_frame_get_position(frame);
        auto* list=static_cast<const std::vector<Cue>*>(mlt_properties_get_data(MLT_FILTER_PROPERTIES(f),"cues",nullptr));
        if (std::any_of(list->begin(),list->end(),[pos](const Cue& c){return c.visible && pos>=c.begin && pos<c.end;})) {
            mlt_properties_set_int64(MLT_FRAME_PROPERTIES(frame),"md.caption_position",pos);
            mlt_frame_push_service(frame,f);
            mlt_frame_push_get_image(frame,paintCaptions);
        }
        return frame;
    };
    const int result=mlt_producer_attach(producer,filter);
    mlt_filter_close(filter);
    return result==0;
}

// The packaged MLT modules have no qimage producer. Decode once, then hand
// each frame an independent buffer because downstream filters modify pixels.
QImage loadStill(const std::filesystem::path& path) {
    QImageReader reader(QString::fromStdString(manduo::pathToUtf8(path)));
    reader.setAutoTransform(true);
    if (reader.supportsAnimation() && reader.imageCount()!=1) return {};
    return reader.read();
}

QImage fitImage(const QImage& image,const QSize& size) {
    if (image.isNull()) return {};
    QImage frame(size,QImage::Format_RGBA8888);
    if (frame.isNull()) return {};
    frame.fill(Qt::transparent);
    QPainter painter(&frame);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    QRect rect(QPoint(),image.size().scaled(frame.size(),Qt::KeepAspectRatio));
    rect.moveCenter(frame.rect().center());
    painter.drawImage(rect,image);
    painter.end();
    return frame;
}

struct PictureSource {
    QImage still;
    QSize size;
    Rational tick;
    std::optional<ProgramProxy> proxy;
};

mlt_producer pictureProducer(mlt_profile profile,const std::filesystem::path& path,
                             const std::optional<ProgramProxy>& proxy) {
    auto source=std::make_unique<PictureSource>();
    source->size={profile->width,profile->height};
    source->tick={profile->frame_rate_den,profile->frame_rate_num};
    source->proxy=proxy;
    if (!proxy) {
        source->still=fitImage(loadStill(path),source->size);
        if (source->still.isNull()) return nullptr;
    }
    auto* producer=mlt_producer_new(profile);
    if (!producer) return nullptr;
    mlt_properties_set_data(MLT_PRODUCER_PROPERTIES(producer),"md_frame",source.release(),0,
        [](void* ptr){delete static_cast<PictureSource*>(ptr);},nullptr);
    producer->get_frame=[](mlt_producer self,mlt_frame_ptr out,int)->int {
        const auto* state=static_cast<const PictureSource*>(mlt_properties_get_data(MLT_PRODUCER_PROPERTIES(self),"md_frame",nullptr));
        const QImage* img=&state->still;
        QImage decoded;
        if (const auto& proxy=state->proxy) {
            const auto position=mlt_producer_frame(self);
            const auto slot=std::clamp<int64_t>(ticksToProjectFrame(position,state->tick,proxy->rate),0,proxy->count-1);
            decoded=fitImage(proxyFrame(QString::fromStdString(pathToUtf8(proxy->file)),int(slot),proxy->count),state->size);
            if (decoded.isNull()) return 1;
            if (qEnvironmentVariableIsSet("MANDUO_TRACE_PROXY"))
                std::fprintf(stderr,"[program-proxy] %.12s frame=%lld slot=%lld\n",proxy->sourceHash.c_str(),
                             static_cast<long long>(position),static_cast<long long>(slot));
            img=&decoded;
        }
        auto f=mlt_frame_init(MLT_PRODUCER_SERVICE(self));
        if (!f) return 1;
        const int bytes=static_cast<int>(img->sizeInBytes());
        auto* pixels=static_cast<uint8_t*>(mlt_pool_alloc(bytes));
        if (!pixels) {mlt_frame_close(f);return 1;}
        std::memcpy(pixels,img->constBits(),bytes);
        auto props=MLT_FRAME_PROPERTIES(f);
        mlt_properties_set_int(props,"width",img->width());
        mlt_properties_set_int(props,"height",img->height());
        mlt_properties_set_int(props,"format",mlt_image_rgba);
        mlt_properties_set_int(props,"progressive",1);
        mlt_properties_set_int(props,"test_audio",1);
        mlt_frame_set_image(f,pixels,bytes,mlt_pool_release);
        mlt_frame_set_position(f,mlt_producer_position(self));
        *out=f;
        mlt_producer_prepare_next(self);
        return 0;
    };
    auto* filter=mlt_factory_filter(profile,"imageconvert",nullptr);
    if (filter) {mlt_producer_attach(producer,filter);mlt_filter_close(filter);}
    return producer;
}
#endif


// The program and source have independent clocks. The MLT avformat producer
// rounds presentation timestamps to its nominal fps and returns the first
// position >= the request. Use distinct slots for adjacent source timestamps
// and select the covering interval *before* asking MLT for its image.
struct ProgramSource {
    SourceClock clock;
    std::string resource, hwAccel;
    int slotRate{};
    bool irregular{};

    ProgramSource(const std::filesystem::path& path, const std::string& accel)
        : clock(analysisClock(path)), resource(pathToUtf8(path.lexically_normal())), hwAccel(accel) {
        if (!clock.hasExactPresentationTimes || clock.frameCount() < 2) return;
        const auto& pts = clock.ptsTable;
        int64_t shortest = pts[1] - pts[0];
        for (size_t i = 2; i + 1 < pts.size(); ++i) {
            if (pts[i] - pts[i - 1] != shortest) irregular = true;
            shortest = std::min(shortest, pts[i] - pts[i - 1]);
        }
        if (shortest <= 0) return;
        const double rate = std::ceil(2.0 / (shortest * clock.timeBase.toDouble()));
        if (rate > std::numeric_limits<int>::max() ||
            pts[pts.size()-2] * clock.timeBase.toDouble() * rate >= std::numeric_limits<mlt_position>::max() - 1)
            return;
        slotRate = static_cast<int>(rate);
    }

    mlt_position slot(int64_t pts) const {
        // Match avformat's slot rounding only after exact frame selection.
        return static_cast<mlt_position>(clock.timeBase.toDouble() * pts * slotRate + 0.5);
    }

    mlt_producer openVideo(mlt_profile profile) const {
        // MLT's seek path clamps negative timestamps to zero and replaces a
        // negative first DTS with zero. A sequential file reader keeps the
        // actual first timestamp. Reopen on reverse seeks, never edit the file.
        const auto input = clock.streamStartPts < 0 ? resource + "\\?seekable=0" : resource;
        auto video = mlt_factory_producer(profile, "loader-nogl", input.c_str());
        if (!video) return nullptr;
        auto props = MLT_PRODUCER_PROPERTIES(video);
        mlt_properties_set_int(props, "audio_index", -1);
        if (!hwAccel.empty()) mlt_properties_set(props, "hwaccel", hwAccel.c_str());
        const auto last = slot(clock.ptsTable[clock.ptsTable.size() - 2]);
        mlt_properties_set_position(props, "length", last + 1);
        mlt_producer_set_in_and_out(video, 0, last);
        return video;
    }
};

struct ProgramSampling {
    std::shared_ptr<const ProgramSource> source;
    Rational origin, tick;
    int64_t start{};

    mlt_position at(int64_t position) const {
        const auto elapsed = Rational{(position - start) * tick.num, tick.den};
        const auto frame = source->clock.frameAtSeconds(addRationals(origin, elapsed));
        return source->slot(frame.inPts);
    }
};

struct SpeedWarpState {
    mlt_producer videoInner{nullptr};
    mlt_producer audioInner{nullptr};
    mlt_profile videoProfile{nullptr};
    SpeedMap map;
    std::optional<ProgramSampling> sampling;
    int64_t duration{1};
    bool hasVideo{true};
    bool hasAudio{false};
    bool preservePitch{true};
    double fps{25.0};
    double videoFps{25.0};
    mlt_position videoMaxFrame{-1};
    int width{1920};
    int height{1080};
    double sar{1.0};
    std::mutex mu;
    mlt_position cachedVideoFrame{-1};
    std::vector<uint8_t> cachedRgba;
    int cachedW{0};
    int cachedH{0};
    int cachedReqW{0};
    int cachedReqH{0};
    struct AudioChunk {
        mlt_position srcFrame{-1};
        int rate{48000};
        int channels{2};
        int samples{0};
        std::vector<float> pcm;
    };
    std::vector<std::shared_ptr<AudioChunk>> audioCache;
    // WSOLA pitch-preserving overlap-add state (D1)
    int wsolaRate{0};
    int wsolaCh{0};
    int64_t wsolaNextPos{-1};
    int64_t wsolaRingStart{0};
    int64_t wsolaNextGrainOut{0};
    bool wsolaHasPrev{false};
    double wsolaPrevAnalysis{0.0};
    std::vector<float> wsolaRing;
    std::vector<float> wsolaHann;
    void resetWsola(int64_t startSample, int ch, int rate) {
        constexpr int kWin = 2048;
        wsolaRate = rate;
        wsolaCh = ch;
        wsolaRingStart = startSample;
        wsolaNextGrainOut = startSample;
        wsolaHasPrev = false;
        wsolaPrevAnalysis = 0.0;
        wsolaRing.clear();
        if (wsolaHann.size() != kWin) {
            wsolaHann.resize(kWin);
            for (int k = 0; k < kWin; ++k) {
                wsolaHann[k] = 0.5f * (1.0f - std::cos(2.0f * 3.14159265358979323846f * float(k) / float(kWin)));
            }
        }
    }
    ~SpeedWarpState() {
        if (videoInner && videoInner != audioInner) mlt_producer_close(videoInner);
        if (audioInner) mlt_producer_close(audioInner);
        if (videoProfile) mlt_profile_close(videoProfile);
    }
};

int speedWarpGetImage(mlt_frame frame, uint8_t** image, mlt_image_format* format, int* width, int* height, int) {
    auto* st = static_cast<SpeedWarpState*>(mlt_properties_get_data(MLT_FRAME_PROPERTIES(frame), "md_warp_st", nullptr));
    if (!st) return 1;
    const int64_t pos = mlt_properties_get_int64(MLT_FRAME_PROPERTIES(frame), "md_warp_pos");
    mlt_position srcFrame;
    if (st->sampling) {
        srcFrame = st->sampling->at(pos);
    } else {
        const double u = st->map.sourceAtTimeline(static_cast<double>(pos));
        const double uVideo = (st->fps > 0.0 && st->videoFps > 0.0) ? (u * (st->videoFps / st->fps)) : u;
        int64_t rawFrame = std::max<int64_t>(0, static_cast<int64_t>(std::llround(uVideo)));
        if (st->videoMaxFrame >= 0 && rawFrame > st->videoMaxFrame) rawFrame = st->videoMaxFrame;
        srcFrame = static_cast<mlt_position>(rawFrame);
    }
    const int reqW = (*width > 0) ? *width : st->width;
    const int reqH = (*height > 0) ? *height : st->height;

    std::lock_guard<std::mutex> lock(st->mu);
    if (!st->videoInner) return 1;
    if (srcFrame != st->cachedVideoFrame || st->cachedRgba.empty() || st->cachedReqW != reqW || st->cachedReqH != reqH) {
        if (st->sampling && st->sampling->source->clock.streamStartPts < 0 && srcFrame < st->cachedVideoFrame) {
            auto reader = st->sampling->source->openVideo(st->videoProfile);
            if (!reader) return 1;
            mlt_producer_close(st->videoInner);
            st->videoInner = reader;
            st->cachedVideoFrame = -1;
        }
        mlt_producer_seek(st->videoInner, srcFrame);
        mlt_frame innerFrame = nullptr;
        if (mlt_service_get_frame(MLT_PRODUCER_SERVICE(st->videoInner), &innerFrame, 0) == 0 && innerFrame) {
            if (st->sampling) {
                // Codec initialization in get_frame publishes nominal fps.
                // The deferred get_image must use the same grid as the seek.
                auto props = MLT_PRODUCER_PROPERTIES(st->videoInner);
                mlt_properties_set_int(props, "meta.media.frame_rate_num", st->sampling->source->slotRate);
                mlt_properties_set_int(props, "meta.media.frame_rate_den", 1);
            }
            mlt_image_format fmt = mlt_image_rgba;
            int iw = reqW;
            int ih = reqH;
            uint8_t* idata = nullptr;
            if (mlt_frame_get_image(innerFrame, &idata, &fmt, &iw, &ih, 0) == 0 && idata && fmt == mlt_image_rgba && iw > 0 && ih > 0) {
                const size_t bytes = static_cast<size_t>(iw) * static_cast<size_t>(ih) * 4;
                st->cachedRgba.assign(idata, idata + bytes);
                st->cachedW = iw;
                st->cachedH = ih;
                st->cachedReqW = reqW;
                st->cachedReqH = reqH;
                st->cachedVideoFrame = srcFrame;
            }
            mlt_frame_close(innerFrame);
        }
    }
    if (st->cachedRgba.empty() || st->cachedW <= 0 || st->cachedH <= 0 ||
        (st->sampling && st->cachedVideoFrame != srcFrame)) return 1;
    const int bytes = static_cast<int>(st->cachedRgba.size());
    auto* pixels = static_cast<uint8_t*>(mlt_pool_alloc(bytes));
    if (!pixels) return 1;
    std::memcpy(pixels, st->cachedRgba.data(), bytes);
    *image = pixels;
    *format = mlt_image_rgba;
    *width = st->cachedW;
    *height = st->cachedH;
    mlt_frame_set_image(frame, pixels, bytes, mlt_pool_release);
    return 0;
}

int speedWarpGetAudio(mlt_frame frame, void** buffer, mlt_audio_format* fmt, int* rate, int* channels, int* samples) {
    auto* st = static_cast<SpeedWarpState*>(mlt_properties_get_data(MLT_FRAME_PROPERTIES(frame), "md_warp_st", nullptr));
    if (!st || !st->audioInner) return 1;
    const int64_t pos = mlt_properties_get_int64(MLT_FRAME_PROPERTIES(frame), "md_warp_pos");
    const int outRate = (*rate > 0) ? *rate : 48000;
    const int outCh = (*channels > 0) ? *channels : 2;
    const int outSamples = (*samples > 0) ? *samples : std::max(1, static_cast<int>(std::llround(static_cast<double>(outRate) / st->fps)));
    const int outBytes = outSamples * outCh * static_cast<int>(sizeof(float));
    auto* outBuf = static_cast<float*>(mlt_pool_alloc(outBytes));
    if (!outBuf) return 1;
    std::memset(outBuf, 0, outBytes);

    if (st->hasAudio && outSamples > 0) {
        std::lock_guard<std::mutex> lock(st->mu);
        auto getChunk = [&](mlt_position sf) -> std::shared_ptr<SpeedWarpState::AudioChunk> {
            for (const auto& c : st->audioCache) {
                if (c->srcFrame == sf && c->rate == outRate) return c;
            }
            mlt_producer_seek(st->audioInner, sf);
            mlt_frame innerFrame = nullptr;
            auto chunk = std::make_shared<SpeedWarpState::AudioChunk>();
            chunk->srcFrame = sf;
            chunk->rate = outRate;
            chunk->channels = outCh;
            if (mlt_service_get_frame(MLT_PRODUCER_SERVICE(st->audioInner), &innerFrame, 0) == 0 && innerFrame) {
                void* abuf = nullptr;
                mlt_audio_format afmt = mlt_audio_f32le;
                int arate = outRate;
                int ach = outCh;
                int asamp = std::max(1, static_cast<int>(std::llround(static_cast<double>(outRate) / st->fps)));
                if (mlt_frame_get_audio(innerFrame, &abuf, &afmt, &arate, &ach, &asamp) == 0 && abuf && asamp > 0 && ach > 0) {
                    chunk->rate = arate;
                    chunk->channels = ach;
                    chunk->samples = asamp;
                    chunk->pcm.resize(static_cast<size_t>(asamp) * static_cast<size_t>(ach));
                    if (afmt == mlt_audio_f32le) {
                        std::memcpy(chunk->pcm.data(), abuf, chunk->pcm.size() * sizeof(float));
                    } else if (afmt == mlt_audio_float) {
                        const auto* planar = static_cast<const float*>(abuf);
                        for (int s = 0; s < asamp; ++s)
                            for (int c = 0; c < ach; ++c)
                                chunk->pcm[static_cast<size_t>(s) * ach + c] = planar[c * asamp + s];
                    } else if (afmt == mlt_audio_s16) {
                        const auto* s16 = static_cast<const int16_t*>(abuf);
                        for (size_t k = 0; k < chunk->pcm.size(); ++k)
                            chunk->pcm[k] = static_cast<float>(s16[k]) / 32768.0f;
                    }
                }
                mlt_frame_close(innerFrame);
            }
            if (st->audioCache.size() >= 48) st->audioCache.erase(st->audioCache.begin());
            st->audioCache.push_back(chunk);
            return chunk;
        };

        const double samplesPerFrame = static_cast<double>(outRate) / std::max(1.0, st->fps);
        auto readSrcAtFrame = [&](double uFrame, float* dstCh) {
            const double u = std::max(0.0, uFrame);
            const auto sf = static_cast<mlt_position>(std::floor(u));
            const double frac = u - std::floor(u);
            auto ch0 = getChunk(sf);
            if (!ch0 || ch0->samples <= 0 || ch0->channels <= 0) {
                for (int c = 0; c < outCh; ++c) dstCh[c] = 0.0f;
                return;
            }
            const double posIn = frac * static_cast<double>(ch0->samples);
            const int idx0 = std::clamp(static_cast<int>(std::floor(posIn)), 0, ch0->samples - 1);
            const double alpha = posIn - static_cast<double>(idx0);
            auto ch1 = ch0;
            int idx1 = idx0 + 1;
            if (idx1 >= ch0->samples) {
                ch1 = getChunk(sf + 1);
                idx1 = 0;
            }
            for (int c = 0; c < outCh; ++c) {
                const int sc0 = std::min(c, ch0->channels - 1);
                const float v0 = ch0->pcm[static_cast<size_t>(idx0) * ch0->channels + sc0];
                float v1 = v0;
                if (ch1 && ch1->samples > 0 && ch1->channels > 0) {
                    const int sc1 = std::min(c, ch1->channels - 1);
                    v1 = ch1->pcm[static_cast<size_t>(idx1) * ch1->channels + sc1];
                }
                dstCh[c] = static_cast<float>(v0 + (v1 - v0) * alpha);
            }
        };
        auto readSrcMonoAtSample = [&](double srcSample) -> float {
            float tmp[8] = {};
            readSrcAtFrame(srcSample / samplesPerFrame, tmp);
            float sum = 0.0f;
            const int nch = std::min(outCh, 8);
            for (int c = 0; c < nch; ++c) sum += tmp[c];
            return nch > 0 ? sum / static_cast<float>(nch) : 0.0f;
        };

        if (!st->preservePitch) {
            float tmpCh[8] = {};
            for (int i = 0; i < outSamples; ++i) {
                const double t = static_cast<double>(pos) + static_cast<double>(i) / static_cast<double>(outSamples);
                if (st->map.isHoldAtTimeline(t)) continue;
                const double u = std::max(0.0, st->map.sourceAtTimeline(t));
                readSrcAtFrame(u, tmpCh);
                for (int c = 0; c < outCh; ++c) {
                    outBuf[static_cast<size_t>(i) * outCh + c] = tmpCh[std::min(c, 7)];
                }
            }
        } else {
            // Pure C++ WSOLA overlap-add pitch-preserving time-stretcher (D1)
            constexpr int kWin = 2048;
            constexpr int kHop = kWin / 2;
            constexpr int kSearch = 480;
            constexpr int kCorrLen = 512;
            const int64_t frameStartSample = static_cast<int64_t>(std::llround(static_cast<double>(pos) * samplesPerFrame));
            const int64_t frameEndSample = frameStartSample + outSamples;
            if (st->wsolaNextPos != pos || st->wsolaRate != outRate || st->wsolaCh != outCh ||
                frameStartSample < st->wsolaRingStart) {
                st->resetWsola(frameStartSample, outCh, outRate);
            }
            st->wsolaNextPos = pos + 1;

            std::vector<float> refMono(kCorrLen / 2);
            float tmpCh[8] = {};
            while (st->wsolaNextGrainOut < frameEndSample) {
                const int64_t gOut = st->wsolaNextGrainOut;
                const double tGrain = static_cast<double>(gOut) / samplesPerFrame;
                const double tMid = static_cast<double>(gOut + kHop) / samplesPerFrame;
                const int64_t neededEnd = gOut + kWin;
                const size_t neededSize = static_cast<size_t>(std::max<int64_t>(0, neededEnd - st->wsolaRingStart)) * static_cast<size_t>(outCh);
                if (st->wsolaRing.size() < neededSize) st->wsolaRing.resize(neededSize, 0.0f);

                if (st->map.isHoldAtTimeline(tGrain) && st->map.isHoldAtTimeline(tMid)) {
                    st->wsolaHasPrev = false;
                } else {
                    const double sTarget = st->map.sourceAtTimeline(tGrain) * samplesPerFrame;
                    const double spd = st->map.speedAtTimeline(tGrain);
                    double sAnalysis = sTarget;
                    if (st->wsolaHasPrev && std::abs(spd - 1.0) > 1e-4) {
                        const double sNat = st->wsolaPrevAnalysis + static_cast<double>(kHop);
                        double refEnergy = 1e-9;
                        for (int k = 0; k < kCorrLen / 2; ++k) {
                            const float rv = readSrcMonoAtSample(sNat + static_cast<double>(k * 2));
                            refMono[k] = rv;
                            refEnergy += static_cast<double>(rv) * static_cast<double>(rv);
                        }
                        int bestDelta = 0;
                        double bestScore = -1e30;
                        auto evalDelta = [&](int d) -> double {
                            const double cand = sTarget + static_cast<double>(d);
                            if (cand < 0.0) return -1e30;
                            double dot = 0.0, candE = 1e-9;
                            for (int k = 0; k < kCorrLen / 2; ++k) {
                                const float cv = readSrcMonoAtSample(cand + static_cast<double>(k * 2));
                                dot += static_cast<double>(refMono[k]) * static_cast<double>(cv);
                                candE += static_cast<double>(cv) * static_cast<double>(cv);
                            }
                            return dot / std::sqrt(refEnergy * candE);
                        };
                        for (int d = -kSearch; d <= kSearch; d += 4) {
                            const double sc = evalDelta(d);
                            if (sc > bestScore) { bestScore = sc; bestDelta = d; }
                        }
                        const int coarseBest = bestDelta;
                        for (int d = std::max(-kSearch, coarseBest - 3); d <= std::min(kSearch, coarseBest + 3); ++d) {
                            const double sc = evalDelta(d);
                            if (sc > bestScore) { bestScore = sc; bestDelta = d; }
                        }
                        sAnalysis = std::max(0.0, sTarget + static_cast<double>(bestDelta));
                    }
                    const size_t baseOff = static_cast<size_t>(gOut - st->wsolaRingStart);
                    const bool firstGrain = !st->wsolaHasPrev;
                    for (int k = 0; k < kWin; ++k) {
                        const double tSample = static_cast<double>(gOut + k) / samplesPerFrame;
                        if (st->map.isHoldAtTimeline(tSample)) continue;
                        const float w = (firstGrain && k < kHop) ? 1.0f : st->wsolaHann[k];
                        readSrcAtFrame((sAnalysis + static_cast<double>(k)) / samplesPerFrame, tmpCh);
                        const size_t dst = (baseOff + static_cast<size_t>(k)) * static_cast<size_t>(outCh);
                        for (int c = 0; c < outCh; ++c) {
                            st->wsolaRing[dst + static_cast<size_t>(c)] += tmpCh[std::min(c, 7)] * w;
                        }
                    }
                    st->wsolaPrevAnalysis = sAnalysis;
                    st->wsolaHasPrev = true;
                }
                st->wsolaNextGrainOut += kHop;
            }

            const size_t readOff = static_cast<size_t>(frameStartSample - st->wsolaRingStart);
            for (int i = 0; i < outSamples; ++i) {
                const double t = static_cast<double>(pos) + static_cast<double>(i) / static_cast<double>(outSamples);
                if (st->map.isHoldAtTimeline(t)) continue;
                const size_t src = (readOff + static_cast<size_t>(i)) * static_cast<size_t>(outCh);
                if (src + static_cast<size_t>(outCh) <= st->wsolaRing.size()) {
                    for (int c = 0; c < outCh; ++c) {
                        outBuf[static_cast<size_t>(i) * outCh + c] = std::clamp(st->wsolaRing[src + static_cast<size_t>(c)], -1.0f, 1.0f);
                    }
                }
            }
            const size_t consumeSamples = readOff + static_cast<size_t>(outSamples);
            const size_t consumeFloats = consumeSamples * static_cast<size_t>(outCh);
            if (consumeFloats >= st->wsolaRing.size()) {
                st->wsolaRing.clear();
            } else if (consumeFloats > 0) {
                st->wsolaRing.erase(st->wsolaRing.begin(), st->wsolaRing.begin() + static_cast<ptrdiff_t>(consumeFloats));
            }
            st->wsolaRingStart = frameEndSample;
        }
    }

    *buffer = outBuf;
    *fmt = mlt_audio_f32le;
    *rate = outRate;
    *channels = outCh;
    *samples = outSamples;
    return mlt_frame_set_audio(frame, outBuf, mlt_audio_f32le, outBytes, mlt_pool_release);
}

mlt_producer speedWarpProducer(mlt_profile profile, mlt_producer videoInner, mlt_producer audioInner,
                               mlt_profile videoProfile, double videoFps, const SpeedMap& map,
                               int64_t duration, bool hasVideo, bool hasAudio, double fps, bool preservePitch = true,
                               std::optional<ProgramSampling> sampling = std::nullopt) {
    auto* producer = mlt_producer_new(profile);
    if (!producer) {
        if (videoInner && videoInner != audioInner) mlt_producer_close(videoInner);
        if (audioInner) mlt_producer_close(audioInner);
        if (videoProfile) mlt_profile_close(videoProfile);
        return nullptr;
    }
    auto* st = new SpeedWarpState();
    st->videoInner = videoInner;
    st->audioInner = audioInner;
    st->videoProfile = videoProfile;
    st->map = map;
    st->sampling = std::move(sampling);
    st->duration = std::max<int64_t>(1, duration);
    st->hasVideo = hasVideo;
    st->hasAudio = hasAudio;
    st->preservePitch = preservePitch;
    st->fps = (fps > 0.0) ? fps : 25.0;
    st->videoFps = (videoFps > 0.0) ? videoFps : st->fps;
    if (videoInner) {
        const mlt_position len = mlt_producer_get_length(videoInner);
        if (len > 0) st->videoMaxFrame = len - 1;
    }
    st->width = profile->width;
    st->height = profile->height;
    st->sar = profile ? mlt_profile_sar(profile) : 1.0;
    auto* props = MLT_PRODUCER_PROPERTIES(producer);
    mlt_properties_set_data(props, "md_warp", st, 0,
                            [](void* ptr) { delete static_cast<SpeedWarpState*>(ptr); }, nullptr);
    mlt_properties_set_position(props, "length", static_cast<mlt_position>(st->duration));
    mlt_producer_set_in_and_out(producer, 0, static_cast<mlt_position>(st->duration - 1));
    producer->get_frame = [](mlt_producer self, mlt_frame_ptr out, int) -> int {
        mlt_producer parent = mlt_producer_cut_parent(self);
        auto* state = static_cast<SpeedWarpState*>(mlt_properties_get_data(MLT_PRODUCER_PROPERTIES(parent ? parent : self), "md_warp", nullptr));
        if (!state) return 1;
        const mlt_position pos = mlt_producer_position(self);
        mlt_frame f = nullptr;
        if (state->sampling && state->audioInner) {
            // Keep normal-speed audio on the original project-profile loader.
            mlt_producer_seek(state->audioInner, pos);
            if (mlt_service_get_frame(MLT_PRODUCER_SERVICE(state->audioInner), &f, 0) || !f) return 1;
            mlt_properties_set_int(MLT_FRAME_PROPERTIES(f), "test_image", 0);
        } else {
            f = mlt_frame_init(MLT_PRODUCER_SERVICE(self));
            if (!f) return 1;
        }
        auto* fprops = MLT_FRAME_PROPERTIES(f);
        mlt_properties_set_data(fprops, "md_warp_st", state, 0, nullptr, nullptr);
        mlt_properties_set_int64(fprops, "md_warp_pos", static_cast<int64_t>(pos));
        mlt_properties_set_int(fprops, "width", state->width);
        mlt_properties_set_int(fprops, "height", state->height);
        mlt_properties_set_int(fprops, "progressive", 1);
        mlt_properties_set_double(fprops, "aspect_ratio", state->sar);
        if (state->hasVideo) {
            mlt_frame_push_get_image(f, speedWarpGetImage);
        } else {
            mlt_properties_set_int(fprops, "test_image", 1);
        }
        if (state->hasAudio && !state->sampling) {
            mlt_frame_push_audio(f, reinterpret_cast<void*>(speedWarpGetAudio));
        } else if (!state->hasAudio) {
            mlt_properties_set_int(fprops, "test_audio", 1);
        }
        mlt_frame_set_position(f, pos);
        *out = f;
        mlt_producer_prepare_next(self);
        return 0;
    };
    if (hasVideo) {
        auto* filter = mlt_factory_filter(profile, "imageconvert", nullptr);
        if (filter) {
            mlt_producer_attach(producer, filter);
            mlt_filter_close(filter);
        }
    }
    if (hasAudio) {
        auto* afilter = mlt_factory_filter(profile, "audioconvert", nullptr);
        if (afilter) {
            mlt_producer_attach(producer, afilter);
            mlt_filter_close(afilter);
        }
    }
    return producer;
}

double percentile(std::vector<double> values, double p) {
    if (values.empty()) return 0;
    std::sort(values.begin(), values.end());
    const double idx = p / 100.0 * static_cast<double>(values.size() - 1);
    const auto lo = static_cast<size_t>(std::floor(idx));
    const auto hi = static_cast<size_t>(std::ceil(idx));
    if (lo == hi) return values[lo];
    const double w = idx - static_cast<double>(lo);
    return values[lo] * (1.0 - w) + values[hi] * w;
}

void setEnvVar(const char* key, const std::string& value) {
#ifdef _WIN32
    _putenv_s(key, value.c_str());
#else
    setenv(key, value.c_str(), 1);
#endif
}

std::mutex g_hwLogMu;
std::string g_hwLog;
bool g_hwSuccess = false;
bool g_hwFailed = false;
std::string g_hwPixFmt;

void resetHwLog() {
    std::lock_guard lock(g_hwLogMu);
    g_hwLog.clear();
    g_hwSuccess = false;
    g_hwFailed = false;
    g_hwPixFmt.clear();
}

void hwLogCallback(void* /*service*/, int level, const char* format, va_list args) {
    char buf[2048];
    va_list copy;
    va_copy(copy, args);
    vsnprintf(buf, sizeof(buf), format, copy);
    va_end(copy);
    if (level <= MLT_LOG_FATAL) fputs(buf, stderr);
    std::lock_guard lock(g_hwLogMu);
    g_hwLog.append(buf);
    if (g_hwLog.size() > 16384) g_hwLog.erase(0, g_hwLog.size() - 16384);
    const std::string s(buf);
    auto grabPix = [&](const char* key) {
        auto pos = s.find(key);
        if (pos == std::string::npos) return;
        pos += std::strlen(key);
        while (pos < s.size() && s[pos] == ' ') ++pos;
        size_t end = pos;
        while (end < s.size() && s[end] != ' ' && s[end] != '\n' && s[end] != '\r') ++end;
        if (end > pos) g_hwPixFmt = s.substr(pos, end - pos);
    };
    if (s.find("av_hwdevice_ctx_create() success") != std::string::npos) {
        g_hwSuccess = true;
        grabPix("hwaccel ");
    }
    if (s.find("av_hwdevice_ctx_create() failed") != std::string::npos ||
        s.find("failed to find hw_pix_fmt") != std::string::npos) {
        g_hwFailed = true;
        grabPix("hwaccel ");
    }
}

void installHwLogCallback() {
    mlt_log_set_level(MLT_LOG_INFO);
    av_log_set_level(AV_LOG_FATAL);
    mlt_log_set_callback(hwLogCallback);
}

std::string runCommandCapture(const char* cmd) {
    std::string out;
#ifdef _WIN32
    FILE* pipe = _popen(cmd, "r");
#else
    FILE* pipe = popen(cmd, "r");
#endif
    if (!pipe) return out;
    char buf[512];
    while (fgets(buf, sizeof(buf), pipe)) out += buf;
#ifdef _WIN32
    _pclose(pipe);
#else
    pclose(pipe);
#endif
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) out.pop_back();
    return out;
}

std::string posixPath(const std::filesystem::path& p) {
    return manduo::pathToUtf8(p.lexically_normal());
}

mlt_profile makeProfile(int width, int height, int fpsNum, int fpsDen) {
    const char* name = (width >= 3840) ? "uhd_2160p_24" : "atsc_1080p_24";
    mlt_profile profile = mlt_profile_init(name);
    if (!profile) profile = mlt_profile_init(nullptr);
    if (!profile) return nullptr;
    profile->width = width;
    profile->height = height;
    profile->frame_rate_num = fpsNum;
    profile->frame_rate_den = fpsDen > 0 ? fpsDen : 1;
    profile->sample_aspect_num = 1;
    profile->sample_aspect_den = 1;
    profile->display_aspect_num = width;
    profile->display_aspect_den = height;
    profile->progressive = 1;
    profile->colorspace = mlt_colorspace_bt709;
    profile->is_explicit = 1;
    return profile;
}

}  // namespace

#ifdef _WIN32
static std::string nvidiaSmiCommand(const char* args) {
    const char* root = std::getenv("SystemRoot");
    if (!root || !*root) root = std::getenv("WINDIR");
    if (!root || !*root) return {};
    return std::string(root) + "\\System32\\nvidia-smi.exe " + args;
}
#endif

std::string detectHardware() {
    std::string out = "unknown";
#ifdef _WIN32
    const std::string fromSystem = nvidiaSmiCommand("--query-gpu=name --format=csv,noheader");
    const char* pathCmd = "nvidia-smi --query-gpu=name --format=csv,noheader";
    const char* cmds[] = {fromSystem.empty() ? pathCmd : fromSystem.c_str(), pathCmd};
    for (const char* cmd : cmds) {
        FILE* pipe = _popen(cmd, "r");
        if (!pipe) continue;
        char buf[256] = {};
        if (fgets(buf, sizeof(buf), pipe)) {
            out = buf;
            while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
        }
        _pclose(pipe);
        if (out != "unknown" && !out.empty()) break;
    }
#endif
    return out;
}


std::filesystem::path defaultMltPrefix() {
#ifdef _WIN32
    for (const auto* name : {L"MANDUO_MLT_PREFIX", L"MLT_PREFIX"}) {
        if (const auto* value = _wgetenv(name); value && *value) return value;
    }
    std::wstring executable(32768, L'\0');
    const auto size = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (size && size < executable.size()) {
        executable.resize(size);
        const auto directory = std::filesystem::path(executable).parent_path();
        if (std::filesystem::is_directory(directory / "lib" / "mlt")
            || std::filesystem::is_directory(directory / "lib" / "mlt-7")) return directory;
    }
#else
    for (const auto* name : {"MANDUO_MLT_PREFIX", "MLT_PREFIX"}) {
        if (const auto* value = std::getenv(name); value && *value) return value;
    }
#endif
    return {};
}

#ifdef MANDUO_STILL_IMAGE
std::vector<CaptionBox> layoutCaptions(int width, int height, const std::vector<Cue>& cues, int64_t pos) {
    return layoutCaptionsImpl(width, height, cues, pos);
}
bool overlayMonitorCaptions(QImage& image, const std::vector<Cue>& cues, int64_t frame) {
    return drawCaptions(image,cues,frame)==0;
}
#else
std::vector<CaptionBox> layoutCaptions(int, int, const std::vector<Cue>&, int64_t) {
    return {};
}
#endif

// One reader owns the prepared program tractor until stopPreview joins it.
// Position is the audio clock's next request, not a second playback clock.
struct Engine::Preview {
    struct Picture {
        int width=0, height=0;
        std::vector<uint8_t> rgb;
    };
    Engine& engine;
    int64_t first, end;
    const int limit;
    std::mutex mutex;
    std::condition_variable ready;
    std::deque<Picture> frames;
    bool stopping=false;
    std::thread worker;

    Preview(Engine& owner,int begin,int last,int dimension)
        : engine(owner),first(begin),end(last),limit(dimension),worker(&Preview::fill,this) {}
    ~Preview() {
        {
            std::lock_guard lock(mutex);
            stopping=true;
        }
        ready.notify_one();
        worker.join();
    }
    int64_t next() const { return first + static_cast<int64_t>(frames.size()); }
    void fill() {
        std::unique_lock lock(mutex);
        while (true) {
            ready.wait(lock,[&]{return stopping || (frames.size()<5 && next()<end);});
            if (stopping) return;
            const auto frame=next();
            lock.unlock();
            Picture picture;
            try {
                if (!engine.renderFrameRgb(frame,picture.width,picture.height,picture.rgb,limit)) picture={};
            } catch (const std::exception&) { picture={}; }
            lock.lock();
            // Seeking, looping or a late UI tick can supersede an in-flight frame.
            if (frame==next()) frames.push_back(std::move(picture));
            ready.notify_one();
        }
    }
    bool take(int64_t frame,int& width,int& height,std::vector<uint8_t>& rgb) {
        std::unique_lock lock(mutex);
        if (frame<first || frame>=next()) frames.clear();
        else while (first<frame) {frames.pop_front(); ++first;}
        first=frame;
        ready.notify_one();
        ready.wait(lock,[&]{return !frames.empty();});
        auto& picture=frames.front();
        width=picture.width;
        height=picture.height;
        rgb=std::move(picture.rgb);
        frames.pop_front();
        ++first;
        ready.notify_one();
        return !rgb.empty();
    }
};

void Engine::startPreview(int first,int end,int maxDimension) {
    stopPreview();
    if (tractor_ && first>=0 && first<end && maxDimension>0)
        preview_=std::make_unique<Preview>(*this,first,end,maxDimension);
}

void Engine::stopPreview() { preview_.reset(); }

Engine::Engine(std::filesystem::path mltPrefix)
    : prefix_(mltPrefix.empty() ? defaultMltPrefix() : std::move(mltPrefix)) {
    std::filesystem::path repo;
    std::filesystem::path data;
    if (!prefix_.empty()) {
        if (std::filesystem::exists(prefix_ / "lib" / "mlt"))
            repo = prefix_ / "lib" / "mlt";
        else if (std::filesystem::exists(prefix_ / "lib" / "mlt-7"))
            repo = prefix_ / "lib" / "mlt-7";
        else
            repo = prefix_;
        if (std::filesystem::exists(prefix_ / "share" / "mlt"))
            data = prefix_ / "share" / "mlt";
        else if (std::filesystem::exists(prefix_ / "share" / "mlt-7"))
            data = prefix_ / "share" / "mlt-7";
    }
    const std::string dataPath = posixPath(data);
    const std::string repoPath = posixPath(repo);
    // The factory owns process-wide MLT worker pools. Keep them alive across
    // timeline graph rebuilds, thumbnail generators and export engines.
    static const auto factory = [&] {
        if (!data.empty()) setEnvVar("MLT_DATA", dataPath);
        if (!repo.empty()) setEnvVar("MLT_REPOSITORY", repoPath);
        // mlt_factory_init's argument is the module directory (MLT_REPOSITORY), not the install prefix.
#ifdef _WIN32
        // The MSVC dirent shim also consults its thread's locale while enumerating modules.
        const int previousLocaleMode = _configthreadlocale(_ENABLE_PER_THREAD_LOCALE);
        const std::string previousLocale = std::setlocale(LC_CTYPE, nullptr);
        std::setlocale(LC_CTYPE, ".UTF8");
#endif
        const auto factory = mlt_factory_init(repo.empty() ? nullptr : repoPath.c_str());
#ifdef _WIN32
        std::setlocale(LC_CTYPE, previousLocale.c_str());
        _configthreadlocale(previousLocaleMode);
#endif
        return factory;
    }();
    if (!factory) {
        error_ = "mlt_factory_init failed repo=" + repoPath + " data=" + dataPath;
        return;
    }
    mlt_log_set_level(MLT_LOG_FATAL);
    av_log_set_level(AV_LOG_FATAL);
    ok_ = true;
}

void Engine::applyHwAccelEnvironment() {
    if (hwAccel_.empty()) {
        setEnvVar("MLT_AVFORMAT_HWACCEL", "");
        return;
    }
    setEnvVar("MLT_AVFORMAT_HWACCEL", hwAccel_);
    if (!std::getenv("MLT_AVFORMAT_HWACCEL_DEVICE")) setEnvVar("MLT_AVFORMAT_HWACCEL_DEVICE", "0");
    // Do not set MLT_AVFORMAT_HWACCEL_PPS; a threshold would disable hwaccel when PPS exceeds it.
    installHwLogCallback();
}

void Engine::setHwAccel(std::string name) {
    closeSourceProducer();
    hwAccel_ = std::move(name);
    usedHardwareDecode_ = false;
    hwEvidence_.clear();
    hwPixFmt_.clear();
    resetHwLog();
    applyHwAccelEnvironment();
}

void Engine::harvestHwFlag() {
    std::lock_guard lock(g_hwLogMu);
    if (!g_hwPixFmt.empty()) hwPixFmt_ = g_hwPixFmt;
    hwEvidence_ = g_hwLog;
    // Only claim hardware decode when MLT reports a successful hwdevice context.
    usedHardwareDecode_ = g_hwSuccess && !g_hwFailed && !hwAccel_.empty();
    if (g_hwSuccess && g_hwFailed) usedHardwareDecode_ = false;
}

std::string Engine::sampleNvidiaUtilization() {
#ifdef _WIN32
    const std::string fromSystem = nvidiaSmiCommand(
        "--query-gpu=utilization.decoder,utilization.gpu,utilization.encoder --format=csv,noheader,nounits");
    const char* pathCmd =
        "nvidia-smi --query-gpu=utilization.decoder,utilization.gpu,utilization.encoder --format=csv,noheader,nounits";
    const char* cmds[] = {fromSystem.empty() ? pathCmd : fromSystem.c_str(), pathCmd};
    for (const char* cmd : cmds) {
        auto out = runCommandCapture(cmd);
        if (!out.empty() && out.find("error") == std::string::npos && out.find("Error") == std::string::npos) return out;
    }
#endif
    return {};
}

int Engine::pumpFrames(int count) {
    if (!tractor_ || count <= 0) return 0;
    auto* producer = mlt_tractor_producer(reinterpret_cast<mlt_tractor>(tractor_));
    int pulled = 0;
    for (int i = 0; i < count; ++i) {
        mlt_producer_seek(producer, static_cast<mlt_position>(i));
        mlt_frame fr = nullptr;
        mlt_service_get_frame(MLT_PRODUCER_SERVICE(producer), &fr, 0);
        if (!fr) continue;
        uint8_t* image = nullptr;
        mlt_image_format fmt = mlt_image_rgb;
        int w = 0, h = 0;
        if (mlt_frame_get_image(fr, &image, &fmt, &w, &h, 0) == 0 && image) ++pulled;
        mlt_frame_close(fr);
    }
    harvestHwFlag();
    return pulled;
}

void Engine::closeSourceProducer() {
    if (sourceProducer_) {
        auto* trace=PlaybackTrace::capture.load();
        const auto start=trace ? PlaybackTrace::now() : 0;
        mlt_producer_close(reinterpret_cast<mlt_producer>(sourceProducer_));
        if (trace) trace->closes.put({start,"close",0,0,PlaybackTrace::now()-start,0,0});
    }
    sourceProducer_ = nullptr;
    if (sourceProfile_) mlt_profile_close(static_cast<mlt_profile>(sourceProfile_));
    sourceProfile_ = nullptr;
    sourcePath_.clear();
}

Engine::SourceInfo Engine::probeMedia(const std::filesystem::path& path) {
    auto profile = static_cast<mlt_profile>(profile_);
    return profile ? probeLocal(path,{profile->frame_rate_num,profile->frame_rate_den}) : SourceInfo{};
}

namespace {
// Only the decoder touches MLT. The real-time callback consumes interleaved
// stereo without locks, file I/O or allocations. Silence on underrun does
// not advance the edit clock.
// SDL2 subsystem reference counting is shared by recording, enumeration
// and the monitor. Only lifecycle operations participate in this lock.
static std::mutex audioLifecycle;

static SDL_AudioSpec monitorFormat() {
    SDL_AudioSpec spec{};
    spec.freq = 48000;
    spec.channels = 2;
    spec.samples = 512;
    spec.format = AUDIO_F32SYS;
    return spec;
}

struct MonitorStream {
    PlaybackTrace* trace=PlaybackTrace::capture.load();
    static int64_t cycles() {
#ifdef _WIN32
        ULONG64 ticks=0;
        QueryThreadCycleTime(GetCurrentThread(),&ticks);
        return static_cast<int64_t>(ticks);
#else
        return 0;
#endif
    }
    static constexpr int capacity = 16384;
    bool independent=false;
    bool liveGains = false;
    std::atomic<int64_t> pulse{-1};
    // ITU-R BS.1770 K-weighting at 48 kHz. The 400 ms window is
    // momentary loudness, independent of the monitor fader and mute.
    struct Weight {
        double a=0,b=0,c=0,d=0;
        double operator()(double x) {
            const double h=1.53512485958697*x+a;
            a=-2.69169618940638*x+1.69065929318241*h+b;
            b=1.19839281085285*x-.73248077421585*h;
            const double y=h+c;
            c=-2*h+1.99004745483398*y+d;
            d=h-.99007225036621*y;
            return y*y;
        }
    } weight[2];
    double energy[19200]{},sum=0;
    int slot=0;
    std::atomic<float> maxBus{0},lufs{-200};
    int silentSamples = 48000;
    float ring[capacity][2]{};
    std::atomic<int64_t> read{0}, written{0};
    std::atomic<float> gain{0}, peaks[2]{};
    std::atomic<bool> stopping{false}, failed{false};
    SDL_AudioDeviceID device = 0;
    std::thread decoder;
    double fps = 0;
    int pos = 0, begin = 0, end = 0;
    int64_t producedFrames = 0;
    bool loop = false;
    ~MonitorStream() {
        stopping = true;
        if (device) {
            std::lock_guard lock(audioLifecycle);
            SDL_CloseAudioDevice(device);
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
        }
        if (decoder.joinable()) decoder.join();
    }
    static void SDLCALL consume(void* context, Uint8* bytes, int size) {
        auto& self = *static_cast<MonitorStream*>(context);
        const auto stamp=self.trace ? PlaybackTrace::now() : 0;
        auto* dst = reinterpret_cast<float*>(bytes);
        const auto first = self.read.load();
        const auto available=self.written.load()-first;
        const auto count = std::min<int64_t>(size / 8, available);
        const float level = self.gain.load();
        float peak[2]{},bus=0;
        std::memset(bytes,0,size);
        for (int64_t i=0; i<count; ++i) {
            const auto* input = self.ring[(first+i)%capacity];
            const auto v=self.weight[0](input[0])+self.weight[1](input[1]);
            self.sum+=v-self.energy[self.slot];
            self.energy[self.slot]=v;
            self.slot=(self.slot+1)%19200;
            bus=std::max({bus,std::abs(input[0]),std::abs(input[1])});
            if (std::max(std::abs(input[0]),std::abs(input[1])) > .02f) {
                if (self.silentSamples > 2400) self.pulse = first+i;
                self.silentSamples = 0;
            } else if (self.silentSamples < 48000) ++self.silentSamples;
            for (int c=0; c<2; ++c) {
                const float value = self.ring[(first+i)%capacity][c] * level;
                dst[2*i+c] = value;
                peak[c] = std::max(peak[c],std::abs(value));
            }
        }
        for (int c=0; c<2; ++c)
            self.peaks[c] = std::max(peak[c], self.peaks[c].load() * .92f);
        self.maxBus=std::max(self.maxBus.load(),bus);
        if (first+count>=19200) self.lufs=float(-.691+10*std::log10(std::max(1.e-20,self.sum/19200)));
        self.read = first + count;
        if (self.trace) self.trace->callbacks.put({stamp,"callback",first,available,
            PlaybackTrace::now()-stamp,size/8,count});
    }
    void fill(mlt_producer producer, bool prime) {
        while (!stopping && pos<end) {
            int n = mlt_audio_calculate_frame_samples(float(fps),48000,producedFrames++);
            if (n <= 0 || n > capacity) { failed = true; return; }
            const auto offset = written.load();
            // Already mixed samples cannot follow a clip fader. Queue at most
            // three SDL blocks plus the frame being decoded for live mixes.
            const auto ahead = liveGains ? std::min(capacity - n, 3 * 512) : capacity - n;
            // Prime only to the regular queue limit. No device can consume
            // while priming. Preserve the sample phase at fractional rates.
            if (prime && offset>ahead) { --producedFrames; return; }
            int64_t longest=0;
            while (offset - read.load() > ahead) {
                if (stopping) return;
                const auto before=trace ? PlaybackTrace::now() : 0;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                if (trace) longest=std::max(longest,PlaybackTrace::now()-before);
            }
            const auto start=trace ? PlaybackTrace::now() : 0;
            const auto queued=trace ? offset-read.load() : 0;
            const auto cpu=trace ? cycles() : 0;
            mlt_frame frame = nullptr;
            if (mlt_service_get_frame(MLT_PRODUCER_SERVICE(producer), &frame, 0) || !frame) {
                if (frame) mlt_frame_close(frame);
                failed = true;
                return;
            }
            void* data = nullptr;
            mlt_audio_format fmt = mlt_audio_f32le;
            int rate = 48000, channels = 2, samples = n;
            const auto fetched=trace ? PlaybackTrace::now() : 0;
            const int rc = mlt_frame_get_audio(frame,&data,&fmt,&rate,&channels,&samples);
            const auto mixed=trace ? PlaybackTrace::now() : 0;
            if (rc || !data || rate!=48000 || samples<=0 || channels<1 ||
                (fmt!=mlt_audio_f32le && fmt!=mlt_audio_float && fmt!=mlt_audio_s16)) {
                mlt_frame_close(frame);
                failed = true;
                return;
            }
            for (int i=0;i<n;++i) {
                int s = std::min(samples-1,i);
                for (int c=0;c<2;++c) {
                    const int channel = std::min(c,channels-1);
                    int k = fmt==mlt_audio_float ? channel*samples+s : s*channels+channel;
                    ring[(offset+i)%capacity][c] = fmt==mlt_audio_s16 ?
                        static_cast<int16_t*>(data)[k]/32768.f : static_cast<float*>(data)[k];
                }
            }
            mlt_frame_close(frame);
            written = offset+n;
            if (trace) {
                const auto done=PlaybackTrace::now();
                trace->mixes.put({start,"mix",offset,queued,done-start,fetched-start,mixed-fetched});
                trace->mixes.put({done,"write",offset+n,offset+n-read.load(),longest,cycles()-cpu,pos});
            }
            if (++pos == end) {
                if (!loop) return;
                pos = begin;
                mlt_producer_seek(producer,begin);
            }
        }
    }
};
}

void Engine::stopListening() {
    delete static_cast<MonitorStream*>(listener_);
    listener_ = nullptr;
}

void Engine::setListenVolume(double volume) {
    if (auto* stream = static_cast<MonitorStream*>(listener_))
        stream->gain = float(std::clamp(volume,0.,1.));
}

bool Engine::setListenClipGain(const std::string& clipId, double db) {
    const auto found = clipGains_.find(clipId);
    if (found == clipGains_.end() || !std::isfinite(db) || db < -96 || db > 24) return false;
    auto& gain = *found->second;
    gain.clipDb=db;
    gain.target.store(float(gain.trackLevel * std::pow(10., db / 20.)), std::memory_order_relaxed);
    return true;
}

bool Engine::setListenClipAutomation(const std::string& clipId, const Transform& transform) {
    const auto found = clipGains_.find(clipId);
    if (found == clipGains_.end()) return false;
    int64_t last = -1;
    for (const auto& key : transform.keys) {
        if (key.frame <= last || !std::isfinite(key.gainDb) || key.gainDb < -96 || key.gainDb > 24)
            return false;
        last = key.frame;
    }
    found->second->targetCurve.store(transform.keys.empty() ? nullptr : std::make_shared<const Transform>(transform),
                                     std::memory_order_release);
    return true;
}

int64_t Engine::listenSamples() const {
    auto* s = static_cast<MonitorStream*>(listener_);
    return s && !s->failed && SDL_GetAudioDeviceStatus(s->device)==SDL_AUDIO_PLAYING ? s->read.load() : -1;
}

int64_t Engine::lastPulse() const {
    auto* s = static_cast<MonitorStream*>(listener_);
    return s ? s->pulse.load() : -1;
}

void Engine::setListenMaster(double db) {
    if (masterControl_ && std::isfinite(db) && db>=-96 && db<=24)
        masterControl_->target.store(float(std::pow(10.,db/20.)));
}

void Engine::setListenMix(const Sequence& seq,const Id& overrideTrack,double db,double pan) {
    if (!masterControl_) return;
    masterControl_->target.store(float(std::pow(10.,seq.masterGainDb/20.)));
    bool solo=false;
    for (const auto* tracks:{&seq.audioTracks,&seq.videoTracks}) for(const auto& track:*tracks) solo|=track.solo;
    for (auto& [id,ptr]:clipGains_) {
        auto& slot=*ptr;
        const auto* t=findTrack(seq,slot.track);
        if (!t) continue;
        const bool overrideFader=t->trackId==overrideTrack;
        const double trackGain=overrideFader?db:t->gainDb;
        slot.pan.store(float(std::clamp(slot.clipPan+(overrideFader?pan:t->pan),-1.,1.)));
        slot.trackLevel=(slot.muted || t->muted || (solo && !t->solo))?0.:std::pow(10.,trackGain/20.);
        slot.target.store(float(slot.trackLevel*std::pow(10.,slot.clipDb/20.)));
    }
}

std::unordered_map<Id,std::array<float,2>> Engine::takeMixPeaks() {
    std::unordered_map<Id,std::array<float,2>> result;
    auto take=[&](MonitorGain& slot) {
        auto& row=result[slot.track];
        for (int c=0;c<2;++c) row[c]=std::max(row[c],slot.peaks[c].exchange(0.f));
    };
    if (masterControl_) take(*masterControl_);
    for (auto& [id,ptr]:clipGains_) take(*ptr);
    return result;
}

float Engine::busPeak() const {
    auto* s=static_cast<MonitorStream*>(listener_);
    return s?s->maxBus.load():0;
}
float Engine::momentaryLufs() const {
    auto* s=static_cast<MonitorStream*>(listener_);
    return s?s->lufs.load():-200;
}
float Engine::listenPeak(int channel) const {
    auto* s = static_cast<MonitorStream*>(listener_);
    return s ? s->peaks[channel==1].load() : 0.f;
}

std::vector<std::string> Engine::inputDevices() {
    std::lock_guard lock(audioLifecycle);
    std::vector<std::string> names;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO)) return names;
    const auto count=SDL_GetNumAudioDevices(1);
    for (int i=0;i<count;++i)
        if (const auto* name=SDL_GetAudioDeviceName(i,1)) names.emplace_back(name);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    return names;
}

unsigned Engine::startInput(const std::string& name) {
    std::lock_guard lock(audioLifecycle);
    if (SDL_InitSubSystem(SDL_INIT_AUDIO)) return 0;
    SDL_AudioSpec spec{};
    spec.freq=48000;
    spec.format=AUDIO_S16LSB;
    spec.channels=1;
    spec.samples=1024;
    auto device=SDL_OpenAudioDevice(name.empty()?nullptr:name.c_str(),1,&spec,nullptr,0);
    if (!device) SDL_QuitSubSystem(SDL_INIT_AUDIO);
    else SDL_PauseAudioDevice(device,0);
    return device;
}

int Engine::readInput(unsigned device,char* bytes,unsigned size) {
    if (SDL_GetAudioDeviceStatus(device)!=SDL_AUDIO_PLAYING) return -1;
    return int(SDL_DequeueAudio(device,bytes,size));
}

void Engine::stopInput(unsigned device) {
    std::lock_guard lock(audioLifecycle);
    if (!device) return;
    SDL_CloseAudioDevice(device);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

std::vector<std::string> Engine::outputDevices() {
    std::lock_guard lock(audioLifecycle);
    std::vector<std::string> names;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO)) return names;
    const int count = SDL_GetNumAudioDevices(0);
    for (int i=0;i<count;++i)
        if (const auto* name=SDL_GetAudioDeviceName(i,0)) names.emplace_back(name);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    return names;
}

void Engine::prepareOutputDriver(const std::string& device) {
#ifdef _WIN32
    // WASAPI pays a process-cold cost on the first actual format open,
    // even after enumeration. Never reserve a route across an edit or use
    // a live callback here. Play resolves the current device independently.
    std::lock_guard lock(audioLifecycle);
    if (SDL_WasInit(SDL_INIT_AUDIO) || SDL_InitSubSystem(SDL_INIT_AUDIO)) return;
    const auto* driver=SDL_GetCurrentAudioDriver();
    if (driver && std::strcmp(driver,"wasapi")==0) {
        auto* trace=PlaybackTrace::capture.load();
        const auto before=trace ? PlaybackTrace::now() : 0;
        auto spec=monitorFormat();
        const auto id=SDL_OpenAudioDevice(device.empty()?nullptr:device.c_str(),0,&spec,nullptr,0);
        if (trace) trace->closes.put({before,"pausedOpen",0,0,PlaybackTrace::now()-before,
            id && SDL_GetAudioDeviceStatus(id)==SDL_AUDIO_PAUSED,id ? SDL_GetQueuedAudioSize(id) : 0});
        if (id) SDL_CloseAudioDevice(id);
    }
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
#else
    (void)device;
#endif
}

bool Engine::listen(int start, int begin, int end, bool loop, double volume, const std::string& device) {
    return setupListening(start,begin,end,loop,false) && startListening(volume,device);
}

bool Engine::primeMp4Stereo(const std::filesystem::path& file,int end,Rational rate) {
    if (listener_ || end<=0 || rate.num<=0 || rate.den<=0 ||
        (file.extension()!=".mp4" && file.extension()!=".MP4")) return false;
    auto s=std::make_unique<MonitorStream>();
    s->independent=true;
    s->fps=rate.toDouble();
    s->end=end;
    const int64_t span=std::llround(end*48000./s->fps);
    s->decoder=std::thread([stream=s.get(),file,rate,end,span] {
        try {
            auto put=[&](const float* block,int count) {
                const auto offset=stream->written.load();
                if (stream->stopping || offset+count>span) return false;
                while (offset+count-stream->read.load()>MonitorStream::capacity) {
                    if (stream->stopping) return false;
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
                for (int i=0;i<count;++i) {
                    auto& dst=stream->ring[(offset+i)%MonitorStream::capacity];
                    dst[0]=block?block[2*i]:0.f;
                    dst[1]=block?block[2*i+1]:0.f;
                }
                stream->written=offset+count;
                return true;
            };
            if (!streamMonitorStereo(file,{end,{rate.den,rate.num}},put) || !stream->written) {
                stream->failed=true;
                return;
            }
            // End of the audio track may precede the last video picture.
            while (!stream->stopping && stream->written<span) {
                if (!put(nullptr,int(std::min<int64_t>(1024,span-stream->written)))) break;
            }
        } catch (...) {stream->failed=true;}
    });
    // Reject unsupported layouts on the preparation worker. Never install an
    // empty ring as the playback clock when the demuxer cannot start.
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(80);
    while (!s->written && !s->failed && std::chrono::steady_clock::now()<deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!s->written || s->failed) return false;
    listener_=s.release();
    return true;
}

bool Engine::primeListening(int start, int begin, int end, bool loop) {
    return setupListening(start,begin,end,loop,true);
}

bool Engine::setupListening(int start, int begin, int end, bool loop, bool prime) {
    stopListening();
    if (!tractor_ || !profile_ || start<begin || start>=end || !completeGraph_) return false;
    auto s = std::make_unique<MonitorStream>();
    s->liveGains = !clipGains_.empty();
    s->pos = start;
    s->begin = begin;
    s->end = end;
    s->loop = loop;
    s->fps = mlt_profile_fps(static_cast<mlt_profile>(profile_));
    auto producer = mlt_tractor_producer(static_cast<mlt_tractor>(tractor_));
    mlt_producer_seek(producer,start);
    mlt_producer_set_speed(producer,1.);
    if (prime) {
        s->fill(producer,true);
        if (s->failed || !s->written) return false;
    }
    listener_=s.release();
    return true;
}

bool Engine::listeningUsesGraph() const {
    auto* s=static_cast<const MonitorStream*>(listener_);
    return !s || !s->independent;
}

bool Engine::startListening(double volume, const std::string& device) {
    return openListeningDevice(device) && resumeListening(volume);
}

// Only called after Play. SDL starts paused, so video pre-roll and
// acquiring the device may overlap without advancing the sample clock.
bool Engine::openListeningDevice(const std::string& device) {
    auto* s=static_cast<MonitorStream*>(listener_);
    if (!s || s->device) return false;
    const auto before=s->trace ? PlaybackTrace::now() : 0;
    std::unique_lock lock(audioLifecycle);
    if (SDL_InitSubSystem(SDL_INIT_AUDIO)) return false;
    const auto initialized=s->trace ? PlaybackTrace::now() : 0;
    auto spec=monitorFormat();
    spec.callback = MonitorStream::consume;
    spec.userdata = s;
    s->device = SDL_OpenAudioDevice(device.empty()?nullptr:device.c_str(),0,&spec,nullptr,0);
    if (s->trace) {
        const auto opened=PlaybackTrace::now();
        s->trace->closes.put({before,"audioInit",0,0,initialized-before,0,0});
        s->trace->closes.put({initialized,"audioOpen",0,0,opened-initialized,s->device!=0,0});
    }
    if (!s->device) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return false;
    }
    return true;
}

bool Engine::resumeListening(double volume) {
    auto* s=static_cast<MonitorStream*>(listener_);
    if (!s || !s->device || SDL_GetAudioDeviceStatus(s->device)!=SDL_AUDIO_PAUSED) return false;
    s->gain = float(std::clamp(volume,0.,1.));
    if (!s->decoder.joinable()) {
        auto producer=mlt_tractor_producer(static_cast<mlt_tractor>(tractor_));
        s->decoder=std::thread(&MonitorStream::fill,s,producer,false);
    }
    SDL_PauseAudioDevice(s->device,0);
    return true;
}

Engine::~Engine() {
    stopPreview();
    stopListening();
    sws_freeContext(previewScaler_);
    sws_freeContext(sourceScaler_);
    closeSourceProducer();
    if (tractor_) mlt_tractor_close(reinterpret_cast<mlt_tractor>(tractor_));
    if (profile_) mlt_profile_close(reinterpret_cast<mlt_profile>(profile_));
    mlt_service_cache_purge(nullptr);
}

bool Engine::buildGraph(const Sequence& original, const std::vector<std::filesystem::path>& extraAudio,
                        bool liveClipGains, int monitorStart, bool preview) {
    if (!original.nested.empty()) {error_="复合片段需要先从原工程冻结，请重新导出";return false;}
    if (!ok_) return false;
    stopPreview();
    stopListening();
    closeSourceProducer();
    graphHasCube_ = false;
    if (tractor_) {
        mlt_tractor_close(reinterpret_cast<mlt_tractor>(tractor_));
        tractor_ = nullptr;
    }
    clipGains_.clear();
    masterControl_.reset();
    if (profile_) {
        mlt_profile_close(reinterpret_cast<mlt_profile>(profile_));
        profile_ = nullptr;
    }
    // Expand transitions solely in this render snapshot, directly above
    // their owner. Editing and undo never acquire helper tracks.
    Sequence sequence=original;
    for (auto* lanes:{&sequence.videoTracks,&sequence.audioTracks}) {
        std::vector<Track> expanded;
        for (auto& t:*lanes) {
            Track layer;
            layer.kind=t.kind;layer.trackId=t.trackId+"-transition";
            layer.muted=t.muted;layer.hidden=t.hidden;layer.solo=t.solo;layer.pan=t.pan;layer.gainDb=t.gainDb;
            for (auto& out:t.clips) {
                const auto& fx=out.transform.transition;
                if (fx.id.empty() || !out.enabled) continue;
                const auto* next=findClip(original,fx.incoming);
                if (!next || !next->enabled || next->trackId!=t.trackId || next->timeline.begin!=out.timeline.end ||
                    fx.frames<1 || fx.frames>out.timeline.duration()) {error_="转场剪点或余量不再可用";return false;}
                Clip overlay=*next;
                overlay.clipId=fx.id+"-"+t.trackId;
                overlay.trackId=layer.trackId;
                overlay.timeline={out.timeline.end-fx.frames,out.timeline.end};
                overlay.transform.transition={};
                overlay.transform.fadeIn=overlay.transform.fadeOut=0;
                overlay.transform.blendPreview=fx.type;
                if (fx.still) {
                    overlay.sourceStart={0,{sequence.frameRate.den,sequence.frameRate.num}};
                    overlay.sourceEnd={fx.frames,overlay.sourceStart.timeBase};
                } else {
                    const auto tb=next->sourceStart.timeBase;
                    overlay.sourceEnd=next->sourceStart;
                    overlay.sourceStart.pts-=mulDivRound(fx.frames,sequence.frameRate.den*tb.den,sequence.frameRate.num*tb.num);
                    if (overlay.sourceStart.pts<0) {error_="转场原片入点余量不足";return false;}
                }
                out.audio.fadeOutFrames=fx.frames;
                overlay.audio.fadeInFrames=fx.frames;
                overlay.audio.fadeOutFrames=0;
                layer.clips.push_back(std::move(overlay));
            }
            expanded.push_back(std::move(t));
            if (!layer.clips.empty()) expanded.push_back(std::move(layer));
        }
        *lanes=std::move(expanded);
    }
    const bool monitoring=monitorStart>=0;
    int warmed=0;
    if (monitoring) {
        // Video-only producers still open their codecs at every cut in MLT.
        // Retain track state (including solo), independent video sound and
        // every audio transition, but omit silent lanes in the listening graph.
        sequence.captions.clear();
        sequence.adjustments.clear();
        const bool hasAudioLane=std::any_of(sequence.audioTracks.begin(),sequence.audioTracks.end(),
            [](const auto& t) {
                return std::any_of(t.clips.begin(),t.clips.end(),[](const auto& c){return c.enabled;});
            });
        if (hasAudioLane) for (auto& track:sequence.videoTracks) {
            const bool audible=std::any_of(track.clips.begin(),track.clips.end(),[this](const auto& c) {
                const auto it=media_.find(c.assetVersionId);
                return c.enabled && !c.pictureOnly && !c.linkGroupId &&
                       (it==media_.end() || it->second.hasAudio);
            });
            if (!audible) track.clips.clear();
        }
    }
    const int width = sequence.width ? sequence.width : 1920;
    const int height = sequence.height ? sequence.height : 1080;
    auto* profile = makeProfile(width, height,
                                static_cast<int>(sequence.frameRate.num),
                                static_cast<int>(sequence.frameRate.den));
    if (!profile) {
        error_ = "mlt_profile_init failed";
        return false;
    }
    profile_ = profile;
    mlt_tractor tractor = mlt_tractor_new();
    if (!tractor) {
        error_ = "mlt_tractor_new failed";
        return false;
    }
    mlt_service_set_profile(MLT_TRACTOR_SERVICE(tractor), profile);
    tractor_ = tractor;
    mlt_multitrack multi = mlt_tractor_multitrack(tractor);
    mlt_service_set_profile(MLT_MULTITRACK_SERVICE(multi), profile);
    mlt_field field = mlt_tractor_field(tractor);

    std::ostringstream log;
    log << "profile=" << profile->width << "x" << profile->height << "@"
        << profile->frame_rate_num << "/" << profile->frame_rate_den
        << " explicit=" << profile->is_explicit;
    std::unordered_map<Id,std::vector<AudioStreamInfo>> streams;
    bool invalidRoute=false;
    int produced = 0;
    int missing = 0;
    int failed = 0;
    mlt_position playtime = 0;

    bool solo=false;
    for (const auto* list:{&sequence.videoTracks,&sequence.audioTracks})
        for (const auto& row:*list) solo|=row.solo;
#ifdef MANDUO_STILL_IMAGE
    bool rgbStack=false;
    for (const auto& lane:sequence.videoTracks)
        for (const auto& item:lane.clips) {
            const auto& fx=item.transform.effects;
            rgbStack|=item.enabled && !lane.hidden && (fx.blend!="normal" || !fx.chroma.empty() || fx.local=="alpha");
        }
#endif
    auto connectTrack = [&](mlt_playlist list, int index, bool audioOnly) {
        auto* producer = MLT_PLAYLIST_PRODUCER(list);
        playtime = std::max(playtime, mlt_producer_get_playtime(producer));
        if (audioOnly)
            mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(producer), "hide", 1);
        if (mlt_multitrack_connect(multi, producer, index) != 0) {
            ++failed;
        } else {
            if (!audioOnly) {
                auto* composite =
#ifdef MANDUO_STILL_IMAGE
                    rgbStack ? rgbTransition(profile) :
#endif
                    mlt_factory_transition(profile, "composite", nullptr);
                if (composite) {
                    auto* properties = MLT_TRANSITION_PROPERTIES(composite);
                    mlt_properties_set_int(properties, "always_active", 1);
                    mlt_properties_set_int(properties, "fill", 1);
                    mlt_properties_set(properties, "halign", "center");
                    mlt_properties_set(properties, "valign", "middle");
                    if (mlt_field_plant_transition(field, composite, 0, index) != 0) ++failed;
                    mlt_transition_close(composite);
                } else {
                    ++failed;
                }
            }
            // Constant unity sum. A negative start makes MLT ramp over the entire track.
            auto* mix = mlt_factory_transition(profile, "mix", "1");
            if (mix) {
                auto* properties = MLT_TRANSITION_PROPERTIES(mix);
                mlt_properties_set_int(properties, "always_active", 1);
                mlt_properties_set_int(properties, "sum", 1);
                if (mlt_field_plant_transition(field, mix, 0, index) != 0) ++failed;
                mlt_transition_close(mix);
            } else {
                ++failed;
            }
        }
        mlt_playlist_close(list);
    };

    std::unordered_map<std::string, std::shared_ptr<const ProgramSource>> programSources;
    auto appendClips = [&](const Track& track) -> mlt_playlist {
        mlt_playlist list = mlt_playlist_new(profile);
        mlt_service_set_profile(MLT_PLAYLIST_SERVICE(list), profile);
        log << " | track=" << track.trackId << " clips=" << track.clips.size();
        int64_t position = 0;
        for (const auto& clip : track.clips) {
            if (!clip.enabled) continue;
            auto it = media_.find(clip.assetVersionId);
            if (it == media_.end()) {
                ++missing;
                log << " missing:" << clip.assetVersionId;
                continue;
            }
            if (!std::filesystem::is_regular_file(it->second.path)) {
                ++missing;
                log << " offline:" << clip.assetVersionId;
                continue;
            }
            const auto resource = posixPath(it->second.path);
            if (!hwAccel_.empty()) applyHwAccelEnvironment();
            // Normalize source dimensions, pixel formats and audio to the graph profile.
            const bool playsSound=it->second.hasAudio && (track.kind==TrackKind::Audio || (!clip.linkGroupId && !clip.pictureOnly));
            const bool useProxy=track.kind==TrackKind::Video && !playsSound && it->second.proxy.has_value();
            int soundIndex=-1;
            if (playsSound) {
                auto [entry,fresh]=streams.try_emplace(clip.assetVersionId);
                if (fresh) entry->second=probeAudioStreams(it->second.path);
                soundIndex=streamNumber(entry->second,clip.audio);
                if (soundIndex<0) {
                    ++failed;
                    invalidRoute=true;
                    log<<" missing audio stream:"<<clip.clipId;
                    continue;
                }
            }
            // Audio routing has already probed this source. The ordinary loader
            // opens, analyses and closes the entire movie, then repeats that
            // work at first read. Keep the loader's conversion filters, but
            // defer the one avformat open to the actual listening producer.
            auto suffix=it->second.path.extension().u8string();
            for (auto& c:suffix) if (c>=u8'A' && c<=u8'Z') c+=u8'a'-u8'A';
            // Program previews retain the full picture graph. Reuse the stream
            // probe for PCM cuts too, without reopening one WAV per fragment.
            const bool deferredAudio=(monitoring || (preview && suffix==u8".wav")) &&
                playsSound && track.kind==TrackKind::Audio &&
                (!clip.speed || clip.speed->keys.empty()) &&
                (suffix==u8".mp4" || suffix==u8".wav");
            const auto input=deferredAudio ? "avformat-novalidate:"+resource : resource;
            mlt_producer prod =
#ifdef MANDUO_STILL_IMAGE
                (it->second.kind=="image" || useProxy) ? pictureProducer(profile,it->second.path,it->second.proxy) :
#endif
                mlt_factory_producer(profile, "loader-nogl", input.c_str());
            if (prod && !hwAccel_.empty()) {
                mlt_properties_set(MLT_PRODUCER_PROPERTIES(prod), "hwaccel", hwAccel_.c_str());
            }
            if (!prod) {
                ++failed;
                log << " fail:" << resource;
                continue;
            }
            const bool still=it->second.kind=="image";
            auto* properties=MLT_PRODUCER_PROPERTIES(prod);
            mlt_properties_set_int(properties,"audio_index",soundIndex);
            if (track.kind==TrackKind::Audio)
                mlt_properties_set_int(properties,"video_index",-1);
            const bool hasSpeed = !still && clip.speed && !clip.speed->keys.empty();
            const double uStart = still ? 0.0 : ticksToProjectFrameDouble(clip.sourceStart.pts, clip.sourceStart.timeBase, sequence.frameRate);
            const double uEnd = still ? double(clip.timeline.duration()) : ticksToProjectFrameDouble(clip.sourceEnd.pts, clip.sourceEnd.timeBase, sequence.frameRate);
            std::optional<SpeedMap> clipSpeedMap;
            if (hasSpeed) {
                clipSpeedMap.emplace(clip.speed, uStart, uEnd);
            }
            const auto start = (still || hasSpeed) ? int64_t{0} : ticksToProjectFrame(clip.sourceStart.pts, clip.sourceStart.timeBase, sequence.frameRate);
            const auto end = start + clip.timeline.duration();
            if (start < 0 || end <= start || end - 1 > std::numeric_limits<mlt_position>::max()
                || clip.timeline.begin < position) {
                ++failed;
                log << " invalid-range:" << clip.clipId;
                mlt_producer_close(prod);
                continue;
            }
            if (!hasSpeed && !still && !useProxy && track.kind == TrackKind::Video) {
                auto& source = programSources[resource];
                if (!source) source = std::make_shared<ProgramSource>(it->second.path, hwAccel_);
                const auto& tb = clip.sourceStart.timeBase;
                const Rational origin{mulDivRound(clip.sourceStart.pts, tb.num, 1), tb.den};
                const Rational tick{sequence.frameRate.den, sequence.frameRate.num};
                if (source->slotRate && (source->clock.streamStartPts < 0 || source->irregular ||
                                         source->clock.variable || source->clock.fps != sequence.frameRate ||
                                         origin != Rational{start * tick.num, tick.den})) {
                    auto native = mlt_profile_clone(profile);
                    if (native) {
                        native->frame_rate_num = source->slotRate;
                        native->frame_rate_den = 1;
                    }
                    auto video = native ? source->openVideo(native) : nullptr;
                    if (!video) {
                        if (native) mlt_profile_close(native);
                        mlt_producer_close(prod);
                        ++failed;
                        log << " sample-source-fail:" << clip.clipId;
                        continue;
                    }
                    const bool audio = it->second.hasAudio && !clip.linkGroupId && !clip.pictureOnly;
                    if (audio) mlt_properties_set_int(properties, "video_index", -1);
                    else mlt_producer_close(prod);
                    prod = speedWarpProducer(profile, video, audio ? prod : nullptr, native, source->slotRate,
                        SpeedMap{}, end, true, audio, sequence.frameRate.toDouble(), true,
                        ProgramSampling{source, origin, tick, start});
                    if (!prod) {
                        ++failed;
                        log << " sample-producer-fail:" << clip.clipId;
                        continue;
                    }
                    properties = MLT_PRODUCER_PROPERTIES(prod);
                }
            }
            if (hasSpeed) {
                const bool hasAud = !useProxy && it->second.hasAudio && !(track.kind == TrackKind::Video && (clip.linkGroupId || clip.pictureOnly));
                const bool hasVid = (track.kind == TrackKind::Video);
                mlt_producer videoInner = hasVid ? prod : nullptr;
                mlt_producer audioInner = hasAud ? prod : nullptr;
                mlt_profile videoProfile = nullptr;
                double videoFps = sequence.frameRate.toDouble();
                if (hasVid && !useProxy) {
                    const auto srcInfo = probeLocal(it->second.path, sequence.frameRate);
                    if (srcInfo.video && srcInfo.fps.num > 0 && srcInfo.fps.den > 0 &&
                        srcInfo.fps.num * int64_t(profile->frame_rate_den) != int64_t(profile->frame_rate_num) * srcInfo.fps.den) {
                        videoProfile = mlt_profile_clone(profile);
                        if (videoProfile) {
                            videoProfile->frame_rate_num = static_cast<int>(srcInfo.fps.num);
                            videoProfile->frame_rate_den = static_cast<int>(srcInfo.fps.den);
                            mlt_producer nativeProd = mlt_factory_producer(videoProfile, "loader-nogl", resource.c_str());
                            if (nativeProd) {
                                if (!hwAccel_.empty()) {
                                    mlt_properties_set(MLT_PRODUCER_PROPERTIES(nativeProd), "hwaccel", hwAccel_.c_str());
                                }
                                mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(nativeProd), "audio_index", -1);
                                videoInner = nativeProd;
                                videoFps = srcInfo.fps.toDouble();
                                if (audioInner == prod) {
                                    mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(audioInner), "video_index", -1);
                                } else {
                                    mlt_producer_close(prod);
                                    prod = nullptr;
                                }
                            } else {
                                mlt_profile_close(videoProfile);
                                videoProfile = nullptr;
                            }
                        }
                    }
                }
                if (!videoInner && !audioInner && prod) {
                    mlt_producer_close(prod);
                    prod = nullptr;
                }
                prod = speedWarpProducer(profile, videoInner, audioInner, videoProfile, videoFps,
                                         *clipSpeedMap, clip.timeline.duration(), hasVid, hasAud, sequence.frameRate.toDouble(),
                                         clip.speed ? clip.speed->preservePitch : true);
                if (!prod) {
                    ++failed;
                    log << " warp-fail:" << clip.clipId;
                    continue;
                }
                properties = MLT_PRODUCER_PROPERTIES(prod);
            }
            if (clip.timeline.begin > position)
                mlt_playlist_blank(list, static_cast<mlt_position>(clip.timeline.begin - position - 1));
            const auto in = static_cast<mlt_position>(start);
            const auto out = static_cast<mlt_position>(end - 1);
            if (still || deferredAudio || (useProxy && !hasSpeed)) {
                mlt_properties_set_position(properties,"length",out+1);
                mlt_properties_set(properties,"eof","pause");
                mlt_producer_set_in_and_out(prod,0,out);
            }
            const bool isVideo = track.kind == TrackKind::Video;
            const auto& tr = clip.transform;
            if (!tr.effects.cube.empty()) graphHasCube_ = true;
#ifdef MANDUO_STILL_IMAGE
            // Apply static geometry with the same renderer as keyed geometry. The
            // stock affine filter can return unchanged frames on this MLT build.
            if (isVideo && tr != Transform{}) {
                const auto origin=ticksToProjectFrame(clip.sourceStart.pts,clip.sourceStart.timeBase,sequence.frameRate);
                if (!attachVisual(prod,{tr,double(width),double(height),double(start),double(clip.timeline.duration()),double(origin),clipSpeedMap}))
                    ++failed;
            } else
#endif
            if (isVideo && (tr.scale != 1.0 || tr.rotationDeg != 0.0 || tr.x != 0.0 || tr.y != 0.0)) {
                mlt_filter aff = mlt_factory_filter(profile, "affine", "colour:#00000000");
                if (aff) {
                    const double sc = tr.scale <= 0.01 ? 0.01 : tr.scale;
                    const double tw = static_cast<double>(width) * sc;
                    const double th = static_cast<double>(height) * sc;
                    const double tx = tr.x + (static_cast<double>(width) - tw) / 2.0;
                    const double ty = tr.y + (static_cast<double>(height) - th) / 2.0;
                    char geo[160];
                    std::snprintf(geo, sizeof(geo), "%f %f %f %f 1", tx, ty, tw, th);
                    mlt_properties_set(MLT_FILTER_PROPERTIES(aff), "transition.rect", geo);
                    mlt_properties_set_int(MLT_FILTER_PROPERTIES(aff), "transition.fill", 1);
                    mlt_properties_set_int(MLT_FILTER_PROPERTIES(aff), "transition.distort", 0);
                    mlt_properties_set_double(MLT_FILTER_PROPERTIES(aff), "transition.fix_rotate_z", tr.rotationDeg);
                    mlt_producer_attach(prod, aff);
                    mlt_filter_close(aff);
                    log << " affine:s=" << sc << ",r=" << tr.rotationDeg;
                } else {
                    ++failed;
                    log << " affine-unavailable:" << clip.clipId;
                }
            }
            // Warm the source cache before any channel/gain filter is
            // attached. Do not extend the live, already-mixed sample queue.
            if (monitoring && playsSound && !isVideo && !hasSpeed && warmed<6 &&
                clip.timeline.begin>monitorStart &&
                // PCM has no GOP to seek. Only open an imminent WAV cut
                // before starting, leaving later clips to the mix worker.
                clip.timeline.begin-monitorStart<=(suffix==u8".wav"?1.:20.)*sequence.frameRate.toDouble()) {
                ++warmed;
                mlt_properties_set_int(properties,"mute_on_pause",0);
                mlt_producer_seek(prod,in);
                mlt_frame first=nullptr;
                if (!mlt_service_get_frame(MLT_PRODUCER_SERVICE(prod),&first,0) && first) {
                    void* data=nullptr;
                    mlt_audio_format format=mlt_audio_f32le;
                    int hz=48000,channels=2;
                    int samples=mlt_audio_calculate_frame_samples(float(sequence.frameRate.toDouble()),hz,in);
                    mlt_frame_get_audio(first,&data,&format,&hz,&channels,&samples);
                }
                if (first) mlt_frame_close(first);
                mlt_producer_seek(prod,in);
            }
            if (playsSound && clip.audio.channel!="stereo") {
                auto route=mlt_filter_new();
                if (!route) ++failed;
                else {
                    mlt_properties_set_int(MLT_FILTER_PROPERTIES(route),"side",clip.audio.channel=="right");
                    route->process=[](mlt_filter filter,mlt_frame frame) {
                        mlt_frame_push_audio(frame,filter);
                        mlt_frame_push_audio(frame,reinterpret_cast<void*>(routeChannel));
                        return frame;
                    };
                    if (mlt_producer_attach(prod,route)) ++failed;
                    mlt_filter_close(route);
                }
            }
            const double gain = clip.audio.gainDb + track.gainDb;
            const bool muted = clip.audio.muted || track.muted || (solo && !track.solo);
            const double pan=std::clamp(clip.audio.pan+track.pan,-1.,1.);
            const bool adjustable = liveClipGains && (!isVideo || playsSound);
            if (adjustable || !clip.audio.duck.empty() || !tr.keys.empty() || muted || pan!=0 || gain != 0.0 || clip.audio.fadeInFrames || clip.audio.fadeOutFrames) {
                auto vol = mlt_filter_new();
                if (!vol) ++failed;
                else {
                    auto p = MLT_FILTER_PROPERTIES(vol);
                    if (!adjustable && !tr.keys.empty()) mlt_properties_set_data(p,"automation",new Transform(tr),0,
                        [](void* ptr){delete static_cast<Transform*>(ptr);},nullptr);
                    if (clipSpeedMap) mlt_properties_set_data(p,"speedMap",new SpeedMap(*clipSpeedMap),0,
                        [](void* ptr){delete static_cast<SpeedMap*>(ptr);},nullptr);
                    mlt_properties_set_double(p,"pan",pan);
                    if (!clip.audio.duck.empty()) mlt_properties_set_data(p,"duck",new std::vector<DuckPoint>(clip.audio.duck),0,
                        [](void* ptr){delete static_cast<std::vector<DuckPoint>*>(ptr);},nullptr);
                    const auto amplitude = muted ? 0. : std::pow(10., gain / 20.);
                    if (adjustable) {
                        auto slot = std::make_unique<MonitorGain>();
                        slot->track=track.trackId;
                        if (!findTrack(original,slot->track) && slot->track.ends_with("-transition"))
                            slot->track.resize(slot->track.size()-11);
                        slot->clipDb=clip.audio.gainDb;slot->clipPan=clip.audio.pan;
                        slot->muted=clip.audio.muted;
                        slot->pan.store(float(pan));
                        slot->trackLevel = muted ? 0. : std::pow(10.,track.gainDb/20.);
                        slot->applied = float(amplitude);
                        slot->target.store(slot->applied);
                        if (!tr.keys.empty()) {
                            slot->appliedCurve = std::make_shared<const Transform>(tr);
                            slot->targetCurve.store(slot->appliedCurve);
                        }
                        auto [control, inserted] = clipGains_.emplace(clip.clipId,std::move(slot));
                        if (!inserted) ++failed;
                        mlt_properties_set_data(p,"monitorGain",control->second.get(),0,nullptr,nullptr);
                    } else mlt_properties_set_double(p, "amplitude", amplitude);
                    mlt_properties_set_double(p, "start", double(start));
                    mlt_properties_set_double(p, "lengthFrames", double(clip.timeline.duration()));
                    mlt_properties_set_double(p, "attack", double(clip.audio.fadeInFrames));
                    mlt_properties_set_double(p, "release", double(clip.audio.fadeOutFrames));
                    vol->process = [](mlt_filter filter, mlt_frame frame) {
                        mlt_frame_push_audio(frame, filter);
                        mlt_frame_push_audio(frame, reinterpret_cast<void*>(envelopeAudio));
                        return frame;
                    };
                    if (mlt_producer_attach(prod, vol)) ++failed;
                    mlt_filter_close(vol);
                }
            }
            mlt_playlist_append_io(list, prod, in, out);
            position = clip.timeline.end;
            log << " ok:" << resource << " playtime=" << mlt_producer_get_playtime(prod);
            mlt_producer_close(prod);
            ++produced;
        }
        // Empty tracks stay empty so a black slug cannot cover picture on other tracks.
        return list;
    };

    // Keep a continuous picture and silence at the base of the graph.
    auto* background = mlt_factory_producer(profile, "color", "black");
    if (!background) {
        error_ = "MLT black background unavailable";
        return false;
    }
    for (auto filterName: {"audioconvert","imageconvert"}) {
        auto* filter=mlt_factory_filter(profile,filterName,nullptr);
        if (filter) { mlt_producer_attach(background,filter); mlt_filter_close(filter); }
    }
    if (mlt_multitrack_connect(multi, background, 0) != 0) ++failed;
    int index = 1;
    for (const auto& track : sequence.videoTracks) {
        if (!track.clips.empty()) connectTrack(appendClips(track), index++, track.hidden);
        for (const auto& a:sequence.adjustments) if (a.trackId==track.trackId && a.enabled && !track.hidden) {
#ifdef MANDUO_STILL_IMAGE
            if (!attachVisual(nullptr,{a.transform,double(width),double(height),double(a.begin),double(a.end-a.begin),0.,{}},field))
                ++failed;
#else
            ++failed;
#endif
        }
    }
    for (const auto& track : sequence.audioTracks) {
        if (!track.clips.empty()) connectTrack(appendClips(track), index++, true);
    }
    for (const auto& audio : extraAudio) {
        const auto resource = posixPath(audio);
        mlt_producer prod = mlt_factory_producer(profile, "loader-nogl", resource.c_str());
        if (!prod) continue;
        mlt_playlist list = mlt_playlist_new(profile);
        mlt_playlist_append(list, prod);
        mlt_producer_close(prod);
        connectTrack(list, index++, true);
        ++produced;
    }
    const auto backgroundLength = std::clamp<int64_t>(
        std::max({int64_t{1}, minFrames_, static_cast<int64_t>(playtime)}),
        1, std::numeric_limits<mlt_position>::max());
    mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(background), "length",
                                static_cast<mlt_position>(backgroundLength));
    mlt_producer_set_in_and_out(background, 0, static_cast<mlt_position>(backgroundLength - 1));
    mlt_producer_close(background);
    mlt_tractor_refresh(tractor);
    mlt_service_set_profile(MLT_PRODUCER_SERVICE(mlt_tractor_producer(tractor)), profile);
    if (minFrames_ > 0) {
        auto* prod = mlt_tractor_producer(tractor);
        mlt_properties_set(MLT_PRODUCER_PROPERTIES(prod), "eof", "loop");
        mlt_producer_set_in_and_out(prod, 0, minFrames_ - 1);
    }
    auto* tractorProd = mlt_tractor_producer(tractor);
    // The master sits after all track mixing and before device-only monitor gain.
    if (liveClipGains || sequence.masterGainDb!=0.) {
        auto master=mlt_filter_new();
        if (!master) ++failed;
        else {
            auto props=MLT_FILTER_PROPERTIES(master);
            const double amplitude=std::pow(10.,sequence.masterGainDb/20.);
            mlt_properties_set_double(props,"amplitude",amplitude);
            if (liveClipGains) {
                masterControl_=std::make_unique<MonitorGain>();
                masterControl_->applied=float(amplitude);
                masterControl_->target.store(float(amplitude));
                mlt_properties_set_data(props,"monitorGain",masterControl_.get(),0,nullptr,nullptr);
            }
            master->process=[](mlt_filter f,mlt_frame frame) {
                mlt_frame_push_audio(frame,f);
                mlt_frame_push_audio(frame,reinterpret_cast<void*>(envelopeAudio));
                return frame;
            };
            if (mlt_producer_attach(tractorProd,master)) ++failed;
            mlt_filter_close(master);
        }
    }
    if (!sequence.captions.empty()) {
#ifdef MANDUO_STILL_IMAGE
        if (!attachCaptions(tractorProd,sequence.captions)) ++failed;
#else
        ++failed;
#endif
    }
    log << " | tractorPlaytime=" << mlt_producer_get_playtime(tractorProd)
        << " tracks=" << index << " produced=" << produced << " missing=" << missing
        << " failed=" << failed;
    completeGraph_ = missing == 0 && failed == 0 && produced > 0;
    graphLog_ = log.str();
    if (invalidRoute) {
        error_="原片音流或声道已变化，请重新选择";
        return false;
    }
    if (produced == 0) {
        error_ = "no avformat producers attached: " + graphLog_;
        return false;
    }
    return true;
}

SeekReport Engine::measureSeek(const std::string& label, int count, uint32_t seed, bool hot, int rounds) {
    SeekReport report;
    report.label = label;
    report.hardware = detectHardware();
    report.hot = hot;
    report.count = count;
    if (!tractor_) {
        error_ = "graph not built";
        return report;
    }
    auto* producer = mlt_tractor_producer(reinterpret_cast<mlt_tractor>(tractor_));
    const auto length = std::max<mlt_position>(mlt_producer_get_playtime(producer), 24);
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> dist(0, static_cast<int>(length - 1));
    std::vector<int64_t> frames;
    frames.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) frames.push_back(dist(rng));

    auto* profile = reinterpret_cast<mlt_profile>(profile_);
    auto runRound = [&](std::vector<double>& times) {
        for (auto frame : frames) {
            const auto t0 = std::chrono::steady_clock::now();
            mlt_producer_seek(producer, static_cast<mlt_position>(frame));
            mlt_frame fr = nullptr;
            mlt_service_get_frame(MLT_PRODUCER_SERVICE(producer), &fr, 0);
            if (fr) {
                uint8_t* image = nullptr;
                mlt_image_format fmt = mlt_image_rgb;
                int w = profile ? profile->width : 0;
                int h = profile ? profile->height : 0;
                mlt_frame_get_image(fr, &image, &fmt, &w, &h, 1);
                mlt_frame_close(fr);
            }
            const auto t1 = std::chrono::steady_clock::now();
            times.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
        }
    };

    std::vector<double> times;
    if (hot) {
        std::vector<double> warmup;
        for (int r = 0; r < std::max(1, rounds); ++r) runRound(warmup);
        times.clear();
        runRound(times);
    } else {
        runRound(times);
    }
    report.p50Ms = percentile(times, 50);
    report.p95Ms = percentile(times, 95);
    if (!times.empty()) report.maxMs = *std::max_element(times.begin(), times.end());
    for (size_t i = 0; i < frames.size() && i < times.size(); ++i)
        report.samples.push_back(SeekSample{frames[i], times[i]});
    return report;
}

PlayReport Engine::measurePlayback(const std::string& label, double seconds, int fps) {
    PlayReport report;
    report.label = label;
    report.hardware = detectHardware();
    report.seconds = seconds;
    report.targetFps = fps;
    if (!tractor_) return report;
    auto* producer = mlt_tractor_producer(reinterpret_cast<mlt_tractor>(tractor_));
    auto* profile = reinterpret_cast<mlt_profile>(profile_);
    const int frames = std::max(1, static_cast<int>(std::lround(seconds * fps)));
    const auto frameBudget = std::chrono::duration<double>(1.0 / std::max(1, fps));
    const auto start = std::chrono::steady_clock::now();
    int late = 0;
    double maxAv = 0;
    int64_t audioSamples = 0;
    int frequency = 48000;
    for (int i = 0; i < frames; ++i) {
        const auto deadline = start + frameBudget * (i + 1);
        mlt_producer_seek(producer, i);
        mlt_frame fr = nullptr;
        mlt_service_get_frame(MLT_PRODUCER_SERVICE(producer), &fr, 0);
        if (fr) {
            uint8_t* image = nullptr;
            mlt_image_format fmt = mlt_image_rgb;
            int w = profile ? profile->width : 0;
            int h = profile ? profile->height : 0;
            mlt_frame_get_image(fr, &image, &fmt, &w, &h, 1);
            void* audio = nullptr;
            mlt_audio_format afmt = mlt_audio_s16;
            int channels = 2, samples = 0;
            mlt_frame_get_audio(fr, &audio, &afmt, &frequency, &channels, &samples);
            if (audio && samples > 0) audioSamples += samples;
            const double videoSec = static_cast<double>(i + 1) / std::max(1, fps);
            const double audioSec = frequency > 0 ? static_cast<double>(audioSamples) / frequency : 0;
            maxAv = std::max(maxAv, std::abs(audioSec - videoSec) * fps);
            mlt_frame_close(fr);
        }
        const auto now = std::chrono::steady_clock::now();
        if (now > deadline) late++;
        else std::this_thread::sleep_until(deadline);
        report.framesPulled++;
    }
    report.lateFrames = late;
    report.dropPercent = 100.0 * late / std::max(1, frames);
    report.avErrorFrames = maxAv;
    harvestHwFlag();
    report.usedHardwareDecode = usedHardwareDecode_ && !hwAccel_.empty();
    report.hwAccelRequested = hwAccel_;
    report.hwDecodePixFmt = hwPixFmt_;
    report.hwDecodeEvidence = hwEvidence_;
    return report;
}

std::vector<std::string> Engine::deliveryCodecs() {
    std::vector<std::string> supported;
    const auto usable=[](const char* name,AVPixelFormat format) {
        auto codec=avcodec_find_encoder_by_name(name);
        if (!codec) return false;
        auto context=avcodec_alloc_context3(codec);
        if (!context) return false;
        context->width=640;context->height=360;
        context->time_base={1,25};context->framerate={25,1};
        context->pix_fmt=format;context->thread_count=1;
        AVDictionary* opts=nullptr;
        if (std::string_view(name)=="hevc_mf") av_dict_set(&opts,"hw_encoding","1",0);
        const bool result=avcodec_open2(context,codec,&opts)>=0;
        av_dict_free(&opts);
        avcodec_free_context(&context);
        return result;
    };
    if (avcodec_find_encoder_by_name("aac")) {
        if (usable("libx264",AV_PIX_FMT_YUV420P)) supported.emplace_back("h264");
        if (usable("hevc_nvenc",AV_PIX_FMT_YUV420P) || usable("hevc_qsv",AV_PIX_FMT_NV12) ||
            usable("hevc_mf",AV_PIX_FMT_NV12) || usable("libx265",AV_PIX_FMT_YUV420P))
            supported.emplace_back("hevc");
    }
    if (avcodec_find_encoder_by_name("pcm_s16le") && usable("prores_ks",AV_PIX_FMT_YUV422P10LE))
        supported.emplace_back("prores");
    return supported;
}

MixdownReport Engine::exportMixdownWav(const std::filesystem::path& outputWav, int64_t beginFrame, int64_t endFrame,
                                        const std::atomic_bool* cancel,
                                        const std::function<void(int64_t doneSamples, int64_t totalSamples)>& progress) {
    MixdownReport report;
    if (!tractor_ || !profile_ || !completeGraph_) {
        report.code = "graph_incomplete";
        report.message = "混音图缺少可用素材或音流";
        return report;
    }
    if (outputWav.empty() || beginFrame < 0 || endFrame <= beginFrame) {
        report.code = "invalid_range";
        report.message = "混音区间无效";
        return report;
    }
    constexpr int hz = 16000;
    constexpr int chOut = 1;
    auto* profile = reinterpret_cast<mlt_profile>(profile_);
    const int64_t total = mulDivRound(endFrame - beginFrame, int64_t(hz) * profile->frame_rate_den, profile->frame_rate_num);
    if (total <= 0 || total > static_cast<int64_t>((UINT32_MAX - 36) / (chOut * 2))) {
        report.code = "riff_limit_exceeded";
        report.message = "混音时长超出单个 WAV 文件上限";
        return report;
    }
    std::error_code ec;
    const auto parent = std::filesystem::absolute(outputWav).parent_path();
    std::filesystem::create_directories(parent, ec);
    const auto space = std::filesystem::space(parent, ec);
    const uint64_t neededBytes = static_cast<uint64_t>(44 + total * 2);
    if (!ec && space.available < neededBytes + 4096) {
        report.code = "disk_full";
        report.message = "磁盘空间不足，无法写入混音临时文件";
        return report;
    }

    std::ofstream stream(outputWav, std::ios::binary | std::ios::trunc);
    if (!stream) {
        report.code = "io_error";
        report.message = "无法创建混音临时文件";
        return report;
    }
    auto cleanupFile = [&] {
        stream.close();
        std::error_code rmEc;
        std::filesystem::remove(outputWav, rmEc);
    };
    auto put = [&](uint32_t n, int bytes = 4) {
        for (int i = 0; i < bytes; ++i) stream.put(static_cast<char>((n >> (8 * i)) & 255));
    };
    stream.write("RIFF", 4); put(static_cast<uint32_t>(36 + total * 2));
    stream.write("WAVEfmt ", 8); put(16); put(1, 2); put(chOut, 2); put(hz);
    put(hz * chOut * 2); put(chOut * 2, 2); put(16, 2);
    stream.write("data", 4); put(static_cast<uint32_t>(total * 2));

    int64_t written = 0;
    double preSumSq = 0.0;
    double postSumSq = 0.0;
    int64_t preCount = 0;
    int maxSourceCh = 0;
    double prePeak = 0.0;
    double postPeak = 0.0;
    std::vector<int16_t> outBuf;

    for (int64_t i = beginFrame; i < endFrame && stream; ++i) {
        if (cancel && cancel->load()) {
            cleanupFile();
            report.code = "cancelled";
            report.message = "已取消混音";
            return report;
        }
        int rate = 0, channels = 0;
        std::vector<int16_t> pcm;
        if (!getAudioS16(i, rate, channels, pcm, hz) || rate != hz || channels < 1 || pcm.empty()) {
            cleanupFile();
            report.code = "audio_decode_failed";
            report.message = "音频解码失败";
            return report;
        }
        maxSourceCh = std::max(maxSourceCh, channels);
        const int64_t limit = mulDivRound(i - beginFrame + 1, int64_t(hz) * profile->frame_rate_den, profile->frame_rate_num);
        const int64_t n = limit - written;
        const int64_t availFrames = static_cast<int64_t>(pcm.size() / channels);
        if (std::abs(availFrames - n) > 2) {
            cleanupFile();
            report.code = "invalid_audio_duration";
            report.message = "混音帧采样长度异常";
            return report;
        }
        outBuf.resize(static_cast<size_t>(std::max<int64_t>(0, n)));
        for (int64_t k = 0; k < n; ++k) {
            const int64_t base = std::min<int64_t>(k, availFrames - 1) * channels;
            int32_t acc = 0;
            for (int c = 0; c < channels; ++c) {
                const int s = pcm[static_cast<size_t>(base + c)];
                const double norm = std::abs(s) / 32768.0;
                if (norm > prePeak) prePeak = norm;
                preSumSq += norm * norm;
                ++preCount;
                acc += s;
            }
            const int32_t mono = std::clamp<int32_t>(acc / channels, -32768, 32767);
            const double mn = std::abs(mono) / 32768.0;
            if (mn > postPeak) postPeak = mn;
            postSumSq += mn * mn;
            outBuf[static_cast<size_t>(k)] = static_cast<int16_t>(mono);
        }
        if (!outBuf.empty()) {
            stream.write(reinterpret_cast<const char*>(outBuf.data()), static_cast<std::streamsize>(outBuf.size() * 2));
        }
        written = limit;
        if (progress && ((i - beginFrame) % 10 == 0 || i + 1 == endFrame)) {
            progress(written, total);
        }
    }
    stream.close();
    std::error_code szEc;
    const uint64_t actualBytes = std::filesystem::file_size(outputWav, szEc);
    if (!stream || written != total || szEc || actualBytes != neededBytes) {
        std::error_code rmEc;
        std::filesystem::remove(outputWav, rmEc);
        report.code = "incomplete_wav";
        report.message = "混音 WAV 长度校验失败";
        return report;
    }

    report.ok = true;
    report.code = "ok";
    report.fileBytes = actualBytes;
    report.metrics.totalSamples = written;
    report.metrics.sourceChannels = maxSourceCh;
    report.metrics.prePeak = prePeak;
    report.metrics.postPeak = postPeak;
    report.metrics.preRms = preCount > 0 ? std::sqrt(preSumSq / double(preCount)) : 0.0;
    report.metrics.postRms = written > 0 ? std::sqrt(postSumSq / double(written)) : 0.0;
    report.metrics.digitalSilence = postPeak == 0.0;
    report.metrics.suspectedPhaseCancel = (maxSourceCh >= 2 && report.metrics.preRms > 1e-3 && report.metrics.postRms < report.metrics.preRms * 0.15);
    return report;
}

ExportReport Engine::exportRange(const std::filesystem::path& output, int64_t beginFrame, int64_t endFrame, int fps,const EncodeSettings& settings) {
    ExportReport report;
    const auto hz=settings.rate;
    const auto ch=settings.channels;
    if ((hz!=44100 && hz!=48000) || (ch!=1 && ch!=2) || settings.kbps<0 || settings.kbps>200000) {
        report.notes="unsupported output settings";return report;
    }
    int previous=-1;
    auto notify=[&](int64_t n) {
        if (!settings.progress || endFrame<=beginFrame) return;
        const int percent=int(std::clamp<int64_t>(n*100/(endFrame-beginFrame),0,99));
        if (percent>previous) settings.progress(previous=percent);
    };
    report.outputPath = pathToUtf8(output);
    if (!tractor_ || !profile_ || !completeGraph_) {
        report.notes = "graph is missing media or a required effect";
        return report;
    }
    if (output.empty() || beginFrame<0 || endFrame<=beginFrame ||
        (std::filesystem::exists(output) && !std::filesystem::is_regular_file(output))) {
        report.notes = "invalid export destination or range";
        return report;
    }
    for (const auto& [id, input] : media_) {
        std::error_code ec;
        if (std::filesystem::equivalent(input.path,output,ec)) {
            report.notes = "export would overwrite the source";
            return report;
        }
    }
    auto parent = std::filesystem::absolute(output).parent_path();
    std::filesystem::create_directories(parent);
    // A fresh directory on the destination volume keeps failed and partial
    // encodes away from existing files, including CLI exports.
    auto stage = parent / (".manduo-export-" + std::to_string(std::random_device{}()));
    if (!std::filesystem::create_directory(stage)) {
        report.notes = "cannot reserve temporary export directory";
        return report;
    }
    struct StagedOutput {
        std::filesystem::path path;
        ~StagedOutput() {
            std::error_code ec;
            std::filesystem::remove(path,ec);
            std::filesystem::remove(path.parent_path(),ec);
        }
    } staged{stage / output.filename()};
    auto* profile = reinterpret_cast<mlt_profile>(profile_);
    auto ext=output.extension().string();
    for (char& c:ext) if (c>='A' && c<='Z') c+='a'-'A';
    const bool prores=settings.codec=="prores",hevc=settings.codec=="hevc";
    if ((prores && (ext!=".mov" || settings.kbps)) ||
        (!prores && ext!=".mp4" && ext!=".png" && ext!=".wav") ||
        (hevc && ext!=".mp4") || (!hevc && !prores && settings.codec!="h264")) {
        report.notes="unsupported codec or container for requested settings";return report;
    }
    int kbps=settings.kbps;
    if (!kbps && !prores && ext==".mp4" && media_.size()==1) {
        const auto src=probeLocal(media_.begin()->second.path,{profile->frame_rate_num,profile->frame_rate_den});
        if (src.video && src.width==profile->width && src.height==profile->height &&
            src.fps==Rational{profile->frame_rate_num,profile->frame_rate_den} && src.streamBitRate>0)
            kbps=int(std::clamp<int64_t>((src.streamBitRate+500)/1000,1,200000));
    }
    std::error_code diskError;
    const auto space=std::filesystem::space(parent,diskError);
    const double seconds=double(endFrame-beginFrame)*profile->frame_rate_den/profile->frame_rate_num;
    const double bytes=ext==".png"?0:seconds*(ext==".wav"?hz*ch*2.0:prores?
        profile->width*double(profile->height)*profile->frame_rate_num/profile->frame_rate_den*0.25+hz*ch*2:
        (kbps+128)*125.);
    if (!diskError && space.available<bytes) {report.notes="insufficient disk space";return report;}
    if (ext==".wav" || ext==".png") {
        std::error_code ec;
        if (ext==".png") {
#ifdef MANDUO_STILL_IMAGE
            std::vector<uint8_t> pixels;
            int w{},h{};
            if (!getFrameRgb(beginFrame,w,h,pixels) || w<=0 || h<=0) { report.notes="frame unavailable";return report; }
            const auto path=QString::fromStdString(pathToUtf8(staged.path));
            if (!QImage(pixels.data(),w,h,3*w,QImage::Format_RGB888).save(path,"PNG") ||
                QImage(path).size()!=QSize(w,h)) { report.notes="frame validation failed"; return report; }
            report.width=w;
            report.height=h;
#else
            report.notes="still image module unavailable";
            return report;
#endif
        } else {
            const auto count=mulDivRound(endFrame-beginFrame,int64_t(hz)*profile->frame_rate_den,profile->frame_rate_num);
            if (count<=0 || count>(UINT32_MAX-36)/(ch*2)) {report.notes="WAV exceeds RIFF size";return report;}
            std::ofstream stream(staged.path,std::ios::binary);
            auto put=[&](uint32_t n,int bytes=4){for (int i=0;i<bytes;++i) stream.put(char((n>>(8*i))&255));};
            stream.write("RIFF",4);put(uint32_t(36+count*ch*2));stream.write("WAVEfmt ",8);
            put(16);put(1,2);put(ch,2);put(hz);put(hz*ch*2);put(ch*2,2);put(16,2);
            stream.write("data",4);put(uint32_t(count*ch*2));
            int64_t written=0;
            for (int64_t i=beginFrame; i<endFrame && stream; ++i) {
                int rate{},channels{};
                std::vector<int16_t> pcm;
                if (!getAudioS16(i,rate,channels,pcm,hz) || rate!=hz || channels<1 || pcm.empty()) {
                    report.notes="audio decode failed"; return report;
                }
                const auto limit=mulDivRound(i-beginFrame+1,int64_t(hz)*profile->frame_rate_den,profile->frame_rate_num);
                const auto n=limit-written;
                if (std::abs(int64_t(pcm.size()/channels)-n)>1) {report.notes="invalid audio frame duration";return report;}
                for (int64_t k=0;k<n;++k) {
                    const auto base=std::min<int64_t>(k,pcm.size()/channels-1)*channels;
                    const int l=pcm[base],r=pcm[base+std::min(channels-1,1)];
                    if (ch==1) put(uint16_t((l+r)/2),2);
                    else {put(uint16_t(l),2);put(uint16_t(r),2);}
                }
                notify(i+1-beginFrame);
                written=limit;
            }
            stream.close();
            if (!stream || written!=count || std::filesystem::file_size(staged.path,ec)!=uint64_t(44+count*ch*2) || ec) {
                report.notes="incomplete WAV";return report;
            }
            report.sampleRate=hz;
        }
        std::filesystem::rename(staged.path,output,ec);
        if (ec) {report.notes="destination in use";return report;}
        report.frameCount=ext==".png"?1:int(endFrame-beginFrame);
        return report;
    }
    const auto target = posixPath(staged.path);
    const int hwThreads = static_cast<int>(std::thread::hardware_concurrency());
    const int renderThreads = std::clamp(hwThreads > 0 ? hwThreads / 2 : 2, 2, 4);
    std::vector<std::string> rawCandidates;
    if (prores) {
        rawCandidates={"prores_ks"};
    } else if (hevc) {
        if (settings.hwAccel=="auto") rawCandidates={"hevc_nvenc","hevc_qsv","hevc_mf","libx265"};
        else if (settings.hwAccel=="off") rawCandidates={"libx265"};
        else if (settings.hwAccel=="nvenc" || settings.hwAccel=="qsv" || settings.hwAccel=="mf")
            rawCandidates={"hevc_"+settings.hwAccel};
    } else if (settings.hwAccel == "auto") {
        rawCandidates = {"h264_nvenc", "h264_qsv", "h264_mf", "libx264"};
    } else if (settings.hwAccel == "nvenc") {
        rawCandidates = {"h264_nvenc", "libx264"};
    } else if (settings.hwAccel == "qsv") {
        rawCandidates = {"h264_qsv", "libx264"};
    } else if (settings.hwAccel == "mf") {
        rawCandidates = {"h264_mf", "libx264"};
    } else {
        rawCandidates = {"libx264"};
    }
    std::vector<std::string> codecCandidates;
    for (const auto& c : rawCandidates) {
        if (avcodec_find_encoder_by_name(c.c_str()) != nullptr) {
            codecCandidates.push_back(c);
        }
    }
    const char* audioCodec=prores?"pcm_s16le":"aac";
    if (codecCandidates.empty() || !avcodec_find_encoder_by_name(audioCodec)) {
        report.notes="encoder unavailable: "+settings.codec+" / "+audioCodec;return report;
    }
    auto* baseProducer = mlt_tractor_producer(reinterpret_cast<mlt_tractor>(tractor_));
    std::string usedCodec;
    std::string lastFailure;
    for (size_t ci = 0; ci < codecCandidates.size(); ++ci) {
        const std::string& vcodec = codecCandidates[ci];
        const bool isLast = (ci + 1 == codecCandidates.size());
        std::error_code rmEc;
        std::filesystem::remove(staged.path, rmEc);
        mlt_consumer consumer = mlt_factory_consumer(profile, "avformat", nullptr);
        if (!consumer) {
            lastFailure = "avformat consumer unavailable";
            if (isLast) { report.notes = lastFailure; return report; }
            continue;
        }
        mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "target", target.c_str());
        mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "vcodec", vcodec.c_str());
        // Pass graded RGB directly to the encoder conversion. The default packed
        // YUV422 intermediate rounds and subsamples chroma before H.264's 4:2:0.
        if (graphHasCube_ && !prores && !hevc)
            mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "mlt_image_format", "rgba");
        if (prores) {
            mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "pix_fmt", "yuv422p10le");
            mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "vprofile", "2");
        } else if (vcodec == "h264_nvenc" || vcodec=="hevc_nvenc") {
            mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "preset", "p4");
            mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "bf", "0");
            mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "pix_fmt", "yuv420p");
        } else if (vcodec == "h264_qsv" || vcodec=="hevc_qsv") {
            mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "pix_fmt", "nv12");
        } else if (vcodec == "h264_mf" || vcodec=="hevc_mf") {
            mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "hw_encoding", "1");
            mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "pix_fmt", "nv12");
        }
        mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "acodec", audioCodec);
        if (!prores) mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "mlt_audio_format", "f32le");
        mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "sample_fmt", prores?"s16":"fltp");
        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(consumer), "real_time", 0);
        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(consumer), "threads", renderThreads);
        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(consumer), "terminate_on_pause", 1);
        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(consumer), "width", profile->width);
        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(consumer), "height", profile->height);
        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(consumer), "frequency", hz);
        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(consumer), "channels", ch);
        if (kbps > 0) {
            auto kb = std::to_string(kbps) + "k";
            mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "vb", kb.c_str());
        }
        // A cut has a zero-based consumer clock. Applying the source offset a
        // second time at the consumer discards the leading frames.
        auto cut = mlt_producer_cut(baseProducer, mlt_position(beginFrame), mlt_position(endFrame - 1));
        if (!cut) { mlt_consumer_close(consumer); report.notes = "cannot prepare range"; return report; }
        struct CutGuard { mlt_producer p; ~CutGuard() { mlt_producer_close(p); } } cutGuard{cut};
        auto* producer = cut;
        auto padding = prores?nullptr:mlt_filter_new();
        if (!prores && !padding) { mlt_consumer_close(consumer); report.notes = "AAC padding unavailable"; return report; }
        if (padding) {
        mlt_properties_set_int(MLT_FILTER_PROPERTIES(padding), "remaining", int(endFrame - beginFrame));
        padding->process = [](mlt_filter filter, mlt_frame frame) {
            mlt_frame_push_audio(frame, filter);
            mlt_frame_push_audio(frame, reinterpret_cast<void*>(padAacTail));
            return frame;
        };
        if (mlt_producer_attach(producer, padding)) {
            mlt_filter_close(padding);
            mlt_consumer_close(consumer);
            report.notes = "cannot attach AAC padding";
            return report;
        }
        }
        struct PaddingGuard {
            mlt_producer producer;
            mlt_filter filter;
            ~PaddingGuard() { if (filter) { mlt_producer_detach(producer, filter); mlt_filter_close(filter); } }
        } paddingGuard{producer, padding};
        mlt_properties_set(MLT_PRODUCER_PROPERTIES(producer), "eof", "pause");
        mlt_producer_seek(producer, 0);
        mlt_properties_set_position(MLT_CONSUMER_PROPERTIES(consumer), "in", 0);
        mlt_properties_set_position(MLT_CONSUMER_PROPERTIES(consumer), "out", mlt_position(endFrame - beginFrame - 1));
        if (mlt_consumer_connect(consumer, MLT_PRODUCER_SERVICE(producer)) || mlt_consumer_start(consumer)) {
            mlt_consumer_close(consumer);
            lastFailure = "cannot start encoder (" + vcodec + ")";
            if (isLast) { report.notes = lastFailure; return report; }
            continue;
        }
        const auto startClock = std::chrono::steady_clock::now();
        const auto exportDeadline = startClock
            + std::chrono::seconds(static_cast<long long>(std::max<int64_t>(300, (endFrame - beginFrame) * 10 / std::max(1, fps) + 180)));
        auto lastProgressClock = startClock;
        mlt_position lastPos = -1;
        bool timedOut = false;
        bool stalled = false;
        try {
            while (!mlt_consumer_is_stopped(consumer)) {
                const auto pos = mlt_consumer_position(consumer);
                notify(pos);
                const auto now = std::chrono::steady_clock::now();
                if (pos != lastPos) {
                    lastPos = pos;
                    lastProgressClock = now;
                }
                if (now - lastProgressClock > std::chrono::seconds(120)) {
                    mlt_consumer_stop(consumer);
                    stalled = true;
                    break;
                }
                if (now > exportDeadline) {
                    mlt_consumer_stop(consumer);
                    timedOut = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        } catch (...) {
            mlt_consumer_stop(consumer);
            mlt_consumer_close(consumer);
            throw;
        }
        mlt_consumer_close(consumer);
        if (stalled) {
            report.notes = "export stalled with no frame progress for 120s";
            return report;
        }
        if (timedOut) {
            report.notes = "export exceeded maximum wall-clock deadline";
            return report;
        }
        std::error_code szEc;
        if (std::filesystem::file_size(staged.path, szEc) < 1024 || szEc) {
            lastFailure = "MLT did not write a complete output file (" + vcodec + ")";
            if (isLast) { report.notes = lastFailure; return report; }
            continue;
        }
        // avformat can substitute its container defaults when the selected encoder fails.
        // Reject a substitution before either the queued or the direct export is published.
        AVFormatContext* fmt=nullptr;
        bool gotVideo=false,gotAudio=false;
        if (avformat_open_input(&fmt,target.c_str(),nullptr,nullptr)>=0 && avformat_find_stream_info(fmt,nullptr)>=0) {
            for (unsigned j=0;j<fmt->nb_streams;++j) {
                const auto st=fmt->streams[j];
                const auto par=st->codecpar;
                if (par->codec_type==AVMEDIA_TYPE_VIDEO)
                    gotVideo=par->codec_id==(prores?AV_CODEC_ID_PRORES:hevc?AV_CODEC_ID_HEVC:AV_CODEC_ID_H264)
                        && par->width==profile->width && par->height==profile->height
                        && st->nb_frames==endFrame-beginFrame
                        && int64_t(st->avg_frame_rate.num)*profile->frame_rate_den==int64_t(st->avg_frame_rate.den)*profile->frame_rate_num
                        && (!prores || (par->format==AV_PIX_FMT_YUV422P10LE && par->profile==AV_PROFILE_PRORES_STANDARD));
                if (par->codec_type==AVMEDIA_TYPE_AUDIO)
                    gotAudio=par->codec_id==(prores?AV_CODEC_ID_PCM_S16LE:AV_CODEC_ID_AAC)
                        && par->sample_rate==hz && par->ch_layout.nb_channels==ch;
            }
        }
        avformat_close_input(&fmt);
        if (!gotVideo || !gotAudio) {
            lastFailure="encoded streams do not match requested codec, clock or channels ("+vcodec+")";
            if (isLast) { report.notes=lastFailure; return report; }
            continue;
        }
        // AAC padding can extend the container by a fraction of one frame.
        auto* check = mlt_factory_producer(profile, "avformat", target.c_str());
        if (!check) {
            lastFailure = "encoded file cannot be opened (" + vcodec + ")";
            if (isLast) { report.notes = lastFailure; return report; }
            continue;
        }
        mlt_producer_probe(check);
        auto meta = MLT_PRODUCER_PROPERTIES(check);
        const auto length = mlt_producer_get_length(check);
        const auto expected = endFrame - beginFrame;
        bool valid = length >= expected && length <= expected + 1 &&
            mlt_properties_get_int(meta, "video_index") >= 0 && mlt_properties_get_int(meta, "audio_index") >= 0;
        if (valid) {
            mlt_producer_seek(check, static_cast<mlt_position>(expected - 1));
            mlt_frame last = nullptr;
            mlt_service_get_frame(MLT_PRODUCER_SERVICE(check), &last, 0);
            uint8_t* bytes = nullptr;
            mlt_image_format format = mlt_image_none;
            int w = 0, h = 0;
            valid = last && !mlt_frame_is_test_card(last) &&
                    !mlt_frame_get_image(last, &bytes, &format, &w, &h, 0) && bytes &&
                    w == profile->width && h == profile->height;
            if (last) mlt_frame_close(last);
        }
        mlt_producer_close(check);
        if (!valid) {
            lastFailure = "encoded file failed stream, duration or final frame validation (" + vcodec + ")";
            if (isLast) { report.notes = lastFailure; return report; }
            continue;
        }
        usedCodec = vcodec;
        break;
    }
    harvestHwFlag();
    report.videoCodecUsed = usedCodec;
    report.usedHardwareEncode = usedCodec.starts_with("h264_") || usedCodec.starts_with("hevc_");
    report.usedHardwareDecode = usedHardwareDecode_;
    const auto expected = endFrame - beginFrame;
    std::error_code fileError;
    report.width = profile->width;
    report.height = profile->height;
    std::filesystem::rename(staged.path,output,fileError);
    if (fileError) {
        report.notes = "cannot replace destination; close it or choose a different file";
        return report;
    }
    report.frameCount = static_cast<int>(expected);
    report.sampleRate = hz;
    report.notes = "exported via MLT avformat; frame-id and pulse comparison is done by the Python checker";
    return report;
}

void Engine::setMinFrames(int64_t frames) { minFrames_ = frames; }

static bool readRgb(mlt_frame frame, mlt_profile profile, int& width, int& height,
                    std::vector<uint8_t>& rgb, SwsContext*& scaler, int maxW, int maxH) {
    if (!mlt_frame_has_convert_image(frame)) {
        if (const auto converter = mlt_factory_filter(profile, "imageconvert", nullptr)) {
            mlt_filter_process(converter, frame);
            mlt_filter_close(converter);
        }
    }
    uint8_t* image = nullptr;
    auto format = mlt_image_rgb;
    if (mlt_frame_get_image(frame, &image, &format, &width, &height, 0) != 0
        || !image || width <= 0 || height <= 0 || format != mlt_image_rgb) return false;

    const auto bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 3;
    int bufferedBytes = 0;
    const auto stored = mlt_properties_get_data(MLT_FRAME_PROPERTIES(frame), "image", &bufferedBytes);
    if (stored == image && bufferedBytes > 0 && static_cast<size_t>(bufferedBytes) < bytes) return false;
    // Keep the composed frame alive until scaling finishes. Only the bounded
    // preview crosses the MLT frame boundary, without a full-size staging copy.
    if ((maxW<=0 || width<=maxW) && (maxH<=0 || height<=maxH)) {
        rgb.assign(image,image+bytes);
        return true;
    }
    const double ratio=std::min(maxW>0 ? double(maxW)/width : 1., maxH>0 ? double(maxH)/height : 1.);
    const int tw=std::max(2,int(width*ratio)&~1), th=std::max(2,int(height*ratio)&~1);
    scaler=sws_getCachedContext(scaler,width,height,AV_PIX_FMT_RGB24,tw,th,AV_PIX_FMT_RGB24,
                                SWS_BILINEAR,nullptr,nullptr,nullptr);
    if (!scaler) return false;
    rgb.resize(size_t(tw)*th*3);
    const uint8_t* src[4]={image};
    uint8_t* dst[4]={rgb.data()};
    const int inStride[4]={width*3}, outStride[4]={tw*3};
    if (sws_scale(scaler,src,inStride,0,height,dst,outStride)!=th) return false;
    width=tw;
    height=th;
    return true;
}

#ifdef MANDUO_STILL_IMAGE
bool TransformLayers::prepare(Sequence picture,const MediaInputs& paths,int frame,const Id& selected,int viewportPixels) {
    // Use the same per-track producers and filters as the program monitor,
    // including proxies, speed maps and grading. Only the selected geometry
    // moves to the scene graph; decode each visible layer just once.
    picture.audioTracks.clear();
    const auto captions=std::move(picture.captions);
    picture.captions.clear();
    QColor background;
    int count=0, focus=-1;
    for (auto& track:picture.videoTracks) {
        std::erase_if(track.clips,[&](const auto& clip) {
            return track.hidden || !clip.enabled || frame<clip.timeline.begin || frame>=clip.timeline.end;
        });
        if (track.clips.empty()) continue;
        ++count;
        auto& clip=track.clips.front();
        if (clip.clipId!=selected) continue;
        focus=count;
        auto& t=clip.transform;
        if (!t.background.empty()) background=QColor(QString::fromStdString(t.background));
        t.background.clear();
        t.scale=1;
        t.x=t.y=t.rotationDeg=0;
        t.mirror=t.flip=t.fill=false;
        for (auto& key:t.keys) {
            key.scale=1;
            key.x=key.y=key.rotationDeg=0;
        }
    }
    if (focus<1) return false;
    Engine decoder;
    decoder.setMediaInputs(paths);
    if (!decoder.buildGraph(picture)) return false;
    const auto profile=static_cast<mlt_profile>(decoder.profile_);
    // Decode with the original profile and limit the three persistent
    // textures. Allow 2x headroom for resizing without another decode.
    const int limit=2*std::clamp(viewportPixels,960,2048);
    const QSize native(profile->width,profile->height);
    const auto size=std::max(native.width(),native.height())>limit ?
        native.scaled(limit,limit,Qt::KeepAspectRatio) : native;
    below=QImage(size,QImage::Format_ARGB32_Premultiplied);
    if (below.isNull()) return false;
    below.fill(Qt::black);
    auto ensureAbove=[&] {
        if (above.isNull()) {
            above=QImage(size,QImage::Format_ARGB32_Premultiplied);
            above.fill(Qt::transparent);
        }
        return !above.isNull();
    };
    for (int i=1;i<=count;++i) {
        auto track=mlt_tractor_get_track(static_cast<mlt_tractor>(decoder.tractor_),i);
        if (!track) return false;
        mlt_producer_seek(track,frame);
        mlt_frame raw=nullptr;
        mlt_service_get_frame(MLT_PRODUCER_SERVICE(track),&raw,0);
        if (!raw) return false;
        std::unique_ptr<std::remove_pointer_t<mlt_frame>,decltype(&mlt_frame_close)> owner(raw,mlt_frame_close);
        if (!mlt_frame_has_convert_image(raw)) {
            if (auto filter=mlt_factory_filter(profile,"imageconvert",nullptr)) {
                mlt_filter_process(filter,raw);
                mlt_filter_close(filter);
            }
        }
        int w=native.width(),h=native.height();
        uint8_t* data=nullptr;
        auto format=mlt_image_rgba;
        if (mlt_frame_get_image(raw,&data,&format,&w,&h,0) || !data || format!=mlt_image_rgba || w<=0 || h<=0)
            return false;
        int bytes=0;
        const auto stored=mlt_properties_get_data(MLT_FRAME_PROPERTIES(raw),"image",&bytes);
        if (stored==data && bytes>0 && qint64(w)*h*4>bytes) return false;
        const QImage layer(data,w,h,w*4,QImage::Format_RGBA8888);
        if (i==focus) {
            if (background.isValid()) QPainter(&below).fillRect(below.rect(),background);
            const auto sampled=std::max(w,h)>limit ?
                layer.scaled(limit,limit,Qt::KeepAspectRatio,Qt::SmoothTransformation) : layer;
            subject=sampled.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        } else {
            if (i>focus && !ensureAbove()) return false;
            QPainter painter(i<focus?&below:&above);
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            painter.drawImage(below.rect(),layer);
        }
    }
    if (std::any_of(captions.begin(),captions.end(),[frame](const auto& c) {
            return c.visible && frame>=c.begin && frame<c.end;
        }) && (!ensureAbove() || drawCaptions(above,captions,frame))) return false;
    return !subject.isNull();
}
#endif

bool Engine::getFrameRgb(int64_t frame, int& width, int& height, std::vector<uint8_t>& rgb,
                         int maxDimension) {
    if (preview_ && maxDimension==preview_->limit && frame>=0 && frame<preview_->end)
        return preview_->take(frame,width,height,rgb);
    stopPreview();
    return renderFrameRgb(frame,width,height,rgb,maxDimension);
}

bool Engine::renderFrameRgb(int64_t frame, int& width, int& height, std::vector<uint8_t>& rgb,
                            int maxDimension) {
    if (!tractor_) return false;
    auto* producer = mlt_tractor_producer(reinterpret_cast<mlt_tractor>(tractor_));
    if (frame < 0 || frame >= mlt_producer_get_playtime(producer)) return false;
    auto* profile = reinterpret_cast<mlt_profile>(profile_);
    mlt_producer_seek(producer, static_cast<mlt_position>(frame));
    mlt_frame fr = nullptr;
    mlt_service_get_frame(MLT_PRODUCER_SERVICE(producer), &fr, 0);
    if (!fr) return false;
    // Always render at native profile resolution so MLT composite/affine transitions
    // compute geometry against profile->width x profile->height without offset/cropping.
    width = profile ? profile->width : 0;
    height = profile ? profile->height : 0;
    const bool ok = readRgb(fr,profile,width,height,rgb,previewScaler_,maxDimension,maxDimension);
    mlt_frame_close(fr);
    return ok;
}

bool Engine::prepareSource(int width,int height,Rational rate) {
    if (!ok_ || profile_ || tractor_ || width<=0 || height<=0 || rate.num<=0 || rate.den<=0) return false;
    profile_=makeProfile(width,height,int(rate.num),int(rate.den));
    return profile_!=nullptr;
}

bool Engine::getMediaFrameRgb(const std::filesystem::path& media, int64_t frame, int& width, int& height, std::vector<uint8_t>& rgb,
                              int maxW, int maxH, Rational rate, bool randomAccess, bool gradedPreview) {
#ifdef MANDUO_STILL_IMAGE
    const auto suffix=QString::fromStdString(media.extension().string()).toLower();
    if (suffix==".png" || suffix==".jpeg" || suffix==".jpg") {
        auto image=loadStill(media);
        if (image.isNull()) return false;
        if (maxW>0 && maxH>0) image=image.scaled(maxW,maxH,Qt::KeepAspectRatio,Qt::SmoothTransformation);
        image=image.convertToFormat(QImage::Format_RGB888);
        width=image.width();height=image.height();rgb.resize(size_t(width)*height*3);
        for (int y=0;y<height;++y) std::memcpy(rgb.data()+size_t(y)*width*3,image.constScanLine(y),width*3);
        return true;
    }
#endif
    if (ok_ && !profile_ && rate.num>0 && rate.den>0)
        profile_=makeProfile(maxW>0?maxW:960,maxH>0?maxH:540,int(rate.num),int(rate.den));
    if (!ok_ || !profile_) return false;
    try {
    auto* profile = reinterpret_cast<mlt_profile>(profile_);
    auto current = static_cast<mlt_profile>(sourceProfile_);
    if (rate.num <= 0) rate = {profile->frame_rate_num,profile->frame_rate_den};
    if (!sourceProducer_ || gradedSource_ != gradedPreview || sourcePath_ != media || !current ||
        current->frame_rate_num != rate.num || current->frame_rate_den != rate.den) {
        closeSourceProducer();
        current = mlt_profile_clone(profile);
        if (!current) return false;
        sourceProfile_ = current;
        current->frame_rate_num = int(rate.num);
        current->frame_rate_den = int(rate.den);
        const auto resource = posixPath(media);
        if (!hwAccel_.empty()) applyHwAccelEnvironment();
        // Grade the same normalized input as a timeline clip. Keep raw probes,
        // proxy generation and non-graded thumbnail paths on direct avformat.
        gradedSource_ = gradedPreview;
        auto* producer = mlt_factory_producer(current, gradedPreview ? "loader-nogl" : "avformat", resource.c_str());
        if (!producer) return false;
        sourceProducer_ = producer;
        sourcePath_ = media;
        if (!hwAccel_.empty())
            mlt_properties_set(MLT_PRODUCER_PROPERTIES(producer), "hwaccel", hwAccel_.c_str());
    }
    auto* prod = reinterpret_cast<mlt_producer>(sourceProducer_);
    // A single requested frame has an explicit position, never an advancing
    // transport. MLT's shuttle mode seeks to the preceding keyframe without
    // the extra two-second B-frame preroll used at normal playback speed.
    mlt_producer_set_speed(prod,randomAccess ? 2.0 : 1.0);
    mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(prod),"seek_threshold",randomAccess ? 8 : 64);
    mlt_producer_seek(prod, static_cast<mlt_position>(frame));
    mlt_frame fr = nullptr;
    mlt_service_get_frame(MLT_PRODUCER_SERVICE(prod), &fr, 0);
    if (!fr) return false;
    int w = (maxW > 0) ? maxW : profile->width;
    int h = (maxH > 0) ? maxH : profile->height;
    if (gradedPreview) {
        // The caller's square is a bounding box, never a letterboxed canvas.
        const auto props = MLT_PRODUCER_PROPERTIES(prod);
        const int nativeW = mlt_properties_get_int(props, "meta.media.width");
        const int nativeH = mlt_properties_get_int(props, "meta.media.height");
        if (nativeW > 0 && nativeH > 0) {
            const double fit = std::min({1.0, double(w) / nativeW, double(h) / nativeH});
            w = std::max(2, int(nativeW * fit) & ~1);
            h = std::max(2, int(nativeH * fit) & ~1);
            current->display_aspect_num = current->width = w;
            current->display_aspect_den = current->height = h;
        }
        mlt_properties_set(MLT_FRAME_PROPERTIES(fr), "consumer.rescale", "bilinear");
    }
    const bool ok = readRgb(fr,profile,w,h,rgb,sourceScaler_,maxW,maxH);
    width = w;
    height = h;
    mlt_frame_close(fr);
    harvestHwFlag();
    return ok;
    } catch (const std::exception&) {
        return false;
    }
}

bool Engine::grabFrame(int64_t frame, const std::filesystem::path& ppmPath) {
    int w = 0, h = 0;
    std::vector<uint8_t> rgb;
    if (!getFrameRgb(frame, w, h, rgb)) return false;
    std::filesystem::create_directories(ppmPath.parent_path());
    std::ofstream out(ppmPath, std::ios::binary);
    out << "P6\n" << w << " " << h << "\n255\n";
    out.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    harvestHwFlag();
    return out.good();
}

bool Engine::getAudioS16(int64_t frame, int& sampleRate, int& channels, std::vector<int16_t>& pcm,int requestedRate) {
    pcm.clear();
    if (!tractor_) return false;
    auto* producer = mlt_tractor_producer(reinterpret_cast<mlt_tractor>(tractor_));
    auto* profile = reinterpret_cast<mlt_profile>(profile_);
    if (!producer) return false;
    mlt_producer_seek(producer, static_cast<mlt_position>(frame));
    mlt_frame fr = nullptr;
    mlt_service_get_frame(MLT_PRODUCER_SERVICE(producer), &fr, 0);
    if (!fr) return false;
    void* audio = nullptr;
    mlt_audio_format afmt = mlt_audio_s16;
    int freq = requestedRate;
    int ch = 2;
    const double fps=double(profile->frame_rate_num)/profile->frame_rate_den;
    int samples=mlt_audio_calculate_frame_samples(float(fps),freq,frame);
    if (mlt_frame_get_audio(fr,&audio,&afmt,&freq,&ch,&samples) || !audio || samples<=0 || ch<1) {
        mlt_frame_close(fr);
        return false;
    }
    const size_t count=size_t(samples)*ch;
    if (afmt==mlt_audio_s16) {
        auto* s16=static_cast<const int16_t*>(audio);
        pcm.assign(s16,s16+count);
    } else if (afmt==mlt_audio_f32le || afmt==mlt_audio_float) {
        pcm.resize(count);
        for (int i=0;i<samples;++i) for (int c=0;c<ch;++c) {
            const auto sample=static_cast<float*>(audio)[afmt==mlt_audio_float?c*samples+i:i*ch+c];
            pcm[i*ch+c]=int16_t(std::clamp(sample*32768.f,-32768.f,32767.f));
        }
    } else { mlt_frame_close(fr); return false; }
    sampleRate = freq;
    channels = ch;
    mlt_frame_close(fr);
    return true;
}

AuditionReport Engine::auditionToSpeakers(int64_t startFrame, int milliseconds) {
    AuditionReport report;
    if (milliseconds < 40) milliseconds = 40;
    if (milliseconds > 400) milliseconds = 400;  // keep self-test brief and quiet
    report.durationMs = milliseconds;
    std::vector<int16_t> pcm;
    int rate = 48000;
    int channels = 2;
    if (tractor_) {
        const int fps = 24;
        const int frames = std::max(1, (milliseconds * fps + 999) / 1000);
        for (int i = 0; i < frames; ++i) {
            int sr = 0, ch = 0;
            std::vector<int16_t> part;
            if (getAudioS16(startFrame + i, sr, ch, part) && !part.empty()) {
                if (sr > 0) rate = sr;
                if (ch > 0) channels = ch;
                pcm.insert(pcm.end(), part.begin(), part.end());
                report.framesPulled++;
            }
        }
    }
    if (pcm.empty() && tractor_) { report.notes="Source audio unavailable"; return report; }
    if (pcm.empty()) {
        // Device-path fallback: a short quiet tone so the speaker route can still be verified.
        const int samples = rate * milliseconds / 1000;
        pcm.resize(static_cast<size_t>(samples) * static_cast<size_t>(channels));
        const double amp = 0.05 * 32767.0;  // about -26 dBFS
        for (int i = 0; i < samples; ++i) {
            const auto s = static_cast<int16_t>(amp * std::sin(2.0 * 3.14159265358979323846 * 440.0 * i / rate));
            for (int c = 0; c < channels; ++c) pcm[static_cast<size_t>(i * channels + c)] = s;
        }
        report.notes = "tone-fallback";
    }
    int peak = 0;
    for (auto s : pcm) peak = std::max(peak, std::abs(static_cast<int>(s)));
    report.peak = peak;
    report.signalDetected = peak >= 32;
    // Courtesy attenuation if the source is very loud.
    if (peak > 8000) {
        const double g = 8000.0 / peak;
        for (auto& s : pcm) s = static_cast<int16_t>(s * g);
    }
#ifdef _WIN32
    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = static_cast<WORD>(channels);
    fmt.nSamplesPerSec = static_cast<DWORD>(rate);
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = static_cast<WORD>(fmt.nChannels * fmt.wBitsPerSample / 8);
    fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;
    HWAVEOUT out = nullptr;
    if (waveOutOpen(&out, WAVE_MAPPER, &fmt, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        report.notes = (report.notes.empty() ? "" : report.notes + "; ") + "waveOutOpen failed";
        return report;
    }
    report.deviceOpened = true;
    WAVEOUTCAPSA caps{};
    if (waveOutGetDevCapsA(reinterpret_cast<UINT_PTR>(out), &caps, sizeof(caps)) == MMSYSERR_NOERROR ||
        waveOutGetDevCapsA(WAVE_MAPPER, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
        report.deviceName = caps.szPname;
    } else {
        report.deviceName = "WAVE_MAPPER";
    }
    WAVEHDR hdr{};
    hdr.lpData = reinterpret_cast<LPSTR>(pcm.data());
    hdr.dwBufferLength = static_cast<DWORD>(pcm.size() * sizeof(int16_t));
    if (waveOutPrepareHeader(out, &hdr, sizeof(hdr)) == MMSYSERR_NOERROR) {
        if (waveOutWrite(out, &hdr, sizeof(hdr)) == MMSYSERR_NOERROR) {
            report.samplesWritten = static_cast<int>(pcm.size() / std::max(1, channels));
            const auto waitUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds + 80);
            while (!(hdr.dwFlags & WHDR_DONE) && std::chrono::steady_clock::now() < waitUntil) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        waveOutUnprepareHeader(out, &hdr, sizeof(hdr));
    }
    waveOutReset(out);
    waveOutClose(out);
#else
    report.notes = (report.notes.empty() ? "" : report.notes + "; ") + "speaker audition is Windows-only in this build";
#endif
    return report;
}

}  // namespace manduo::media
