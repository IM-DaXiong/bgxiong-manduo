#include "MotionFlow.h"

#include <QCoreApplication>
#include <QFile>
#include <QFutureWatcher>
#include <QImageReader>
#include <QPainterPath>
#include <QPromise>
#include <QThreadPool>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QQuaternion>
#include <QRandomGenerator>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace {
constexpr auto tau = 2 * std::numbers::pi_v<qreal>;

QVariantMap loadSettings() {
    QFile file(QCoreApplication::applicationDirPath() + "/motion-flow.json");
    if (!file.open(QIODevice::ReadOnly) || file.size() > 16384) {
        qWarning() << "[motion-flow] Cannot read" << file.fileName() << file.errorString();
        return {};
    }
    const auto object = QJsonDocument::fromJson(file.readAll()).object();
    struct Limit { const char *name; qreal min; qreal max; };
    static constexpr Limit limits[] = {
        {"minParticles", 1, 4096}, {"maxParticles", 1, 4096}, {"particlesPerAsset", 1, 512},
        {"rotationRadiansPerSecond", .01, 12}, {"cardWidthRatio", .1, .35},
        {"overshoot", 0, .4}, {"intervalMs", 40, 3000}, {"popMs", 40, 3000},
        {"normalThroughItems", 1, 100000}, {"fastAtItems", 2, 100001}, {"maxPlaybackRate", 1, 3},
        {"beamMs", 60, 3000}, {"shrinkMs", 40, 3000}, {"beamWidth", .5, 10},
        {"beamBend", 0, .5},
    };
    for (const auto &[name, min, max] : limits) {
        const auto value = object.value(name);
        if (!value.isDouble() || value.toDouble() < min || value.toDouble() > max) {
            qWarning() << "[motion-flow] Invalid timing or geometry:" << name;
            return {};
        }
    }
    if (object["minParticles"].toDouble() > object["maxParticles"].toDouble()) {
        qWarning() << "[motion-flow] Particle bounds reversed";
        return {};
    }
    if (object["normalThroughItems"].toDouble() >= object["fastAtItems"].toDouble()) {
        qWarning() << "[motion-flow] Invalid batch speed range";
        return {};
    }
    for (auto key : {"videoColor", "audioColor", "captionColor"}) {
        if (!QColor::isValidColorName(object.value(key).toString())) {
            qWarning() << "[motion-flow] Invalid color:" << key;
            return {};
        }
    }
    return object.toVariantMap();
}

QColor withAlpha(QColor c, qreal alpha) {
    c.setAlphaF(static_cast<float>(alpha));
    return c;
}

void glow(QPainter &p, QPointF center, qreal radius, const QColor &color) {
    QRadialGradient gradient(center, radius);
    gradient.setColorAt(0, color);
    gradient.setColorAt(1, withAlpha(color, 0));
    p.setBrush(gradient);
    p.drawEllipse(center, radius, radius);
}

// Reuse one soft light per tint across all stars. Only the position,
// diameter and intensity vary. This avoids hundreds of gradient builds.
QImage starLight(const QColor &tint) {
    QImage image(48,48,QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setPen(Qt::NoPen);
    glow(painter,{24,24},24,tint);
    return image;
}

void shine(QPainter &p,const QImage &light,QPointF pos,qreal radius,qreal alpha) {
    p.setOpacity(alpha);
    p.drawImage(QRectF(pos.x()-radius,pos.y()-radius,2*radius,2*radius),light);
    p.setOpacity(1.);
}

// Sample once per dust plane. Only the projection changes on each frame.
float clouds(float x, float y) {
    const auto lattice = [](int a, int b) {
        quint32 n = quint32(a)*0x9e3779b1u + quint32(b)*0x85ebca77u;
        n = (n ^ (n >> 16))*0x7feb352du;
        n = (n ^ (n >> 15))*0x846ca68bu;
        return float(n >> 8)/16777216.f;
    };
    const int i=int(std::floor(x)), j=int(std::floor(y));
    const auto smooth=[](float t){return t*t*(3.f-2.f*t);};
    const auto u=smooth(x-i), v=smooth(y-j);
    return std::lerp(std::lerp(lattice(i,j),lattice(i+1,j),u),
                     std::lerp(lattice(i,j+1),lattice(i+1,j+1),u),v);
}

QImage makeDust(QSize size, int layer, QColor warm, QColor cool) {
    const int w=size.width(), h=size.height();
    QImage haze(w,h,QImage::Format_RGB32);
    for (int y=0;y<h;++y) {
        auto *row=reinterpret_cast<QRgb*>(haze.scanLine(y));
        for (int x=0;x<w;++x) {
            const float u=(x+.5f)/w, v=(y+.5f)/h;
            const float warp=clouds(4*u+13*layer,3*v);
            const float dust=clouds(11*u+warp,8*v-warp+13*layer);
            const float knots=clouds(29*u+3*dust+13*layer,23*v+2*warp);
            const float gas=.46f*warp+.34f*dust+.20f*knots;
            const float lane=v-.84f+.72f*u+.21f*(dust-.5f)+.09f*(knots-.5f);
            const float band=std::exp(-11.f*lane*lane);
            const float split=std::exp(-350.f*lane*lane);
            const float light=std::max(.0f,gas-.21f)*(.23f+.77f*band)*(1.f-.67f*split);
            const float violet=clouds(3*u+1,4*v);
            const auto channel=[=](int a,int b,float extra) {
                return std::clamp(qRound(1.35f*light*(.22f*a+.19f*b+extra)),0,255);
            };
            row[x]=qRgb(channel(warm.red(),cool.red(),27*violet),
                        channel(warm.green(),cool.green(),-17*violet),
                        channel(warm.blue(),cool.blue(),17+11*violet));
        }
    }
    return haze;
}
} // namespace

