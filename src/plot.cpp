#include "lab_theme.hpp"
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

// Do not infer separate I/Q gains from the extrema of a short burst. In
// particular a nearly noiseless BPSK burst can have almost no Q spread.
QRectF constellationExtent(const QVector<Trace>& traces)
{
    double peak = 0;
    for (const auto& trace : traces)
        for (const auto& point : trace.points)
            if (std::isfinite(point.x()) && std::isfinite(point.y()))
                peak = std::max({peak, std::abs(point.x()), std::abs(point.y())});
    const double radius = std::max(1.25, std::ceil(peak * 1.08 * 4) / 4);
    return {-radius, -radius, 2 * radius, 2 * radius};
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
                   QVector<Trace> traces, std::optional<QRectF> domain, bool logLabels, bool keepScale,
                   Axes axes)
{
    title_ = title;
    subtitle_ = subtitle;
    xLabel_ = xLabel;
    yLabel_ = yLabel;
    traces_ = std::move(traces);
    density_ = {};
    const auto next = axes == Axes::iq ? constellationExtent(traces_) : domain ? *domain : dataExtent(traces_);
    if (keepScale && axes == axes_ && !domain_.isEmpty() && !view_.isEmpty()) {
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
    axes_ = axes;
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
    auto area = QRectF(rect()).adjusted(69, 72, -25, -48);
    if (axes_ == Axes::iq) {
        const auto center = area.center();
        const auto side = std::min(area.width(), area.height());
        area.setSize({side, side});
        area.moveCenter(center);
    }
    return area;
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

const Trace* Plot::closestProbe(QPointF position,const QRectF& plot,qsizetype& index) const
{
    const Trace* selected = nullptr;
    double best = 9 * 9;
    for (const auto& trace : traces_) {
        for (qsizetype i=0; i<trace.probes.size(); ++i) {
            if (!view_.contains(trace.points[i])) continue;
            const auto delta = toScreen(trace.points[i],plot) - position;
            const double distance = QPointF::dotProduct(delta,delta);
            if (distance < best) {
                best = distance;
                selected = &trace;
                index = i;
            }
        }
    }
    return selected;
}

void Plot::mousePressEvent(QMouseEvent* event)
{
    if(probeSelected && axes_==Axes::iq && event->button()==Qt::LeftButton) {
        qsizetype i=0;
        if(const auto* trace=closestProbe(event->position(),graphRect(),i)) {
            probeSelected(trace->probes[i].decision);
            event->accept();
            return;
        }
    }
    QWidget::mousePressEvent(event);
}

bool Plot::paintProbe(QPainter& painter, const QRectF& plot) const
{
    qsizetype index=0;
    const auto* selected=closestProbe(*cursor_,plot,index);
    if (!selected) return false;
    const auto& probe = selected->probes[index];
    const auto sample = selected->points[index];
    const auto screen = toScreen(sample,plot);
    QString heading = QStringLiteral("%1 · 符号 %2").arg(selected->name).arg(probe.symbol);
    if (probe.tone) heading += QStringLiteral(" · k = %1").arg(probe.tone);
    QStringList lines{heading, QStringLiteral("I %1    Q %2").arg(tick(sample.x()),tick(sample.y()))};
    painter.save();
    painter.setClipRect(plot);
    const auto& text=labtheme::colors().text;
    painter.setPen(QPen(text,1.4));
    painter.setBrush(Qt::NoBrush);
    painter.drawEllipse(screen,5,5);
    if (probe.sent) {
        const auto ideal = *probe.sent;
        painter.drawLine(toScreen(ideal,plot),screen);
        lines << QStringLiteral("发送 (%1, %2)").arg(tick(ideal.x()),tick(ideal.y()))
              << QStringLiteral("|误差| %1").arg(tick(QLineF(sample,ideal).length()));
    }
    painter.restore();
    const auto metrics = painter.fontMetrics();
    int w = 0;
    for (const auto& line : lines) w = std::max(w,metrics.horizontalAdvance(line));
    w += 24;
    const int h = static_cast<int>(lines.size()) * metrics.lineSpacing() + 16;
    const double x = screen.x() + 14 + w < width()-6 ? screen.x()+14 : std::max(6.,screen.x()-14-w);
    const double y = std::clamp(screen.y()-h/2, 6., std::max(6.,height()-h-6.));
    painter.setPen(labtheme::signalColor(selected->color));
    painter.setBrush(labtheme::colors().field);
    painter.drawRoundedRect(QRectF(x,y,w,h),6,6);
    painter.setPen(text);
    painter.drawText(QRectF(x+12,y+8,w-24,h-16),Qt::AlignVCenter | Qt::AlignLeft,lines.join('\n'));
    return true;
}

void Plot::paintEvent(QPaintEvent*)
{
    const auto& palette=labtheme::colors();
    const auto &panel=palette.surface,&edge=palette.border,&grid=palette.grid,&text=palette.text,&secondary=palette.muted;
    const auto began = std::chrono::steady_clock::now();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(edge);
    p.setBrush(panel);
    p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 12, 12);
    p.setBrush(Qt::NoBrush);

    const bool iq = axes_ == Axes::iq;
    QFont heading = font();
    heading.setBold(true);
    heading.setPixelSize(16);
    p.setFont(heading);
    const int titleEnd = 32 + p.fontMetrics().horizontalAdvance(title_);
    p.setPen(text);
    p.drawText(QRectF(20, 12, width() - 40, 23), Qt::AlignVCenter, title_);
    QFont detail = font();
    detail.setPixelSize(12);
    p.setFont(detail);
    p.setPen(secondary);
    p.drawText(QRectF(20, 35, width() - 40, 18), Qt::AlignVCenter,
               p.fontMetrics().elidedText(subtitle_, Qt::ElideRight, width() - 40));

    const auto plot = graphRect();
    if (traces_.isEmpty() || view_.isEmpty()) {
        p.drawText(plot, Qt::AlignCenter, iq ? QStringLiteral("无可用样点") : QStringLiteral("等待实验数据"));
        return;
    }

    qreal legendRight = width() - 22;
    for (auto it = traces_.crbegin(); it != traces_.crend(); ++it) {
        if (it->name.isEmpty()) {
            continue;
        }
        const auto labelWidth = p.fontMetrics().horizontalAdvance(it->name);
        if (iq && legendRight - labelWidth - 20 < titleEnd) break;
        legendRight -= labelWidth;
        p.setPen(secondary);
        p.drawText(QPointF(legendRight, 31), it->name);
        p.setPen(QPen(labtheme::signalColor(it->color), 2, it->pen));
        if (iq) {
            if (!it->reference) p.setBrush(labtheme::signalColor(it->color));
            const qreal r = it->reference ? 4.5 : 2.25;
            p.drawEllipse(QPointF(legendRight - 12, 27), r, r);
            p.setBrush(Qt::NoBrush);
        } else p.drawLine(QPointF(legendRight - 19, 27), QPointF(legendRight - 6, 27));
        legendRight -= 34;
    }

    p.setPen(secondary);
    p.drawText(QRectF(plot.left()-57, plot.top()-19, 92, 16), Qt::AlignLeft | Qt::AlignVCenter, yLabel_);
    p.drawText(QRectF(plot.left(), plot.bottom()+25, plot.width(), 16), Qt::AlignHCenter, xLabel_);
    const int minTicks = iq && view_ == domain_ ? 4 : 2;
    const double dx = tickStep(view_.width(), std::max(minTicks, static_cast<int>(plot.width()) / (iq ? 54 : 82)));
    const double dy = iq ? dx : logLabels_ ? std::max(1.0, tickStep(view_.height(), 5)) : tickStep(view_.height(), 5);
    for (double x = std::ceil(view_.left() / dx - 1e-10) * dx; x <= view_.right() + dx * 1e-8; x += dx) {
        const auto position = toScreen({x, 0}, plot).x();
        p.setPen(iq && std::abs(x) < 1e-10 ? palette.disabled : grid);
        p.drawLine(QPointF(position, plot.top()), QPointF(position, plot.bottom()));
        p.setPen(secondary);
        p.drawText(QRectF(position - 34, plot.bottom() + 5, 68, 18), Qt::AlignHCenter, tick(x));
    }
    for (double y = std::ceil(view_.top() / dy - 1e-10) * dy; y <= view_.bottom() + dy * 1e-8; y += dy) {
        const auto position = toScreen({0, y}, plot).y();
        p.setPen(std::abs(y) < 1e-10 ? (iq ? palette.disabled : edge) : grid);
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
    if (realtimeDrawing_ && !iq) p.setRenderHint(QPainter::Antialiasing, false);
    for (const auto& trace : traces_) {
        if (iq) {
            // An open ring leaves even a coincident, noiseless sample visible.
            const qreal r = trace.reference ? std::clamp(plot.width()/80., 3.5, 6.) : 2.1;
            p.setBrush(trace.reference ? QBrush(Qt::NoBrush) : QBrush(labtheme::signalColor(trace.color)));
            p.setPen(trace.reference ? QPen(labtheme::signalColor(trace.color), 1.65) : QPen(Qt::NoPen));
            for (const auto& point : trace.points) {
                if (view_.contains(point)) p.drawEllipse(toScreen(point, plot), r, r);
            }
            continue;
        }
        p.setPen(QPen(labtheme::signalColor(trace.color), trace.dotOnly || realtimeDrawing_ ? 1 : 1.6, trace.pen));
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
            p.setBrush(trace.pen == Qt::DashLine ? panel : labtheme::signalColor(trace.color));
            for (const auto& point : trace.points) {
                if (std::isfinite(point.y())) {
                    p.drawEllipse(toScreen(point, plot), radius, radius);
                }
            }
        }
    }
    p.restore();

    if (cursor_ && plot.contains(*cursor_) && !(iq && paintProbe(p,plot))) {
        const QPointF cursorData = toData(*cursor_, plot);
        p.setPen(QPen(secondary, 1, Qt::DotLine));
        p.drawLine(QPointF(cursor_->x(), plot.top()), QPointF(cursor_->x(), plot.bottom()));
        p.drawLine(QPointF(plot.left(), cursor_->y()), QPointF(plot.right(), cursor_->y()));
        const QString location = QStringLiteral("%1   /   %2").arg(tick(cursorData.x()),
            logLabels_ ? QString::number(std::pow(10, cursorData.y()), 'g', 3) : tick(cursorData.y()));
        const int labelWidth = p.fontMetrics().horizontalAdvance(location) + 16;
        const QPointF anchor(std::clamp(cursor_->x() + 8, plot.left(), std::max(plot.left(),plot.right() - labelWidth)),
                             std::clamp(cursor_->y() - 28, plot.top(), plot.bottom() - 23));
        const QRectF tip(anchor, QSizeF(labelWidth, 23));
        p.setBrush(labtheme::colors().field);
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
