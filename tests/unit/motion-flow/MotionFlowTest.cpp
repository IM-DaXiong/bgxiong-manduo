#include "MotionFlow.h"
#include <QGuiApplication>
#include <QPainter>
#include <algorithm>
#include <cmath>
#include <QQuickItem>
#include <QLineF>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickWindow>
#include <QTimer>
#include <QElapsedTimer>
#include <QSet>

static QList<QQuickItem *> namedItems(QQuickItem *parent, const QString &name) {
    QList<QQuickItem *> result;
    for (auto *child : parent->childItems()) {
        if (child->objectName() == name) result.append(child);
        result.append(namedItems(child, name));
    }
    return result;
}

// Exclude the spinning core. Track bright points along their radial line
// in both directions so that a still sky, twinkle or sideways pan fails.
static bool flightMovesOutward(const QImage &before,const QImage &after) {
    int slow=0,fast=0;
    for (int x0:{28,494}) for (int y0:{24,246}) {
        int outward=0,inward=0;
        for (int y=y0;y<y0+90;++y) for (int x=x0;x<x0+118;++x) {
            const auto peak=qGray(before.pixel(x,y));
            if (peak<85) continue;
            const QPointF offset(x+.5-320,y+.5-180);
            const auto ray=offset/std::hypot(offset.x(),offset.y());
            int best=qGray(after.pixel(x,y)), step=0;
            for (int i=-20;i<=20;++i) {
                const int light=qGray(after.pixel(QPoint(x,y)+(ray*i).toPoint()));
                if (light>best) { best=light; step=i; }
            }
            if (best<peak*.7) continue;
            if (step<0) ++inward;
            if (step>0) ++outward;
            if (step>=1 && step<=3) ++slow;
            if (step>=8) ++fast;
        }
        qInfo()<<"corner"<<x0<<y0<<"outward/inward"<<outward<<inward;
        if (outward<10 || outward<3*inward) return false;
    }
    qInfo()<<"50 ms outward samples, 1-3 px / 8+ px"<<slow<<fast;
    return slow>=12 && fast>=12;
}

