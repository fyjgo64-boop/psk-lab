#include "eye_plot.hpp"
#include "plot.hpp"
#include "signal_report.hpp"

#include <QComboBox>
#include <QJsonArray>
#include <algorithm>
#include <cmath>

namespace {
using psk::EyeStage;
using psk::EyeWindow;
const QStringList stages{QStringLiteral("判决输入 · 同步后"), QStringLiteral("定时后 · 载波校正前"),
                         QStringLiteral("接收滤波 · 标称时钟"), QStringLiteral("发送成形")};
const char* const codes[]{"decision", "before-carrier", "nominal-clock", "transmit"};

QString number(std::optional<double> v)
{
    return v ? QString::number(*v, 'f', 3) : QStringLiteral("—");
}

QJsonValue value(std::optional<double> v)
{
    return v ? QJsonValue(*v) : QJsonValue(QJsonValue::Null);
}

// Histogram of crossings through each display column, not a point count
// biased by sample rate. The horizontal grid is independent of Qt resizing.
QImage histogram(const EyeWindow& eye, double limit)
{
    constexpr int w = 641, h = 301;
    std::vector<unsigned short> bins(w*h);
    unsigned short peak = 1;
    for (const auto& trace : eye.traces()) {
        const auto& ys = trace.samples;
        if (ys.empty()) continue;
        for (int x = 0; x < w; ++x) {
            const double t = double(x) * (ys.size()-1)/(w-1);
            const int i = std::min(int(t), int(ys.size())-2);
            const double y = ys[i] + (ys[i+1] - ys[i]) * (t-i);
            const int row = std::clamp(qRound((1. - y/limit) * (h-1) * .5), 0, h-1);
            peak = std::max(peak, ++bins[row*w+x]);
        }
    }
    QImage image(w,h,QImage::Format_ARGB32);
    image.fill(Qt::transparent);
    std::vector<QRgb> palette(peak+1);
    for (int count = 1; count <= peak; ++count) {
        const double t = std::log1p(count)/std::log1p(peak);
        palette[count] = qRgba(int(41+175*t*t), int(127+128*t), int(222-47*t), int(87+168*t));
    }
    for (int y=0; y<h; ++y) {
        auto* row = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x=0; x<w; ++x) row[x]=palette[bins[y*w+x]];
    }
    return image;
}
}

void addEyeStages(QComboBox& combo)
{
    for (int i=0; i<stages.size(); ++i) {
        combo.addItem(stages[i]);
        combo.setItemData(i,i,Qt::UserRole+1);
    }
}

QString eyeTitle(const EyeWindow& eye)
{
    auto name = stages[int(eye.stage())];
    if (eye.stage()==EyeStage::decision) {
        if (eye.syncMode()==psk::SyncMode::open) name=QStringLiteral("判决输入 · 开环");
        if (eye.syncMode()==psk::SyncMode::ideal) name=QStringLiteral("判决输入 · 理想同步");
    }
    return QStringLiteral("%1 路眼图 · %2").arg(eye.quadrature() ? "Q" : "I", name);
}

QString eyeHelp()
{
    return QStringLiteral("橙点为当前节点中心值，原点为当前抽样时刻。按发送分量正负分组，眼高为正组最小值减负组最大值，"
        "零门限裕量取最差有符号距离。8PSK 只测中央极性眼。PSK 判决裕量取实际复判决点到发送扇区两侧边界的最小有符号距离。\n"
        "对照左图保留原始增益，右图包含接收机实际执行的增益和相位校正。两图使用相同的接收定时。\n"
        "眼宽为所有完整轨迹在零门限下围绕中心的公共开口。最佳偏移在 ±0.5 T 内最大化最差裕量。"
        "交叉为右半窗单次过零的平均时刻，抖动为这些时刻的总体标准差。时间量单位为 T。\n"
        "闭眼时不估计交叉和抖动。缺少两种极性、完整边沿或足够过零时显示 —。中心值含帧边缘，轨迹只取完整窗口。"
        "余辉保留最近 1024 个中心，亮度表示轨迹密度。");
}

