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
    QRandomGenerator sky(727);
    for (int i=0;i<size.width()*size.height()/560;++i) {
        const int x=sky.bounded(size.width()), y=sky.bounded(size.height());
        const int light=sky.bounded(15,52);
        image.setPixel(x,y,qRgb(light,light+6,light+18));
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
    orientGalaxy();
    setAssetCount(count);
    return settings_;
}

void MotionFlow::setAssetCount(int count) {
    if (settings_.isEmpty()) return;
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

    // Starlight is additive. This keeps the near and far dust visible
    // together and avoids sorting thousands of fragments per frame.
    p->setCompositionMode(QPainter::CompositionMode_Plus);
    const auto unit=std::min(1.65,std::min(width(),height())/350.);
    const QColor palette[]{QColor(255,183,103),QColor(245,246,255),
                           QColor(settings_.value("videoColor").toString()),
                           QColor(settings_.value("captionColor").toString())};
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
            glow(*p,v.point,radius*6.,withAlpha(tint,alpha*.38));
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