static bool renderOrbit(const QString& dir,int count) {
    MotionFlow field;
    field.setFillColor(QColor("#090a0c"));
    const auto config=field.configure(count,QColor("#2563eb"));
    if (config.isEmpty()) return false;
    const auto paint=[&](QImage& frame) {
        QPainter painter(&frame);
        field.paint(&painter);
    };
    int pinned=0, faintestCorner=640*360, overlaps=0;
    qreal minCoreGap=1;
    field.setSize(QSize(485,256));
    const auto batchSpan=field.cardSpan();
    field.setAssetCount(1);
    if (!qFuzzyCompare(field.cardSpan(),std::min(485*config.value("cardWidthRatio").toDouble(),256*.42))
        || (count>=5 && batchSpan>=field.cardSpan())) return false;
    field.setAssetCount(count);
    for (auto size:{QSize(640,360),QSize(176,230),QSize(380,116)}) {
        field.setSize(size);
        QImage frame(size,QImage::Format_RGB32);
        QImage previous;
        for (int i=0; i<4; ++i) {
            paint(frame);
            const auto file=QString("/orbit-%1-%2-%3.png").arg(count).arg(size.width()).arg(i);
            if (frame==previous || !frame.save(dir+file)) return false;
            previous=frame;
            // Distant star fields should be visible outside the central spiral.
            if (size.width()==640) {
                for (int x0 : {0,512}) for (int y0 : {0,288}) {
                    int stars=0;
                    for (int y=y0;y<y0+72;++y)
                        for (int x=x0;x<x0+128;++x)
                            stars+=qGray(frame.pixel(x,y))>=64;
                    faintestCorner=std::min(faintestCorner,stars);
                }
            }
            // A clipped luminous head would leave a bright pixel on the edge.
            for (int x=0; x<size.width(); ++x)
                if (qRed(frame.pixel(x,0))>64 || qRed(frame.pixel(x,size.height()-1))>64) return false;
            for (int y=0; y<size.height(); ++y)
                if (qRed(frame.pixel(0,y))>64 || qRed(frame.pixel(size.width()-1,y))>64) return false;
            const auto span=field.cardSpan()*(1+config.value("overshoot").toDouble());
            QList<QPointF> recent;
            for (int j=0; j<24; ++j) {
                const auto anchor=field.pickAnchor();
                const auto x=anchor.x()*size.width(),y=anchor.y()*size.height();
                if (std::min(x,size.width()-x)<span*.5 || std::min(y,size.height()-y)<span*.5) return false;
                const auto radial=std::hypot(x-size.width()*.5,y-size.height()*.5);
                minCoreGap=std::min(minCoreGap,(radial-span*.39)/std::min(size.width(),size.height()));
                for (const auto &p:recent)
                    if (QLineF(p,QPointF(x,y)).length()<field.cardSpan()*.78) ++overlaps;
                recent.prepend(QPointF(x,y));
                if (recent.size()>4) recent.removeLast();
                if (size.width()==640) {
                    int peak=0;
                    for (int u=int(x)-1; u<=int(x)+1; ++u)
                        for (int v=int(y)-1; v<=int(y)+1; ++v)
                            peak=std::max(peak,qGray(frame.pixel(u,v)));
                    if (peak>48) ++pinned;
                }
            }
            field.advance(1150);
        }
    }
    // Check different phases, including a dust-plane wrap during a long wait.
    field.setSize(QSize(640,360));
    constexpr int elapsedMs=3*4*1150; // Three aspect ratios, four steps each.
    for (int gap:{0,24000-elapsedMs-75,12000-50}) {
        field.advance(gap);
        QImage before(640,360,QImage::Format_RGB32),after(before.size(),before.format());
        paint(before);
        field.advance(50);
        paint(after);
        if (!flightMovesOutward(before,after)) return false;
    }
    // Exclude image encoding and the one-off dust sampling.
    QImage frame(640,360,QImage::Format_RGB32);
    field.setSize(frame.size());
    paint(frame);
    QList<qint64> samples;
    for (int i=0; i<100; ++i) {
        QElapsedTimer clock;
        clock.start();
        field.advance(16.667);
        paint(frame);
        samples.append(clock.nsecsElapsed());
    }
    std::sort(samples.begin(),samples.end());
    qInfo()<<"orbit count"<<count<<"min bright pixels per corner"<<faintestCorner
           <<"min core gap"<<minCoreGap<<"overlaps in 288 samples"<<overlaps
           <<"visible anchors"<<pinned<<"/96, 640x360 CPU ms median/p95"
           <<samples[49]/1.e6<<samples[94]/1.e6;
    if (QCoreApplication::arguments().contains("--capture-flight")) {
        field.setSize(QSize(960,540));
        QImage preview(960,540,QImage::Format_RGB32);
        for (int i=0;i<360;++i) {
            paint(preview);
            if (!preview.save(dir+QString("/flight-%1.png").arg(i,3,10,QChar('0')))) return false;
            field.advance(1000./60.);
        }
    }
    return pinned>=80 && faintestCorner>=8 && minCoreGap>.11 && (count<5 || overlaps<8);
}