QString eyeSummary(const EyeWindow& eye)
{
    const auto m = eye.measure();
    auto summary = QStringLiteral("极性眼高 %1   ·   零门限裕量 %2   ·   眼宽 %3 T   ·   最佳偏移 %4 T   ·   交叉 %5 T   ·   RMS 抖动 %6 T")
        .arg(number(m.height), number(m.margin), number(m.width), number(m.bestOffset),
             number(m.crossing), number(m.jitter));
    if (m.decisionMargin) summary += QStringLiteral("   ·   PSK 判决裕量 %1").arg(number(m.decisionMargin));
    return summary;
}

void drawEye(Plot& plot, const EyeWindow& eye, bool keepScale, bool density)
{
    const auto m = eye.measure();
    const int r = eye.pointsPerSymbol();
    plot.setProperty("eyeCenters",int(eye.traces().size()));
    const bool expanded = r > eye.samplesPerSymbol();
    const bool histogramMode = density && m.windows >= 30;
    const auto detail = QStringLiteral("%1 条 / %2 点 · %3 点/T%4 · 眼高 %5 · 宽 %6 T")
        .arg(m.windows).arg(eye.traces().size()).arg(eye.samplesPerSymbol())
        .arg(expanded ? QStringLiteral(" → sinc 32") : QString{}).arg(number(m.height),number(m.width));
    QVector<Trace> traces;
    Trace centers{{},QColor("#ffb959"),{},Qt::SolidLine,true,true};
    Trace native{{},QColor(138,191,255,74),{},Qt::SolidLine,true,true};
    double peak = 1.;
    for (const auto& line : eye.traces()) {
        peak = std::max(peak,std::abs(line.center));
        centers.points.emplace_back(0,line.center);
        if (line.samples.empty()) continue;
        Trace path{{},QColor(69,225,211, m.windows < 30 ? 145 : 45),{}};
        for (int i = 0; i <= 2*r; ++i) {
            peak = std::max(peak,std::abs(line.samples[i]));
            if (r == 2 && i != r) native.points.emplace_back(double(i-r)/r,line.samples[i]);
            if (!histogramMode) path.points.emplace_back(double(i-r)/r,line.samples[i]);
        }
        if (!histogramMode) traces.push_back(std::move(path));
    }
    const double limit = 1.14*peak;
    if (!native.points.empty()) traces.push_back(std::move(native));
    if (!centers.points.empty()) {
        traces.push_back({{}, QColor("#839fba"), {{0,-limit},{0,limit}}, Qt::DashLine});
        traces.push_back(std::move(centers));
    }
    plot.setToolTip(eyeSummary(eye) + "\n" + eyeHelp());
    plot.setPlot(eyeTitle(eye), detail, QStringLiteral("相对抽样时刻 / T"),
                 eye.quadrature() ? "Q" : "I", std::move(traces), QRectF(-1,-limit,2,2*limit), false, keepScale);
    if (histogramMode) plot.setDensity(histogram(eye,limit));
}

QJsonObject exportEye(const EyeWindow& eye)
{
    const auto m = eye.measure();
    QJsonArray traces, centers;
    const int r = eye.pointsPerSymbol();
    for (const auto& line : eye.traces()) {
        QJsonObject row{{"capture_id", qint64(line.capture)}, {"symbol", qint64(line.symbol)},
            {"sample_index", line.sampleIndex}, {"reference", line.reference}, {"value", line.center},
            {"decision_margin",value(line.decisionMargin)}};
        centers.append(row);
        if (line.samples.empty()) continue;
        QJsonArray xy;
        for (int i = 0; i <= 2*r; ++i) xy.append(QJsonArray{double(i-r)/r, line.samples[i]});
        row.insert("xy",xy);
        traces.append(row);
    }
    return {{"stage",codes[int(eye.stage())]}, {"component",eye.quadrature() ? "Q" : "I"},
        {"node",eye.stage()==EyeStage::decision ? QStringLiteral("decision") : signalNodeCode(eye.tap())},
        {"source_node",signalNodeCode(eye.tap())},{"traces",traces},{"centers",centers},
        {"points_per_symbol",r}, {"samples_per_symbol",eye.samplesPerSymbol()},
        {"measurements",QJsonObject{{"height",value(m.height)},{"zero_margin",value(m.margin)},
            {"psk_margin",value(m.decisionMargin)},
            {"width_ui",value(m.width)},{"best_offset_ui",value(m.bestOffset)},{"crossing_ui",value(m.crossing)},
            {"rms_jitter_ui",value(m.jitter)},{"crossings",qint64(m.crossings)},{"windows",qint64(m.windows)}}}};
}
