#include "plot.hpp"

#include <QFontMetrics>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWheelEvent>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace {

const QColor panel("#112134");
const QColor edge("#263c55");
const QColor grid("#22364c");
const QColor text("#edf4ff");
const QColor secondary("#9cb0c8");

double tickStep(double span, int count)
{
    const double raw = span / count;
    const double order = std::pow(10, std::floor(std::log10(raw)));
    const double digit = raw / order;
    for (const double candidate : {1., 2., 2.5, 5., 10.}) {
        if (digit <= candidate) {
            return candidate * order;
        }
    }
    return 10 * order;
}

QString tick(double value)
{
    return QString::number(std::abs(value) < 1e-10 ? 0 : value, 'g', 4);
}

QString logTick(double value)
{
    const int exponent = qRound(value);
    const QString digits = QStringLiteral("⁰¹²³⁴⁵⁶⁷⁸⁹");
    QString mark = exponent < 0 ? QStringLiteral("⁻") : QString{};
    for (const QChar digit : QString::number(std::abs(exponent))) {
        mark += digits.at(digit.digitValue());
    }
    return QStringLiteral("10") + mark;
}

} // namespace

QRectF Plot::dataExtent(const QVector<Trace>& traces)
{
    double xMin = std::numeric_limits<double>::infinity();
    double yMin = xMin;
    double xMax = -xMin;
    double yMax = -xMin;
    for (const auto& trace : traces) {
        for (const auto& point : trace.points) {
            if (std::isfinite(point.x()) && std::isfinite(point.y())) {
                xMin = std::min(xMin, point.x());
                xMax = std::max(xMax, point.x());
                yMin = std::min(yMin, point.y());
                yMax = std::max(yMax, point.y());
            }
        }
    }
    if (!std::isfinite(xMin)) {
        return {0, -1, 1, 2};
    }
    if (xMax == xMin) {
        xMax += 1;
    }
    const double yMargin = std::max((yMax - yMin) * 0.11, std::abs(yMax) * 0.035 + 1e-9);
    return {xMin, yMin - yMargin, xMax - xMin, yMax - yMin + 2 * yMargin};
}

