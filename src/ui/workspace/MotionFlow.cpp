#include "MotionFlow.h"

#include <QCoreApplication>
#include <QFile>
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

// Blend both dim halos before quantising. A stable sub-level threshold breaks
// up contours without changing the grain from frame to frame.
QImage makeBackdrop(QSize size, QColor matte, QColor warm, QColor cool) {
    QImage image(size, QImage::Format_RGB32);
    const float radius = std::min(size.width() * .38f, size.height() * .59f);
    const auto halo = [](float x, float y, float radius) {
        const float t = std::max(0.f, 1.f - std::sqrt(x*x + y*y) / radius);
        return .13f * t*t * (3.f - 2.f*t);
    };
    for (int y=0; y<size.height(); ++y) {
        auto *row = reinterpret_cast<QRgb*>(image.scanLine(y));
        const float dy = (y + .5f - size.height() * .5f) / radius;
        for (int x=0; x<size.width(); ++x) {
            const float dx = (x + .5f - size.width() * .5f) / radius;
            const float a = halo(dx,dy,1.48f);
            const float b = halo(dx+.5f,dy+.16f,.73f);
            const float seed = x*.06711056f + y*.00583715f;
            const float noise = 52.982f * (seed-std::floor(seed));
            const float threshold = noise-std::floor(noise);
            const auto blend = [=](int base, int first, int second) {
                const float mixed = base + a*(first-base);
                return std::clamp(int(mixed + b*(second-mixed) + threshold),0,255);
            };
            row[x] = qRgb(blend(matte.red(),warm.red(),cool.red()),
                          blend(matte.green(),warm.green(),cool.green()),
                          blend(matte.blue(),warm.blue(),cool.blue()));
        }
    }
    return image;
}
} // namespace

MotionFlow::MotionFlow(QQuickItem *parent) : QQuickPaintedItem(parent) {
    setOpaquePainting(true);
}

QVariantMap MotionFlow::configure(int count, const QColor &accent) {
    settings_ = loadSettings();
    backdrop_ = {};
    particles_.clear();
    anchors_.clear();
    accent_ = accent;
    angle_ = 0;
    rotatePlanes();
    setAssetCount(count);
    return settings_;
}

void MotionFlow::setAssetCount(int count) {
    if (settings_.isEmpty()) return;
    const auto amount = std::clamp(count * settings_.value("particlesPerAsset").toDouble(),
                                  settings_.value("minParticles").toDouble(),
                                  settings_.value("maxParticles").toDouble());
    auto random = [] { return QRandomGenerator::global()->generateDouble(); };
    particles_.resize(std::min(particles_.size(), static_cast<size_t>(amount)));
    while (particles_.size() < static_cast<size_t>(amount)) {
        const auto selector=random();
        const int ring=selector<.64 ? 0 : selector<.86 ? 1 : 2;
        const auto thickness=random()<.14 ? .145 : .043;
        auto scatter=[&] { return (random()+random()+random()-1.5)*thickness; };
        particles_.push_back({random()*tau, .83+random()*.34+ring*.13,
            std::clamp(scatter(),-.18,.08), .43+random()*1.06, ring, scatter()});
    }
    update();
}

void MotionFlow::advance(qreal milliseconds) {
    angle_ += milliseconds * settings_.value("rotationRadiansPerSecond").toDouble() / 1000;
    rotatePlanes();
    update();
}

// Precession changes the normal of each orbit. Rotate its orthonormal
// basis once per frame, not once per particle or stroke subdivision.
void MotionFlow::rotatePlanes() {
    const auto turn=QQuaternion::fromAxisAndAngle(0,1,0,29*std::sin(angle_*.39)) *
                    QQuaternion::fromAxisAndAngle(1,0,0,13*std::sin(angle_*.57));
    const auto orbit=[&](int ring,qreal roll,qreal tilt,qreal radius) {
        const auto q=turn * QQuaternion::fromAxisAndAngle(0,0,1,roll)
                          * QQuaternion::fromAxisAndAngle(1,0,0,tilt);
        planes_[ring]={q.rotatedVector({1,0,0}),q.rotatedVector({0,1,0}),
                       q.rotatedVector({0,0,1}),radius};
    };
    orbit(0,-19+13*std::sin(angle_*.28),59,.95);
    orbit(1, 29+16*std::sin(angle_*.44),-57,.84);
    orbit(2, 78-24*std::sin(angle_*.33),68,.67);
}

MotionFlow::Projection MotionFlow::project(const Particle &particle,qreal offset) const {
    const auto& plane=planes_[particle.ring];
    const qreal a=particle.phase+angle_*particle.speed+offset;
    const auto xyz=(plane.u*std::cos(a)+plane.v*std::sin(a))*(plane.radius+particle.spread)
                   +plane.normal*particle.elevation;
    constexpr qreal camera=2.95;
    const qreal scale=camera/(camera-xyz.z());
    // World radius <= 1.054 gives a projected bound < 1.13, including
    // particles off the orbital plane. Leave room for the illuminated rim.
    const qreal radius=.423*std::min(width(),height());
    return {QPointF(xyz.x(),xyz.y())*(radius*scale),xyz.z(),scale};
}

