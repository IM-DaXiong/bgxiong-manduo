#pragma once

#include <QQuickPaintedItem>
#include <QImage>
#include <QUrl>
#include <QtQml/qqmlregistration.h>
#include <QVariantMap>
#include <QVector3D>
#include <array>
#include <vector>

// All coordinates live in the source monitor. No project, media or model access.
class MotionFlow : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(qreal cardSpan READ cardSpan NOTIFY cardSpanChanged)
public:
    explicit MotionFlow(QQuickItem *parent = nullptr);
    Q_INVOKABLE QVariantMap configure(int count, const QColor &accent);
    Q_INVOKABLE void setAssetCount(int count);
    Q_INVOKABLE void advance(qreal milliseconds);
    Q_INVOKABLE QPointF pickAnchor();
    qreal cardSpan() const;
    void paint(QPainter *painter) override;
signals:
    void cardSpanChanged();

private:
    struct Particle {
        qreal phase, speed, distance, radius, elevation;
        int tint;
    };
    struct Projection { QPointF point; qreal depth, scale; };
    void orientGalaxy();
    Projection project(const Particle &particle) const;
    QVector3D axisX_, axisY_, axisZ_;
    std::vector<Particle> particles_;
    struct Star {
        QPointF position;
        qreal startDepth, farDepth, light;
        int tint;
    };
    void paintFlight(QPainter &p);
    std::vector<Star> stars_;
    std::array<QImage,3> dust_;
    qreal flightSeconds_ = 0;
    QList<QPointF> anchors_;
    QVariantMap settings_;
    QColor accent_;
    qreal angle_ = 0;
    qreal batchScale_ = 1;
};

// Only consumes an already generated thumbnail. Uses the same circle and
// atmosphere on the software, D3D and OpenGL scene graphs.
class MotionPlanet : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QUrl source READ source WRITE setSource NOTIFY sourceChanged)
    Q_PROPERTY(QColor tint READ tint WRITE setTint NOTIFY tintChanged)
    Q_PROPERTY(bool ready READ ready NOTIFY readyChanged)
public:
    explicit MotionPlanet(QQuickItem *parent = nullptr) : QQuickPaintedItem(parent) {}
    QUrl source() const { return source_; }
    QColor tint() const { return tint_; }
    bool ready() const { return !thumbnail_.isNull(); }
    void setSource(const QUrl &source);
    void setTint(const QColor &tint);
    void paint(QPainter *painter) override;
signals:
    void sourceChanged();
    void tintChanged();
    void readyChanged();
private:
    QUrl source_;
    QColor tint_;
    QImage thumbnail_;
    quint64 generation_ = 0;
};