Plot::Plot(QWidget* parent) : QWidget(parent)
{
    setMouseTracking(true);
    setMinimumSize(280, 200);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void Plot::setPlot(const QString& title, const QString& subtitle, const QString& xLabel, const QString& yLabel,
                   QVector<Trace> traces, std::optional<QRectF> domain, bool logLabels, bool keepScale)
{
    title_ = title;
    subtitle_ = subtitle;
    xLabel_ = xLabel;
    yLabel_ = yLabel;
    traces_ = std::move(traces);
    density_ = {};
    const auto next = domain ? *domain : dataExtent(traces_);
    if (keepScale && !domain_.isEmpty() && !view_.isEmpty()) {
        const double xRatio = next.width() / domain_.width();
        const double yRatio = next.height() / domain_.height();
        view_ = {next.left() + (view_.left() - domain_.left()) * xRatio,
                 next.top() + (view_.top() - domain_.top()) * yRatio,
                 view_.width() * xRatio, view_.height() * yRatio};
    } else {
        view_ = next;
        cursor_.reset();
    }
    domain_ = next;
    logLabels_ = logLabels;
    update();
}

void Plot::resetScale()
{
    view_ = domain_;
    update();
}

QRectF Plot::graphRect() const
{
    return QRectF(rect()).adjusted(69, 72, -25, -48);
}

QPointF Plot::toScreen(const QPointF& point, const QRectF& plot) const
{
    return {plot.left() + (point.x() - view_.left()) * plot.width() / view_.width(),
            plot.bottom() - (point.y() - view_.top()) * plot.height() / view_.height()};
}

QPointF Plot::toData(const QPointF& point, const QRectF& plot) const
{
    return {view_.left() + (point.x() - plot.left()) * view_.width() / plot.width(),
            view_.top() + (plot.bottom() - point.y()) * view_.height() / plot.height()};
}

void Plot::paintEvent(QPaintEvent*)
{
    const auto began = std::chrono::steady_clock::now();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(edge);
    p.setBrush(panel);
    p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 12, 12);

    QFont heading = font();
    heading.setBold(true);
    heading.setPixelSize(16);
    p.setFont(heading);
    p.setPen(text);
    p.drawText(QRectF(20, 12, width() - 40, 23), Qt::AlignVCenter, title_);
    QFont detail = font();
    detail.setPixelSize(12);
    p.setFont(detail);
    p.setPen(secondary);
    p.drawText(QRectF(20, 35, width() - 40, 18), Qt::AlignVCenter, subtitle_);

    const auto plot = graphRect();
    if (traces_.isEmpty() || view_.isEmpty()) {
        p.drawText(plot, Qt::AlignCenter, QStringLiteral("等待实验数据"));
        return;
    }

    qreal legendRight = width() - 22;
    for (auto it = traces_.crbegin(); it != traces_.crend(); ++it) {
        if (it->name.isEmpty()) {
            continue;
        }
        const auto labelWidth = p.fontMetrics().horizontalAdvance(it->name);
        legendRight -= labelWidth;
        p.setPen(secondary);
        p.drawText(QPointF(legendRight, 31), it->name);
        p.setPen(QPen(it->color, 2, it->pen));
        p.drawLine(QPointF(legendRight - 19, 27), QPointF(legendRight - 6, 27));
        legendRight -= 34;
    }

    p.setPen(secondary);
    p.drawText(QRectF(12, 53, 92, 16), Qt::AlignLeft | Qt::AlignVCenter, yLabel_);
    p.drawText(QRectF(plot.left(), height() - 23, plot.width(), 16), Qt::AlignHCenter, xLabel_);
    const double dx = tickStep(view_.width(), std::max(2, static_cast<int>(plot.width()) / 82));
    const double dy = logLabels_ ? std::max(1.0, tickStep(view_.height(), 5)) : tickStep(view_.height(), 5);
    for (double x = std::ceil(view_.left() / dx - 1e-10) * dx; x <= view_.right() + dx * 1e-8; x += dx) {
        const auto position = toScreen({x, 0}, plot).x();
        p.setPen(grid);
        p.drawLine(QPointF(position, plot.top()), QPointF(position, plot.bottom()));
        p.setPen(secondary);
        p.drawText(QRectF(position - 34, plot.bottom() + 5, 68, 18), Qt::AlignHCenter, tick(x));
    }
    for (double y = std::ceil(view_.top() / dy - 1e-10) * dy; y <= view_.bottom() + dy * 1e-8; y += dy) {
        const auto position = toScreen({0, y}, plot).y();
        p.setPen(std::abs(y) < 1e-10 ? edge.lighter(125) : grid);
        p.drawLine(QPointF(plot.left(), position), QPointF(plot.right(), position));
        p.setPen(secondary);
        p.drawText(QRectF(10, position - 9, plot.left() - 18, 18), Qt::AlignRight | Qt::AlignVCenter,
                   logLabels_ ? logTick(y) : tick(y));
    }
    p.setPen(edge);
    p.drawRect(plot);

    p.save();
    p.setClipRect(plot.adjusted(-1, -1, 1, 1));
    if (!density_.isNull()) {
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(QRectF(toScreen({domain_.left(), domain_.bottom()}, plot),
                           toScreen({domain_.right(), domain_.top()}, plot)), density_);
    }
    if (realtimeDrawing_) p.setRenderHint(QPainter::Antialiasing, false);
    for (const auto& trace : traces_) {
        p.setPen(QPen(trace.color, trace.dotOnly || realtimeDrawing_ ? 1 : 1.6, trace.pen));
        const qreal radius = trace.dotOnly ? 3.2 : 2.8;
        if (trace.stems) {
            for (const auto& point : trace.points) {
                if (point.x() >= view_.left() && point.x() <= view_.right() && std::isfinite(point.y())) {
                    p.drawLine(toScreen({point.x(), 0}, plot), toScreen(point, plot));
                }
            }
            continue;
        }
        if (!trace.dotOnly) {
            if (realtimeDrawing_) {
                QVector<QPoint> pixels;
                pixels.reserve(trace.points.size());
                for (const auto& point : trace.points) {
                    if (std::isfinite(point.y())) pixels.append(toScreen(point, plot).toPoint());
                    else {
                        p.drawPolyline(pixels.constData(), static_cast<int>(pixels.size()));
                        pixels.clear();
                    }
                }
                p.drawPolyline(pixels.constData(), static_cast<int>(pixels.size()));
            } else {
                QPainterPath path;
                bool first = true;
                for (const auto& point : trace.points) {
                    if (!std::isfinite(point.y())) {
                        first = true;
                        continue;
                    }
                    if (first) {
                        path.moveTo(toScreen(point, plot));
                        first = false;
                    } else {
                        path.lineTo(toScreen(point, plot));
                    }
                }
                p.setBrush(Qt::NoBrush);
                p.drawPath(path);
            }
        }
        if (trace.dots || trace.dotOnly) {
            p.setBrush(trace.pen == Qt::DashLine ? panel : trace.color);
            for (const auto& point : trace.points) {
                if (std::isfinite(point.y())) {
                    p.drawEllipse(toScreen(point, plot), radius, radius);
                }
            }
        }
    }
    p.restore();

    if (cursor_ && plot.contains(*cursor_)) {
        const QPointF cursorData = toData(*cursor_, plot);
        p.setPen(QPen(secondary, 1, Qt::DotLine));
        p.drawLine(QPointF(cursor_->x(), plot.top()), QPointF(cursor_->x(), plot.bottom()));
        p.drawLine(QPointF(plot.left(), cursor_->y()), QPointF(plot.right(), cursor_->y()));
        const QString location = QStringLiteral("%1   /   %2").arg(tick(cursorData.x()),
            logLabels_ ? QString::number(std::pow(10, cursorData.y()), 'g', 3) : tick(cursorData.y()));
        const int labelWidth = p.fontMetrics().horizontalAdvance(location) + 16;
        const QPointF anchor(std::clamp(cursor_->x() + 8, plot.left(), plot.right() - labelWidth),
                             std::clamp(cursor_->y() - 28, plot.top(), plot.bottom() - 23));
        const QRectF tip(anchor, QSizeF(labelWidth, 23));
        p.setBrush(QColor("#091525"));
        p.setPen(edge);
        p.drawRoundedRect(tip, 5, 5);
        p.setPen(text);
        p.drawText(tip, Qt::AlignCenter, location);
    }
    if (realtimeDrawing_) {
        p.end();
        peakPaintMs_ = std::max(peakPaintMs_, std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - began).count());
    }
}

void Plot::mouseMoveEvent(QMouseEvent* event)
{
    cursor_ = event->position();
    update();
}

void Plot::leaveEvent(QEvent*)
{
    cursor_.reset();
    update();
}

void Plot::wheelEvent(QWheelEvent* event)
{
    const auto frame = graphRect();
    if (view_.isEmpty() || !frame.contains(event->position())) {
        event->ignore();
        return;
    }
    const QPointF pivot = toData(event->position(), frame);
    const double factor = std::pow(0.80, event->angleDelta().y() / 120.0);
    const double width = std::clamp(view_.width() * factor, domain_.width() / 25, domain_.width());
    const double height = std::clamp(view_.height() * factor, domain_.height() / 25, domain_.height());
    const double left = pivot.x() - (pivot.x() - view_.left()) * width / view_.width();
    const double top = pivot.y() - (pivot.y() - view_.top()) * height / view_.height();
    view_ = {std::clamp(left, domain_.left(), domain_.right() - width),
             std::clamp(top, domain_.top(), domain_.bottom() - height), width, height};
    event->accept();
    update();
}

void Plot::mouseDoubleClickEvent(QMouseEvent* event)
{
    resetScale();
    event->accept();
}