QPointF MotionFlow::pickAnchor() {
    const qreal w = width(), h = height();
    if (particles_.empty() || w<=0 || h<=0) return {};
    // Positions stay pinned throughout a burst, even as the field rotates.
    // Maximise clearance from the most recent cards, without quantised slots.
    const qreal span = std::min(w * settings_.value("cardWidthRatio").toDouble(), h * .42);
    const qreal padding = span * (1 + settings_.value("overshoot").toDouble()) * .54;
    QPointF best;
    qreal score = -1;
    for (int i = 0; i < 64; ++i) {
        const auto index = QRandomGenerator::global()->bounded(static_cast<int>(particles_.size()));
        const auto sample=project(particles_[index]);
        if (i<40 && sample.depth<-.1) continue;
        const QPointF p = QPointF(w / 2, h / 2) + sample.point;
        if (p.x() < padding || p.x() > w - padding || p.y() < padding * .58 || p.y() > h - padding * .58)
            continue;
        const QPointF normalized(p.x() / w, p.y() / h);
        qreal distance = 2 * span;
        for (const auto &recent : anchors_) {
            const auto gap = normalized - recent;
            distance = std::min(distance, std::hypot(gap.x() * w, gap.y() * h * 1.56));
        }
        if (distance > score) {
            score = distance;
            best = normalized;
        }
        if (score > span * 1.2) break;
    }
    if (score < 0) return {};
    anchors_.prepend(best);
    if (anchors_.size() > 5) anchors_.removeLast();
    return best;
}

void MotionFlow::paint(QPainter *p) {
    const qreal r = std::min(width() * .38, height() * .59);
    if (r <= 0 || particles_.empty()) return;
    const auto transform = p->deviceTransform();
    const QSize pixels(qCeil(width()*transform.m11()),qCeil(height()*transform.m22()));
    if (pixels.isEmpty()) return;
    if (backdrop_.size()!=pixels || matte_!=fillColor()) {
        matte_ = fillColor();
        backdrop_ = makeBackdrop(pixels,matte_,accent_,QColor(settings_.value("videoColor").toString()));
    }
    p->drawImage(boundingRect(),backdrop_);
    p->setRenderHint(QPainter::Antialiasing);
    p->translate(width() / 2, height() / 2);
    p->setPen(Qt::NoPen);

    // Depth-sort the luminous heads together with small segments of their
    // wakes. At a crossing only the nearer segment covers the distant orbit.
    struct Fragment {
        QPointF a,b;
        qreal depth,radius,alpha;
        enum Kind { Dust, Ember, Streak, Comet, Trail } kind;
        int tint;
    };
    std::vector<Fragment> draw;
    draw.reserve(particles_.size()+260);
    const auto unit=std::min(1.65,std::min(width(),height())/330.);
    const auto brightness=[](qreal depth) { return std::clamp(.66+.35*depth,.25,1.); };
    int i=0;
    for (const auto &star:particles_) {
        const auto v=project(star);
        const auto size=star.radius*unit*v.scale*(star.ring ? .85 : 1.);
        const auto alpha=brightness(v.depth)*(.79+.21*std::sin(angle_*3+star.phase*6));
        const auto kind=i%23==0 ? Fragment::Ember : i%7==0 ? Fragment::Streak : Fragment::Dust;
        const auto tail=kind==Fragment::Streak ? project(star,-.012-star.radius*.02).point : v.point;
        draw.push_back({v.point,tail,v.depth,size,alpha,kind,i%4==0 ? 2 : i%3==0 ? 1 : 0});
        ++i;
    }
    for (int j=0; j<6; ++j) {
        const int ring=j<3 ? 0 : j<5 ? 1 : 2;
        const Particle spark{j*tau/(3-ring)+.21*ring,1.12+ring*.17,.012*(j%3-1),2,ring,0};
        auto head=project(spark);
        draw.push_back({head.point,{},head.depth,2.1*unit*head.scale,brightness(head.depth),Fragment::Comet,2});
        constexpr int pieces=42;
        for (int k=1; k<=pieces; ++k) {
            const auto tail=project(spark,-1.82*k/pieces);
            const auto t=1.-qreal(k-1)/pieces;
            const auto depth=(head.depth+tail.depth)*.5;
            draw.push_back({head.point,tail.point,depth,unit*head.scale*(.32+.92*t),
                            brightness(depth)*t*t,Fragment::Trail,1});
            head=tail;
        }
    }
    std::sort(draw.begin(),draw.end(),[](const auto& a,const auto& b){return a.depth<b.depth;});
    const QColor palette[]{accent_,accent_.lighter(135),accent_.lighter(175)};
    for (const auto& f:draw) {
        const auto ink=withAlpha(palette[f.tint],f.alpha);
        if (f.kind==Fragment::Trail || f.kind==Fragment::Streak) {
            if (f.kind==Fragment::Trail) {
                p->setPen(QPen(withAlpha(accent_,f.alpha*.14),f.radius*4,Qt::SolidLine,Qt::FlatCap));
                p->drawLine(f.a,f.b);
            }
            p->setPen(QPen(ink,f.radius,Qt::SolidLine,Qt::FlatCap));
            p->drawLine(f.a,f.b);
            p->setPen(Qt::NoPen);
            continue;
        }
        if (f.kind==Fragment::Comet || f.kind==Fragment::Ember) {
            const auto margin=std::min(width()*.5-std::abs(f.a.x()),height()*.5-std::abs(f.a.y()));
            const auto halo=std::min(margin,f.radius*(f.kind==Fragment::Comet ? 11. : 6.));
            glow(*p,f.a,halo,withAlpha(accent_,f.alpha*.52));
            if (f.kind==Fragment::Comet) glow(*p,f.a,halo*.34,withAlpha(palette[1],f.alpha));
        }
        p->setBrush(ink);
        p->drawEllipse(f.a,f.radius,f.radius);
    }
}