MotionFlow::MotionFlow(QQuickItem *parent) : QQuickPaintedItem(parent) {
    setOpaquePainting(true);
    connect(this,&QQuickItem::widthChanged,this,&MotionFlow::cardSpanChanged);
    connect(this,&QQuickItem::heightChanged,this,&MotionFlow::cardSpanChanged);
    QRandomGenerator sky(1031);
    const auto random=[&]{ return sky.generateDouble(); };
    // One unit of forward travel per second. Sample each frustum at its
    // far face and stagger arrivals so that no entire layer ever resets.
    const auto addStars=[&](int count, qreal depth) {
        for (int i=0;i<count;++i) {
            const auto farDepth=depth*(.8+.4*random());
            const auto x=random()-.5;
            const auto y=i%3 ? random()-.5 : -.72*x+.25*(random()+random()+random()-1.5);
            stars_.push_back({QPointF(x,y)*farDepth,random()*farDepth,farDepth,
                              std::pow(random(),3.),sky.bounded(4)});
        }
    };
    addStars(3200,19.);
    addStars(1150,5.4);
    addStars(410,1.85);
}

QVariantMap MotionFlow::configure(int count, const QColor &accent) {
    const auto previousColor=settings_.value("videoColor");
    settings_ = loadSettings();
    if (accent != accent_ || settings_.value("videoColor") != previousColor) dust_ = {};
    particles_.clear();
    anchors_.clear();
    accent_ = accent;
    angle_ = 0;
    orientGalaxy();
    setAssetCount(count);
    return settings_;
}

void MotionFlow::setAssetCount(int count) {
    if (settings_.isEmpty()) return;
    // Hold the same diameter from birth to landing. At most six other
    // bursts can overlap in the eight-slot pool, even on long imports.
    batchScale_ = 1. - .055 * std::clamp(count - 1, 0, 4);
    emit cardSpanChanged();
    const auto amount = std::clamp(count * settings_.value("particlesPerAsset").toDouble(),
                                  settings_.value("minParticles").toDouble(),
                                  settings_.value("maxParticles").toDouble());
    auto random = [] { return QRandomGenerator::global()->generateDouble(); };
    auto bell = [&] { return random()+random()+random()-1.5; };
    particles_.resize(std::min(particles_.size(), static_cast<size_t>(amount)));
    while (particles_.size() < static_cast<size_t>(amount)) {
        // A spheroidal bulge, an extended halo and three loosely wound arms.
        // Scatter is in world space and stays attached as the viewpoint tilts.
        const auto population=random();
        const auto light=random();
        const auto size=.38+1.12*light*light*light;
        if (population<.44) {
            const bool core=population<.16;
            const auto r=core ? .34*std::pow(random(),.76) : .99*std::cbrt(random());
            const auto z=2*random()-1;
            particles_.push_back({random()*tau,.09+.27*random(),r*std::sqrt(1-z*z),
                size*(core ? 1. : .84),z*r,core ? 0 : int(random()*4)});
        } else {
            const auto r=.055+.91*std::pow(random(),.86);
            const auto arm=std::floor(random()*3);
            const auto phase=arm*tau/3.-5.7*std::log1p(2.7*r)+bell()*(.32+.07/r);
            const auto tint=r<.33 ? 0 : random()<.24 ? 1 : arm==1 ? 3 : 2;
            particles_.push_back({phase,.32,r,size,bell()*(.17-.095*r),tint});
        }
    }
    update();
}

