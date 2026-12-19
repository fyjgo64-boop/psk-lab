#pragma once

#include <QColor>
#include <QImage>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QVector>
#include <QWidget>

#include <optional>

struct Trace {
    QString name;
    QColor color;
    QVector<QPointF> points;
    Qt::PenStyle pen = Qt::SolidLine;
    bool dots = false;
    bool dotOnly = false;
    bool stems = false;
};

class Plot final : public QWidget {
public:
    explicit Plot(QWidget* parent = nullptr);
    static QRectF dataExtent(const QVector<Trace>& traces);

    void setPlot(const QString& title, const QString& subtitle, const QString& xLabel, const QString& yLabel,
                 QVector<Trace> traces, std::optional<QRectF> domain = {}, bool logLabels = false,
                 bool keepScale = false);
    void resetScale();
    void setDensity(QImage image) { density_ = std::move(image); update(); }
    QRectF visibleDomain() const { return view_; }
    void enableRealtimeDrawing() { realtimeDrawing_ = true; }
    double peakPaintMs() const { return peakPaintMs_; }

protected:
    void paintEvent(QPaintEvent*) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent*) override;
    void wheelEvent(QWheelEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    QRectF graphRect() const;
    QPointF toScreen(const QPointF& point, const QRectF& plot) const;
    QPointF toData(const QPointF& point, const QRectF& plot) const;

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
    bool realtimeDrawing_ = false;
    double peakPaintMs_ = 0;
};
