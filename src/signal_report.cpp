#include "signal_report.hpp"
#include "carrier_report.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QTimeZone>

namespace {

struct Label {
    const char* code;
    const char* name;
};

constexpr Label sources[]{{"basic-psk", "基础 PSK"}, {"professional-psk", "专业接收机"},
    {"text-file", "文本"}, {"image-file", "图片"}, {"audio-file", "音频"}, {"video-file", "视频文件"},
    {"binary-file", "其他文件"}, {"continuous-video", "连续纯视频"}, {"continuous-av", "连续音视频"},
    {"live-url", "实时流 URL"}, {"camera", "摄像头"}, {"capture-fixture", "合成采集"},
    {"multiplex", "无线多业务"}, {"ber", "误码实验"}};
static_assert(sizeof sources / sizeof sources[0] == static_cast<std::size_t>(psk::SignalSource::count));

constexpr Label modes[]{{"passband-psk", "通带 PSK"}, {"single-carrier", "单载波 PSK"},
    {"fixed-ofdm", "固定 OFDM"}, {"adaptive-ofdm", "自适应 OFDM"}};
constexpr Label nodes[]{{"baseband", "数字基带"}, {"tx-low-pass", "发送低通"}, {"tx", "已调发送"},
    {"channel", "信道输出"}, {"rx-band-pass", "接收带通"}, {"mixer", "相干解调"}, {"rx-low-pass", "接收低通"},
    {"rx-matched", "接收匹配滤波"}, {"rx-fft-input", "去 CP 后 FFT 输入"}, {"fft-before", "FFT 均衡前"},
    {"fft-after", "均衡后判决"}, {"decision", "判决输入"}, {"data-tones", "数据子载波"},
    {"rx-before-carrier", "匹配滤波 · 粗频偏校正前"}, {"timed-before-carrier", "载波校正前 · 定时抽样"},
    {"tx-nominal", "发送成形 · 标称时钟"}, {"rx-nominal", "接收滤波 · 标称时钟"},
    {"rx-ofdm-time", "OFDM 接收时域 · 含 CP"}};

QJsonArray iq(psk::Complex sample)
{
    return {sample.real(), sample.imag()};
}

QJsonValue numeric(std::optional<double> value)
{
    return value ? QJsonValue(*value) : QJsonValue(QJsonValue::Null);
}

} // namespace

QString signalSourceCode(psk::SignalSource source)
{
    return QString::fromLatin1(sources[static_cast<int>(source)].code);
}

QString signalSourceName(psk::SignalSource source)
{
    return QString::fromUtf8(sources[static_cast<int>(source)].name);
}

QString signalModeName(psk::SignalMode mode)
{
    return QString::fromUtf8(modes[static_cast<int>(mode)].name);
}

QString modulationOrderName(int order)
{
    if (order == 2) return QStringLiteral("BPSK");
    if (order == 4) return QStringLiteral("QPSK");
    if (order == 8) return QStringLiteral("8PSK");
    return QStringLiteral("%1QAM").arg(order);
}

QString signalNodeCode(psk::SignalNode node)
{
    return QString::fromLatin1(nodes[static_cast<int>(node)].code);
}

QString signalNodeName(psk::SignalNode node, psk::SignalMode mode)
{
    if (node == psk::SignalNode::transmitted) {
        if (mode == psk::SignalMode::singleCarrier) return QStringLiteral("发送成形");
        if (mode == psk::SignalMode::fixedOfdm || mode == psk::SignalMode::adaptiveOfdm)
            return QStringLiteral("发送 IFFT + CP");
    }
    return QString::fromUtf8(nodes[static_cast<int>(node)].name);
}

QString signalTimestamp(const psk::SignalSnapshot& snapshot)
{
    const auto time = std::chrono::duration_cast<std::chrono::milliseconds>(snapshot.capturedAt.time_since_epoch()).count();
    return QDateTime::fromMSecsSinceEpoch(time, QTimeZone::utc()).toString(Qt::ISODateWithMs);
}