void MotionFlow::advance(qreal milliseconds) {
    flightSeconds_ += milliseconds / 1000.;
    angle_ += milliseconds * settings_.value("rotationRadiansPerSecond").toDouble() / 1000;
    orientGalaxy();
    update();
}

void MotionFlow::orientGalaxy() {
    const auto q=QQuaternion::fromAxisAndAngle(0,0,1,-24+14*std::sin(angle_*.19)) *
                 QQuaternion::fromAxisAndAngle(1,0,0,32+12*std::sin(angle_*.27));
    axisX_=q.rotatedVector({1,0,0});
    axisY_=q.rotatedVector({0,1,0});
    axisZ_=q.rotatedVector({0,0,1});
}

MotionFlow::Projection MotionFlow::project(const Particle &particle) const {
    const auto a=particle.phase+angle_*particle.speed;
    const auto xyz=(axisX_*std::cos(a)+axisY_*std::sin(a))*particle.distance+axisZ_*particle.elevation;
    constexpr qreal camera=3.4;
    const qreal scale=camera/(camera-xyz.z());
    const qreal radius=.446*std::min(width(),height());
    return {QPointF(xyz.x(),xyz.y())*(radius*scale),xyz.z(),scale};
}

qreal MotionFlow::cardSpan() const {
    return batchScale_ * std::min(width() * settings_.value("cardWidthRatio").toDouble(), height() * .42);
}

QPointF MotionFlow::pickAnchor() {
    const qreal w = width(), h = height();
    if (particles_.empty() || w<=0 || h<=0) return {};
    // Positions stay pinned throughout a burst, even as the field rotates.
    // Leave room for the sunlit centre and the full overshoot of the disc.
    const qreal span = cardSpan();
    const qreal padding = span * (1 + settings_.value("overshoot").toDouble()) * .52;
    const qreal exclusion = std::min(w,h) * .12 + padding * .78;
    QPointF best;
    qreal score = -1;
    const int n=static_cast<int>(particles_.size());
    const int start=QRandomGenerator::global()->bounded(n);
    for (int i = 0; i < n; ++i) {
        // Prefer bright, visible stars. Search farther only in crowded frames.
        if (i >= 240 && score >= span * .92) break;
        const auto &star=particles_[(start+i)%n];
        if (i<120 && star.radius<.83) continue;
        const auto sample=project(star);
        if (i<120 && sample.depth<-.1) continue;
        const QPointF p = QPointF(w / 2, h / 2) + sample.point;
        if (p.x() < padding || p.x() > w - padding || p.y() < padding || p.y() > h - padding)
            continue;
        const QPointF normalized(p.x() / w, p.y() / h);
        const qreal radial=std::hypot(sample.point.x(),sample.point.y());
        qreal distance = 2 * span;
        for (int j=0;j<anchors_.size();++j) {
            const auto gap = normalized - anchors_[j];
            // The last two are already shrinking when the new disc opens.
            const auto credit = j<4 ? 0. : (j==4 ? .09 : .32)*span;
            distance = std::min(distance, std::hypot(gap.x() * w, gap.y() * h)+credit);
        }
        // Keep a fallback for unusually sparse custom particle settings.
        if (radial<exclusion) distance=radial/exclusion*.1*span;
        else distance+=.035*span*star.radius;
        if (distance > score) {
            score = distance;
            best = normalized;
        }
        if (score > span * 1.2) break;
    }
    if (score < 0) return {};
    anchors_.prepend(best);
    if (anchors_.size() > 6) anchors_.removeLast();
    return best;
}

