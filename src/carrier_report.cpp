#include "carrier_report.hpp"

#include <QJsonArray>
#include <stdexcept>

namespace {
QString key(psk::LockState state)
{
    static const char* names[]{"acquiring","tracking","lost","relocked","ideal","open"};
    return QString::fromLatin1(names[int(state)]);
}
}

QString carrierModeLabel(psk::SyncMode mode)
{
    return QStringList{QStringLiteral("理想同步"),QStringLiteral("非理想 · 关闭恢复"),
                       QStringLiteral("非理想 · 开启恢复")}.at(int(mode));
}

QString carrierStateLabel(psk::LockState state)
{
    return QStringList{QStringLiteral("捕获中"),QStringLiteral("跟踪"),QStringLiteral("失锁"),
                       QStringLiteral("重新锁定"),QStringLiteral("理想旁路"),QStringLiteral("开环观测")}.at(int(state));
}

QJsonObject carrierJson(const psk::CarrierSettings& c)
{
    return {{"mode",QStringList{"ideal","open","closed"}.at(int(c.mode))},{"offset_hz",c.hz},
            {"phase_deg",c.phaseDeg},{"clock_ppm",c.clockPpm},{"noise_deg_sqrt_ms",c.noiseDeg},
            {"drift_hz_s",c.driftHzPerS},{"step_deg",c.jumpDeg},{"kp",c.kp},{"ki",c.ki}};
}

psk::CarrierSettings readCarrier(const QJsonValue& value)
{
    if(value.isUndefined()) return {}; // Archives before the carrier extension
    const auto obj=value.toObject();
    const int m=int(QStringList{"ideal","open","closed"}.indexOf(obj.value("mode").toString()));
    psk::CarrierSettings c;
    c.mode=static_cast<psk::SyncMode>(m);
    auto number=[&](const QString& name){
        if(!obj.value(name).isDouble()) throw std::invalid_argument("Missing carrier parameter");
        return obj.value(name).toDouble();
    };
    c.hz=number("offset_hz");
    c.phaseDeg=number("phase_deg");
    c.clockPpm=number("clock_ppm");
    c.noiseDeg=number("noise_deg_sqrt_ms");
    c.driftHzPerS=number("drift_hz_s");
    c.jumpDeg=number("step_deg");
    c.kp=number("kp");
    c.ki=number("ki");
    if(!c.valid()) throw std::invalid_argument("Invalid carrier parameters");
    return c;
}

QJsonObject carrierTrace(const psk::CarrierReport& result)
{
    QJsonArray points;
    for(const auto& p:result.points)
        points.append(QJsonObject{{"symbol",qint64(p.symbol)},{"state",key(p.state)},{"error_deg",p.errorDeg},
            {"estimate_hz",p.estimateHz},{"nco_deg",p.ncoDeg},{"quality",p.quality},{"timing_samples",p.timingSamples},
            {"relative_amplitude",p.symbol ? QJsonValue(p.amplitude) : QJsonValue(QJsonValue::Null)}});
    return {{"settings",carrierJson(result.settings)},{"state",key(result.state)},
        {"training_correlation",result.correlation},{"coarse_hz",result.coarseHz},{"last_hz",result.lastHz},
        {"tracked",result.tracked},{"acquisition_failed",result.acquisitionFailed},
        {"low_amplitude_symbols",qint64(result.lowAmplitude)},{"observed_symbols",qint64(result.observations)},
        {"max_abs_error_deg",result.peakErrorDeg},{"losses",int(result.losses)},{"relocks",int(result.relocks)},
        {"points",points}};
}

QJsonObject carrierSummary(const psk::CarrierHistory& history)
{
    QJsonArray events;
    for(const auto& p:history.events)
        events.append(QJsonObject{{"packet",qint64(p.packet)},{"symbol",qint64(p.symbol)},{"state",key(p.state)},
                                 {"error_deg",p.errorDeg},{"estimate_hz",p.hz}});
    return {{"packets",qint64(history.packets)},{"locked_packets",qint64(history.lockedPackets)},
        {"low_amplitude_symbols",qint64(history.lowAmplitude)},{"observed_symbols",qint64(history.observations)},
        {"rejected",qint64(history.rejected)},{"losses",qint64(history.losses)},{"relocks",qint64(history.relocks)},
        {"state",key(history.last)},{"events",events}};
}