int main(int argc, char **argv) {
    QGuiApplication app(argc, argv);
    QQmlApplicationEngine engine;
    const auto dir = QCoreApplication::applicationDirPath();
    engine.rootContext()->setContextProperty("backend", QVariantMap{
        {"displaySkin", QVariantMap{{"accentFill", "#2563eb"}, {"mediaMatte", "#090a0c"}, {"bgRaised", "#202124"}}}});
    QImage image(240, 135, QImage::Format_RGB32);
    image.fill(QColor("#486699"));
    QImage logo(dir + "/manduo-96.png");
    if (logo.isNull()) return 2;
    {
        QPainter painter(&image);
        painter.drawImage(72,19,logo);
    }
    if (!image.save(dir + "/thumb.png")) return 2;
    engine.rootContext()->setContextProperty("fixture", QUrl::fromLocalFile(dir + "/thumb.png").toString()+"?t=123");
    const bool pool = app.arguments().contains("--pool");
    engine.rootContext()->setContextProperty("testPool", pool);
    const int total = argc > 1 ? app.arguments().at(1).toInt() : 12;
    if (!renderOrbit(dir,total)) return 6;
    engine.rootContext()->setContextProperty("batchTotal", total);
    engine.loadData(R"(
        import QtQuick
        import Manduo
        Window {
            width: 1040; height: 620; visible: true; color: "#191a1d"
            property int started: 0
            property int shown: 0
            property int ends: 0
            property real sampledRate: 0
            Rectangle {
                id: viewer; x: 310; y: 30; color: "#090a0c"
                width: batchTotal > 20 ? 485 : 540
                height: batchTotal > 20 ? 256 : 340
            }
            MdMotionFlow {
                anchors.fill: parent; id: flow
                poolImport: testPool
                sourceItem: viewer
                targetFor: i => i === 4 ? Qt.rect(0,0,0,0) : Qt.rect(30 + 130 * (i % 2), 40 + Math.floor(i/2) * 80, 120, 64)
                onLaunching: i => {
                    if (i === started) ++started
                    if (i === 0) {
                        flow.updateThumb("asset-0", fixture)
                        flow.updateThumb("asset-0", fixture)
                    }
                }
                onLanded: i => { if (i === shown) ++shown }
                onFinished: ++ends
            }
            Component.onCompleted: flow.prepare(12)
            function run() {
                const rows = []
                for(let i = 0; i < 12; ++i)
                    rows.push({id:"asset-" + i, kind: ["video","image","audio","caption"][i%4],
                               thumbUrl:i === 0 ? "" : fixture, label: "Scene " + i})
                flow.play(rows, batchTotal)
                flow.updateThumb("unknown", fixture)
                sampledRate = flow.launchRate
            }
            function cancel() { flow.prepare(2); run(); flow.stop() }
        }
    )");
    if (engine.rootObjects().isEmpty()) return 3;
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    const auto cards = namedItems(window->contentItem(), "motionBurst");
    const auto beams = namedItems(window->contentItem(), "motionBeam");
    if (cards.size() != 8 || beams.size() != 8) return 4;
    QTimer::singleShot(250, window, [window] { QMetaObject::invokeMethod(window, "run"); });
    QTimer::singleShot(15000, window, [] { QCoreApplication::exit(5); });
    bool drawing = false, holding = false, erasing = false;
    int maxBeams = 0;
    QElapsedTimer elapsed;
    elapsed.start();
    qint64 popStart=-1, lineStart=-1, lineEnd=-1, shrinkEnd=-1;
    QSet<QPoint> starts;
    bool intact = true, sawPop = false, sawShrink = false, sawPlaceholder=false, sawDisc=false;
    QTimer observe;
    QObject::connect(&observe, &QTimer::timeout, window, [&] {
        int links = 0;
        for (auto *beam : beams) {
            if (!beam->isVisible()) continue;
            ++links;
            auto *burst = qobject_cast<QQuickItem *>(beam->parent());
            if (!burst || burst->objectName() != "motionBurst") { intact = false; continue; }
            if (burst->property("indexInQueue").toInt()==0 && lineStart<0) lineStart=elapsed.elapsed();
            const auto origin = QPointF(burst->property("originX").toReal(), burst->property("originY").toReal());
            if (pool && burst->property("indexInQueue").toInt() == 0) {
                const auto ms = burst->property("beamTime").toReal() * 1700.;
                const auto t = beam->property("t").toReal();
                const auto u = beam->property("u").toReal();
                const QPointF head(beam->property("headX").toReal(), beam->property("headY").toReal());
                const QPointF tail(beam->property("tailX").toReal(), beam->property("tailY").toReal());
                if (ms < 1000) drawing |= t > .2 && t < .8 && tail == origin;
                else {
                    intact &= QLineF(head, QPointF(90,72)).length() < .01;
                    if (ms < 1100) holding |= t == 1 && u == 0;
                    else erasing |= u > .2 && u < .8 && tail != origin && tail != head;
                }
            }
            starts.insert(origin.toPoint());
            auto *card = namedItems(burst, "motionCard").first();
            const auto center = card->position() + QPointF(card->width(), card->height()) / 2;
            intact &= card->isVisible() && qFuzzyCompare(card->scale(), 1.) &&
                QLineF(origin, center).length() < .01 && burst->property("indexInQueue").toInt() != 4;
        }
        for (auto *burst : cards) {
            if (burst->property("indexInQueue").toInt()==0 && burst->isVisible()) {
                if (popStart<0) popStart=elapsed.elapsed();
                if (burst->property("tail").toReal()>0 && lineEnd<0) lineEnd=elapsed.elapsed();
            }
            if (!burst->isVisible()) continue;
            const auto *card=namedItems(burst,"motionCard").first();
            intact &= card->width()>0 && qFuzzyCompare(card->width(),card->height());
            if (burst->property("indexInQueue").toInt()==0) {
                auto *planet=card->findChild<MotionPlanet *>("motionPlanet");
                if (!planet) { intact=false; continue; }
                if (!planet->ready()) sawPlaceholder=true;
                else if (!sawDisc) {
                    QImage disc(planet->size().toSize(),QImage::Format_ARGB32_Premultiplied);
                    disc.fill(Qt::transparent);
                    QPainter painter(&disc);
                    planet->paint(&painter);
                    painter.end();
                    const int side=disc.width();
                    sawDisc=disc.save(dir+"/planet.png") && qAlpha(disc.pixel(side/2,side/2))==255;
                    for (int x : {side/8,side*7/8}) for (int y : {side/8,side*7/8})
                        intact &= qAlpha(disc.pixel(x,y))==0;
                }
            }
            const auto scale = card->scale();
            sawPop |= scale > 1.04;
            sawShrink |= burst->property("tail").toReal() > 0 && scale < .99;
        }
        if (lineEnd>=0 && shrinkEnd<0 && cards.first()->property("indexInQueue").toInt()!=0)
            shrinkEnd=elapsed.elapsed();
        if (links > maxBeams) {
            maxBeams = links;
            window->grabWindow().save(dir + "/active.png");
        }
        if (window->property("ends").toInt() == 0) return;
        observe.stop();
        const auto rate = window->property("sampledRate").toReal();
        const bool ok = (!pool || (drawing && holding && erasing && lineEnd-lineStart >= 1600)) &&
                        (total > 20 ? rate > 1. : rate == 1.) &&
                        window->property("started").toInt() == 12 && window->property("shown").toInt() == 12 &&
                        window->property("ends").toInt() == 1 && maxBeams >= 3 && maxBeams <= 4 && intact &&
                        lineStart-popStart >= 340 && lineEnd-lineStart >= 730 && shrinkEnd-lineEnd >= 180 &&
                        starts.size() == 11 && sawPop && sawShrink && sawPlaceholder && sawDisc;
        qInfo() << "started" << window->property("started") << "landed" << window->property("shown")
                << "ends" << window->property("ends") << "links" << maxBeams << "origins" << starts.size()
                << "pinned" << intact << "placeholder" << sawPlaceholder << "disc" << sawDisc
                << "pop" << sawPop << "shrink" << sawShrink << "rate" << rate
                << "pop/beam/shrink ms" << lineStart-popStart << lineEnd-lineStart << shrinkEnd-lineEnd;
        QMetaObject::invokeMethod(window, "cancel");
        QTimer::singleShot(600, window, [window,ok] {
            QCoreApplication::exit(ok && window->property("ends").toInt() == 1 ? 0 : 1);
        });
    });
    observe.start(12);
    return app.exec();
}