void MotionFlow::paintFlight(QPainter &p) {
    const qreal w=width(), h=height();
    const QColor cool(settings_.value("videoColor").toString());
    // Three overlapping planes fade in and out at staggered depths.
    // The squared sine weights always sum to 1.5.
    const QSize grid(std::clamp(qCeil(w/2),1,480),std::clamp(qCeil(h/2),1,320));
    // Blend at the resolution of the gas, then upscale once. Keep the
    // fine points and the trails at the monitor's native resolution.
    QImage sky(grid,QImage::Format_RGB32);
    sky.fill(fillColor());
    QPainter gas(&sky);
    gas.setCompositionMode(QPainter::CompositionMode_Plus);
    gas.setRenderHint(QPainter::SmoothPixmapTransform);
    for (size_t i=0;i<dust_.size();++i) {
        if (dust_[i].size()!=grid) dust_[i]=makeDust(grid,int(i),accent_,cool);
        const auto phase=std::fmod(flightSeconds_/12.+qreal(i)/dust_.size(),1.);
        const auto weight=std::sin(phase*tau/2.);
        const auto depth=1.-.69*phase;
        QRectF source(0,0,grid.width()*depth,grid.height()*depth);
        source.moveCenter(QPointF(grid.width()/2.,grid.height()/2.));
        gas.setOpacity(weight*weight/1.5);
        gas.drawImage(QRectF(sky.rect()),dust_[i],source);
    }
    gas.end();
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.drawImage(QRectF(-w/2,-h/2,w,h),sky);
    p.setCompositionMode(QPainter::CompositionMode_Plus);

    const QColor colors[]{QColor("#ffe1b8"),QColor("#f6f8ff"),cool,QColor("#c8beff")};
    const QImage lights[]{starLight(colors[0]),starLight(colors[1]),
                          starLight(colors[2]),starLight(colors[3])};
    const auto unit=std::clamp(std::min(w,h)/350.,.72,1.65);
    for (const auto& star:stars_) {
        const auto z=star.farDepth-std::fmod(star.startDepth+flightSeconds_,star.farDepth);
        if (z<.28) continue;
        const QPointF pos(star.position.x()*w/z,star.position.y()*h/z);
        const auto margin=std::min(w*.5-std::abs(pos.x()),h*.5-std::abs(pos.y()));
        if (margin<=2.*unit) continue;
        const auto proximity=std::min(1.,1.6/z);
        const auto radius=unit*(.42+.45*star.light+.48*proximity);
        const auto fade=std::min({1.,(margin/unit-2.)/12.,(z-.28)/.4,
                                  (1.-z/star.farDepth)*10.});
        const auto alpha=fade*(.32+.35*star.light+.32*proximity);
        const auto& tint=colors[star.tint];

        // Project the same point 45 ms earlier, independent of frame rate.
        if (z<4.) {
            const auto distance=std::hypot(pos.x(),pos.y());
            const auto length=std::min(16.*unit,distance*.045/(z+.045));
            if (length>1.5*unit) {
                const auto tail=pos*(1.-length/distance);
                QLinearGradient trail(tail,pos);
                trail.setColorAt(0,withAlpha(tint,0));
                trail.setColorAt(1,withAlpha(tint,alpha*.87*std::min(1.,4.-z)));
                p.setPen(QPen(QBrush(trail),radius*1.4,Qt::SolidLine,Qt::RoundCap));
                p.drawLine(tail,pos);
                p.setPen(Qt::NoPen);
            }
            if (star.light>.45) shine(p,lights[star.tint],pos,5.*radius,alpha*.27*proximity);
        }
        p.setBrush(withAlpha(tint,alpha));
        p.drawEllipse(pos,radius,radius);
    }
}

void MotionFlow::paint(QPainter *p) {
    if (width()<=0 || height()<=0 || particles_.empty()) return;
    p->setRenderHint(QPainter::Antialiasing);
    p->translate(width() / 2, height() / 2);
    p->setPen(Qt::NoPen);

    // Starlight is additive. This keeps the near and far dust visible
    // together and avoids sorting thousands of fragments per frame.
    paintFlight(*p);
    const auto unit=std::min(1.65,std::min(width(),height())/350.);
    const QColor palette[]{QColor(255,183,103),QColor(245,246,255),
                           QColor(settings_.value("videoColor").toString()),
                           QColor(settings_.value("captionColor").toString())};
    const QImage lights[]{starLight(palette[0]),starLight(palette[1]),
                          starLight(palette[2]),starLight(palette[3])};
    glow(*p,{},unit*96,withAlpha(accent_,.22));
    glow(*p,{},unit*42,withAlpha(palette[0],.42));
    glow(*p,{},unit*18,withAlpha(palette[1],.64));
    for (const auto &star:particles_) {
        const auto v=project(star);
        const auto radius=star.radius*unit*v.scale;
        const auto pulse=.87+.13*std::sin(angle_*1.7+star.phase*8);
        const auto alpha=std::clamp((.74+.34*v.depth)*pulse,.25,1.);
        const auto& tint=palette[star.tint];
        if (star.radius>1.28) {
            shine(*p,lights[star.tint],v.point,radius*6.,alpha*.38);
            if (star.radius>1.46) {
                p->setPen(QPen(withAlpha(tint,alpha*.54),unit*.6));
                const QPointF x(radius*2.9,0),y(0,radius*2.9);
                p->drawLine(v.point-x,v.point+x);
                p->drawLine(v.point-y,v.point+y);
                p->setPen(Qt::NoPen);
            }
        }
        p->setBrush(withAlpha(star.radius>1.28 ? palette[1] : tint,alpha));
        p->drawEllipse(v.point,radius,radius);
    }
}