bool writeSignalSnapshot(const QString& filename, const psk::SignalSnapshot& snapshot,
                         std::uint64_t rendered, const QJsonObject& view)
{
    QJsonArray waveforms;
    for (const auto& signal : snapshot.waveforms) {
        QJsonArray samples;
        for (const auto sample : signal.samples) samples.append(iq(sample));
        waveforms.append(QJsonObject{
            {"node", signalNodeCode(signal.node)}, {"node_label", signalNodeName(signal.node, snapshot.mode)},
            {"first_sample", static_cast<qint64>(signal.firstSample)}, {"iq", samples}});
    }
    QJsonArray decisions;
    for (const auto& point : snapshot.decisions) {
        QJsonObject row{{"symbol", static_cast<qint64>(point.symbol)}, {"sample_index", point.sampleIndex},
            {"tone", point.tone}, {"tx_iq", iq(point.sent)}, {"decision_iq", iq(point.received)},
            {"decision_word", point.word ? QJsonValue(static_cast<int>(*point.word)) : QJsonValue(QJsonValue::Null)}};
        if (snapshot.fftSize) row.insert(QStringLiteral("fft_before_iq"), iq(point.beforeEqualization));
        else {
            row.insert("nominal_sample", point.nominalSample);
            row.insert("correction_iq", iq(point.correction));
        }
        decisions.append(row);
    }
    QJsonArray tones;
    for (const auto& tone : snapshot.tones) {
        tones.append(QJsonObject{{"index", tone.index}, {"center_hz", tone.index * snapshot.sampleRate / snapshot.fftSize},
            {"snr_db", tone.snrDb}, {"evm_percent", numeric(snapshot.evm(tone.index))},
            {"modulation_order", tone.modulationOrder}, {"modulation", modulationOrderName(tone.modulationOrder)}});
    }
    QJsonObject report{
        {"schema", "psklab-signal-snapshot-v1"}, {"version", QCoreApplication::applicationVersion()},
        {"captured_at_utc", signalTimestamp(snapshot)}, {"capture_id", static_cast<qint64>(snapshot.captureId)},
        {"source_captures", static_cast<qint64>(snapshot.sourceCaptures)}, {"rendered_snapshots", static_cast<qint64>(rendered)},
        {"business", signalSourceCode(snapshot.source)}, {"business_label", signalSourceName(snapshot.source)},
        {"mode", QString::fromLatin1(modes[static_cast<int>(snapshot.mode)].code)},
        {"sequence", static_cast<qint64>(snapshot.sequence)}, {"sample_rate_hz", snapshot.sampleRate},
        {"mobile_margin_db",snapshot.mobileMarginDb},
        {"backend", snapshot.backend == psk::Backend::cuda ? "CUDA" : "CPU"},
        {"includes_audio_track", snapshot.includesAudioTrack},
        {"samples_per_symbol", snapshot.samplesPerSymbol}, {"fft_size", snapshot.fftSize}, {"cyclic_prefix_samples", snapshot.cyclicPrefix},
        {"modulation_order", snapshot.modulationOrder ? QJsonValue(snapshot.modulationOrder) : QJsonValue(QJsonValue::Null)},
        {"payload_bits", static_cast<qint64>(snapshot.payloadBits)}, {"wire_bits", static_cast<qint64>(snapshot.wireBits)},
        {"compared_bits",static_cast<qint64>(snapshot.comparedBits.value_or(snapshot.wireBits))},
        {"receiver_fir_delay_samples",snapshot.receiverDelay},
        {"bit_errors", static_cast<qint64>(snapshot.bitErrors)},
        {"frame_valid", snapshot.frameValid ? QJsonValue(*snapshot.frameValid) : QJsonValue(QJsonValue::Null)},
        {"evm_percent", numeric(snapshot.evm())},
        {"evm_reference_gain_iq", snapshot.evmReferenceGain ? QJsonValue(iq(*snapshot.evmReferenceGain)) : QJsonValue(QJsonValue::Null)},
        {"eye_available", snapshot.samplesPerSymbol > 0},
        {"eye_unavailable_reason", snapshot.fftSize ? QStringLiteral("OFDM uses parallel subcarriers. Inspect the FFT bins and equalized decisions.") : QString{}},
        {"carrier",carrierTrace(snapshot.carrier)},{"carrier_history",carrierSummary(snapshot.carrierHistory)},
        {"signals", waveforms}, {"decisions", decisions}, {"data_tones", tones}, {"view", view}};
    if (!snapshot.receiverClock.empty()) {
        QJsonArray clock;
        for (const auto& state : snapshot.receiverClock)
            clock.append(QJsonArray{state.sampleIndex, state.correction.real(), state.correction.imag()});
        report.insert("receiver_clock_sample_i_q", clock);
    }
    QSaveFile file(filename);
    const auto data = QJsonDocument(report).toJson(QJsonDocument::Compact);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}
