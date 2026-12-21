#pragma once

#include <QColor>
#include <QImage>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QVector>
#include <QWidget>

#include <optional>
#include <functional>

struct Trace {
    struct Probe {
        std::size_t decision;
        std::size_t symbol;
        int tone;
        std::optional<QPointF> sent;
    };
    QString name;
    QColor color;
    QVector<QPointF> points;
    Qt::PenStyle pen = Qt::SolidLine;
    bool dots = false;
    bool dotOnly = false;
    bool stems = false;
    bool reference = false;
    int modulationOrder = 0;
    QVector<Probe> probes;
};

class Plot final : public QWidget {
public:
    enum class Axes { independent, iq };
    explicit Plot(QWidget* parent = nullptr);
    static QRectF dataExtent(const QVector<Trace>& traces);

    void setPlot(const QString& title, const QString& subtitle, const QString& xLabel, const QString& yLabel,
                 QVector<Trace> traces, std::optional<QRectF> domain = {}, bool logLabels = false,
                 bool keepScale = false, Axes axes = Axes::independent);
    void resetScale();
    void setDensity(QImage image) { density_ = std::move(image); update(); }
    QRectF visibleDomain() const { return view_; }
    void enableRealtimeDrawing() { realtimeDrawing_ = true; }
    double peakPaintMs() const { return peakPaintMs_; }
    std::function<void(std::size_t)> probeSelected;

protected:
    void paintEvent(QPaintEvent*) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent*) override;
    void wheelEvent(QWheelEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    QRectF graphRect() const;
    QPointF toScreen(const QPointF& point, const QRectF& plot) const;
    QPointF toData(const QPointF& point, const QRectF& plot) const;
    bool paintProbe(QPainter& painter, const QRectF& plot) const;
    const Trace* closestProbe(QPointF position,const QRectF& plot,qsizetype& index) const;

    QString title_;
    QString subtitle_;
    QString xLabel_;
    QString yLabel_;
    QVector<Trace> traces_;
    QImage density_;
    QRectF domain_;
    QRectF view_;
    std::optional<QPointF> cursor_;
    bool logLabels_ = false;
    Axes axes_ = Axes::independent;
    bool realtimeDrawing_ = false;
    double peakPaintMs_ = 0;
};