void MotionPlanet::setSource(const QUrl &source) {
    if (source_ == source) return;
    const auto generation=++generation_;
    source_=source;
    if (ready()) {
        thumbnail_={};
        emit readyChanged();
    }
    emit sourceChanged();
    update();
    if (!source.isLocalFile()) return;

    // A recycled slot can change files or be hidden before decoding finishes.
    // Keep the worker independent of the item's lifetime and drop stale images.
    QPromise<QImage> promise;
    auto* watcher=new QFutureWatcher<QImage>(this);
    connect(watcher,&QFutureWatcher<QImage>::finished,this,[this,watcher,generation] {
        watcher->deleteLater();
        if (generation!=generation_ || watcher->isCanceled()) return;
        thumbnail_=watcher->result();
        if (ready()) {
            emit readyChanged();
            update();
        }
    });
    watcher->setFuture(promise.future());
    QThreadPool::globalInstance()->start([path=source.toLocalFile(),promise=std::move(promise)]() mutable {
        promise.start();
        QImageReader reader(path);
        const auto size=reader.size();
        if (size.width()>512 || size.height()>512)
            reader.setScaledSize(size.scaled(512,512,Qt::KeepAspectRatio));
        promise.addResult(reader.read());
        promise.finish();
    });
}

void MotionPlanet::setTint(const QColor &tint) {
    if (tint_==tint) return;
    tint_=tint;
    emit tintChanged();
    update();
}

void MotionPlanet::paint(QPainter *p) {
    const auto center=boundingRect().center();
    const auto r=std::min(width(),height())*.39;
    if (r<1) return;
    p->setRenderHint(QPainter::Antialiasing);
    p->setRenderHint(QPainter::SmoothPixmapTransform);
    p->setPen(Qt::NoPen);

    // The disc occupies the central 78% of this item; the rest is transparent
    // space for the atmospheric bloom. Nothing is baked into the source file.
    QRadialGradient halo(center,r*1.28);
    halo.setColorAt(.76,withAlpha(tint_,.60));
    halo.setColorAt(.84,withAlpha(tint_,.22));
    halo.setColorAt(1,withAlpha(tint_,0));
    p->setBrush(halo);
    p->drawEllipse(center,r*1.28,r*1.28);

    QPainterPath disc;
    disc.addEllipse(center,r,r);
    p->save();
    p->setClipPath(disc);
    p->fillPath(disc,QColor("#121b35"));
    if (ready()) {
        const auto side=std::min(thumbnail_.width(),thumbnail_.height());
        const QRectF crop((thumbnail_.width()-side)*.5,(thumbnail_.height()-side)*.5,side,side);
        p->drawImage(disc.boundingRect(),thumbnail_,crop);
    }
    QRadialGradient light(center,r,center-QPointF(.43*r,.50*r));
    light.setColorAt(0,withAlpha(Qt::white,ready() ? .12 : .16));
    light.setColorAt(.59,withAlpha(tint_,ready() ? .015 : .25));
    light.setColorAt(.94,QColor(4,9,26,126));
    light.setColorAt(1,withAlpha(tint_,.49));
    p->fillPath(disc,light);
    p->restore();
    QLinearGradient rim(center-QPointF(0,r),center+QPointF(.6*r,r));
    rim.setColorAt(0,withAlpha(Qt::white,.98));
    rim.setColorAt(.4,withAlpha(tint_,.84));
    rim.setColorAt(1,withAlpha(tint_,.24));
    p->setPen(QPen(rim,std::clamp(r*.035,1.,2.)));
    p->setBrush(Qt::NoBrush);
    p->drawPath(disc);
}
