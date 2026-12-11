#include "psklab/link.hpp"
#include "audio_effects.hpp"

#include <QAudioDevice>
#include <QAudioSink>
#include <QAudioSource>
#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMediaDevices>
#include <QPermissions>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTextStream>
#include <QThread>
#include <QTimer>
#include <QtEndian>
#include <qt_windows.h>

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <conio.h>
#include <cstdio>
#include <vector>

namespace {

constexpr int sampleRate = 48000;
constexpr int captureMs = 5000;
constexpr int countdownSeconds = 3;
constexpr int targetFrames = sampleRate * captureMs / 1000;
constexpr int minimumFrames = sampleRate * 4750 / 1000;
constexpr int windowFrames = sampleRate / 50;
constexpr double quietDbfs = -50;
constexpr double maxQuietRatio = 0.95;
constexpr double maxClipRatio = 0.01;
constexpr double minCorrelation = 0.90;
constexpr int acousticCaptureMs = 2200;
constexpr int acousticMinimumMs = 1900;
constexpr int acousticWarmupMs = 150;
constexpr int acousticPrerollMs = 300;
constexpr int acousticWallLimitMs = 3800;
constexpr int toneMs = 300;
constexpr int tonePeriodMs = 400;
constexpr int toneLengthMs = 3 * tonePeriodMs;
constexpr float toneVolume = 0.10f;
constexpr std::array<int, 3> toneFrequencies{773, 997, 1297};
constexpr double tau = 6.28318530717958647692;

bool consoleHandle(DWORD handle)
{
    DWORD mode;
    return GetConsoleMode(GetStdHandle(handle), &mode);
}

void display(QString message)
{
    if (consoleHandle(STD_OUTPUT_HANDLE)) {
        message += QStringLiteral("\r\n");
        WriteConsoleW(GetStdHandle(STD_OUTPUT_HANDLE), message.utf16(), DWORD(message.size()), nullptr, nullptr);
    } else {
        QTextStream(stdout) << message << Qt::endl;
    }
}

QAudioFormat pcmFormat(int channels)
{
    QAudioFormat format;
    format.setSampleRate(sampleRate);
    format.setSampleFormat(QAudioFormat::Int16);
    format.setChannelCount(channels);
    return format;
}

QString permissionName(Qt::PermissionStatus status)
{
    switch (status) {
    case Qt::PermissionStatus::Granted: return QStringLiteral("granted");
    case Qt::PermissionStatus::Denied: return QStringLiteral("denied");
    case Qt::PermissionStatus::Undetermined: return QStringLiteral("undetermined");
    }
    return {};
}

Qt::PermissionStatus requestMicrophone(QCoreApplication& app)
{
    auto status = Qt::PermissionStatus::Undetermined;
    bool answered = false;
    QEventLoop waiting;
    app.requestPermission(QMicrophonePermission{}, &waiting, [&](const QPermission& reply) {
        status = reply.status();
        answered = true;
        waiting.quit();
    });
    if (!answered) {
        QTimer::singleShot(30000, &waiting, &QEventLoop::quit);
        waiting.exec();
    }
    return status;
}

QByteArray capture(const QAudioDevice& microphone, const QAudioFormat& format, QJsonObject& report,
                   QElapsedTimer& afterCapture)
{
    auto* app = QCoreApplication::instance();
    const auto permission = app->checkPermission(QMicrophonePermission{});
    if (permission != Qt::PermissionStatus::Granted) {
        report.insert("permission", permissionName(permission));
        return {};
    }

    QAudioSource source(microphone, format);
    source.setBufferFrameCount(sampleRate / 10);
    const auto limit = format.bytesForFrames(targetFrames);
    QByteArray pcm;
    pcm.reserve(limit);
    display(QStringLiteral("开始，请读测试句。"));
    QElapsedTimer active;
    active.start();
    report.insert("capture_attempted", true);
    auto* input = source.start();
    const bool started = input && source.error() == QtAudio::NoError;
    report.insert("capture_started", started);
    if (started) {
        const auto drain = [&] {
            const auto remaining = limit - pcm.size();
            if (remaining > 0) pcm += input->read(remaining);
        };
        QEventLoop recording;
        QObject::connect(input, &QIODevice::readyRead, &recording, drain);
        QObject::connect(&source, &QAudioSource::stateChanged, &recording, [&](QtAudio::State state) {
            if (state == QtAudio::StoppedState) recording.quit();
        });
        QTimer::singleShot(std::max(0, captureMs - int(active.elapsed())), Qt::PreciseTimer,
                           &recording, &QEventLoop::quit);
        drain();
        recording.exec();
        drain();
    }
    const auto sourceError = source.error();
    source.stop();
    report.insert("capture_wall_ms", double(active.nsecsElapsed()) / 1e6);
    afterCapture.start();
    display(started ? QStringLiteral("采集已停止，正在处理。") : QStringLiteral("麦克风打开失败。"));
    const auto trailingBytes = pcm.size() % format.bytesPerFrame();
    pcm.chop(trailingBytes);
    report.insert("source_error", int(sourceError));
    report.insert("incomplete_frame_bytes", trailingBytes);
    return pcm;
}

QByteArray opus(const QString& ffmpeg, const QByteArray& input, int channels, bool encode)
{
    const auto raw = QStringList{QStringLiteral("-f"), QStringLiteral("s16le"), QStringLiteral("-ar"),
                                 QString::number(sampleRate), QStringLiteral("-ac"), QString::number(channels)};
    const auto ogg = QStringList{QStringLiteral("-f"), QStringLiteral("ogg")};
    const auto encoder = QStringList{QStringLiteral("-c:a"), QStringLiteral("libopus"), QStringLiteral("-b:a"),
        QStringLiteral("96k"), QStringLiteral("-application"), QStringLiteral("lowdelay"),
        QStringLiteral("-frame_duration"), QStringLiteral("20")};
    auto arguments = QStringList{QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"),
        QStringLiteral("-nostdin"), QStringLiteral("-protocol_whitelist"), QStringLiteral("pipe")};
    arguments += encode ? raw : ogg;
    arguments += {QStringLiteral("-i"), QStringLiteral("pipe:0"), QStringLiteral("-map"), QStringLiteral("0:a:0")};
    arguments += encode ? encoder + ogg : raw;
    arguments += QStringLiteral("pipe:1");

    QProcess process;
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.remove(QStringLiteral("FFREPORT"));
    process.setProcessEnvironment(environment);
    process.start(ffmpeg, arguments);
    if (!process.waitForStarted(3000)) return {};
    const auto written = process.write(input);
    process.closeWriteChannel();
    if (!process.waitForFinished(10000)) {
        process.kill();
        process.waitForFinished(1000);
        return {};
    }
    if (written != input.size() || process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) return {};
    return process.readAllStandardOutput();
}

QByteArray modem(const QByteArray& sent, QJsonObject& report)
{
    psk::LinkConfig config;
    config.mode = psk::PhysicalLink::fixedOfdm;
    config.modulation = psk::Psk::qpsk;
    config.sampleSnrDb = 25;
    const auto capacity = qsizetype(psk::payloadBytes);
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(sent.constData());
    QByteArray received;
    received.reserve(sent.size());
    std::vector<double> delays;
    qint64 accepted = 0, crcValid = 0, bits = 0, errors = 0, corrections = 0, samples = 0, payloadErrors = 0;
    QElapsedTimer wall;
    wall.start();
    for (qsizetype offset = 0; offset < sent.size(); offset += capacity) {
        const auto count = std::min(capacity, sent.size() - offset);
        const bool final = offset + count == sent.size();
        const auto frame = psk::transmit(config, {bytes + offset, bytes + offset + count},
                                         std::uint32_t(delays.size()), final);
        delays.push_back(frame.milliseconds);
        bits += frame.wireBits;
        errors += frame.bitErrors;
        corrections += frame.correctedWords;
        samples += frame.samples;
        crcValid += frame.valid;
        if (!frame.valid || frame.finalFrame != final || qsizetype(frame.payload.size()) != count) continue;
        ++accepted;
        received.append(reinterpret_cast<const char*>(frame.payload.data()), count);
        for (qsizetype i = 0; i < count; ++i) {
            payloadErrors += std::bitset<8>(bytes[offset + i] ^ frame.payload[i]).count();
        }
    }
    const double wallMs = double(wall.nsecsElapsed()) / 1e6;
    std::sort(delays.begin(), delays.end());
    const auto total = qint64(delays.size());
    const auto tx = QCryptographicHash::hash(sent, QCryptographicHash::Sha256).toHex();
    const auto rx = QCryptographicHash::hash(received, QCryptographicHash::Sha256).toHex();
    const bool complete = accepted == total;
    report = {{"mode", "fixed QPSK-OFDM"}, {"backend", "CPU"}, {"fec", config.fec},
        {"sample_snr_db", config.sampleSnrDb}, {"sample_rate_hz", config.sampleRate}, {"seed", qint64(config.seed)},
        {"tx_bytes", sent.size()}, {"rx_bytes", received.size()}, {"frames", total}, {"crc_valid_frames", crcValid},
        {"crc_or_header_rejected_frames", total - crcValid}, {"rejected_frames", total - accepted},
        {"wire_bits", bits}, {"wire_bit_errors", errors}, {"ber_before_fec", double(errors) / bits},
        {"fec_corrected_words", corrections},
        {"payload_bit_errors_after_fec", complete ? QJsonValue(payloadErrors) : QJsonValue()},
        {"payload_ber_after_fec", complete ? QJsonValue(double(payloadErrors) / (8.0 * sent.size())) : QJsonValue()},
        {"tx_opus_sha256", QString::fromLatin1(tx)}, {"rx_opus_sha256", QString::fromLatin1(rx)},
        {"sha256_match", tx == rx}, {"link_wall_ms", wallMs},
        {"frame_tx_to_crc_p95_ms", delays[std::size_t((total * 95 + 99) / 100 - 1)]},
        {"simulated_air_ms", samples * 1000.0 / config.sampleRate}};
    return received;
}

double dbfs(double amplitude)
{
    return 20 * std::log10(std::max(amplitude, 1e-6));
}

QJsonObject levels(const QByteArray& pcm, const QAudioFormat& format)
{
    const auto frames = pcm.size() / format.bytesPerFrame();
    const int channels = format.channelCount();
    double squares = 0;
    int peak = 0;
    qsizetype quiet = 0, clipped = 0;
    for (qsizetype frame = 0; frame < frames; frame += windowFrames) {
        const auto block = std::min(qsizetype(windowFrames), frames - frame);
        double blockSquares = 0;
        for (qsizetype sample = frame * channels; sample < (frame + block) * channels; ++sample) {
            const int magnitude = std::abs(int(qFromLittleEndian<qint16>(pcm.constData() + sample * 2)));
            peak = std::max(peak, magnitude);
            clipped += magnitude >= 32767;
            blockSquares += double(magnitude) * magnitude;
        }
        if (dbfs(std::sqrt(blockSquares / (block * channels)) / 32768) < quietDbfs) quiet += block;
        squares += blockSquares;
    }
    return {{"valid_pcm_frames", frames}, {"pcm_duration_ms", double(frames) * 1000 / sampleRate},
        {"rms_dbfs", frames ? QJsonValue(dbfs(std::sqrt(squares / (frames * channels)) / 32768)) : QJsonValue()},
        {"peak_dbfs", frames ? QJsonValue(dbfs(double(peak) / 32768)) : QJsonValue()},
        {"silence_ratio", frames ? QJsonValue(double(quiet) / frames) : QJsonValue()},
        {"silence_window_ms", 20}, {"silence_threshold_dbfs", quietDbfs},
        {"clipping_ratio", frames ? QJsonValue(double(clipped) / (frames * channels)) : QJsonValue()}};
}

QJsonValue correlation(const QByteArray& original, const QByteArray& restored)
{
    if (original.isEmpty() || original.size() != restored.size()) return {};
    double sumA = 0, sumB = 0, squaresA = 0, squaresB = 0, cross = 0;
    for (qsizetype i = 0; i < original.size(); i += 2) {
        const double a = qFromLittleEndian<qint16>(original.constData() + i);
        const double b = qFromLittleEndian<qint16>(restored.constData() + i);
        sumA += a;
        sumB += b;
        squaresA += a * a;
        squaresB += b * b;
        cross += a * b;
    }
    const double n = original.size() / 2.0;
    const double varA = squaresA - sumA * sumA / n;
    const double varB = squaresB - sumB * sumB / n;
    if (varA <= 0 || varB <= 0) return {};
    return std::clamp((cross - sumA * sumB / n) / std::sqrt(varA * varB), -1.0, 1.0);
}

QByteArray fixture()
{
    QByteArray pcm(targetFrames * 2, '\0');
    for (int i = 0; i < targetFrames; ++i) {
        if (i / windowFrames % 50 < 10) continue;
        const double t = double(i) / sampleRate;
        const auto sample = qint16(6000 * std::sin(2 * 3.141592653589793 * (180 + 25 * t) * t)
                                 + 2500 * std::sin(2 * 3.141592653589793 * 1010 * t));
        qToLittleEndian(sample, pcm.data() + i * 2);
    }
    return pcm;
}

QJsonArray describeAudioDevices(const QList<QAudioDevice>& devices)
{
    QJsonArray list;
    for (const auto& device : devices) {
        list.append(QJsonObject{{"name", device.description()}, {"default", device.isDefault()},
            {"realtek", device.description().contains(QStringLiteral("Realtek"), Qt::CaseInsensitive)},
            {"pcm_48k_mono", device.isFormatSupported(pcmFormat(1))},
            {"pcm_48k_stereo", device.isFormatSupported(pcmFormat(2))}});
    }
    return list;
}

QAudioDevice selectedRealtek(const QList<QAudioDevice>& devices, const QString& name)
{
    QAudioDevice selected;
    for (const auto& device : devices) {
        if (device.description() != name || !name.contains(QStringLiteral("Realtek"), Qt::CaseInsensitive)) continue;
        if (!selected.isNull()) return {};
        selected = device;
    }
    return selected;
}

QByteArray toneSequence(int channels)
{
    const int period = sampleRate * tonePeriodMs / 1000;
    const int active = sampleRate * toneMs / 1000;
    const int fade = sampleRate / 100;
    QByteArray tone(int(toneFrequencies.size()) * period * channels * 2, '\0');
    for (int burst = 0; burst < int(toneFrequencies.size()); ++burst) {
        for (int i = 0; i < active; ++i) {
            const double ramp = std::min({1.0, double(i) / fade, double(active - 1 - i) / fade});
            const auto value = qint16(16383 * ramp * std::sin(tau * toneFrequencies[burst] * i / sampleRate));
            for (int channel = 0; channel < channels; ++channel)
                qToLittleEndian(value, tone.data() + ((burst * period + i) * channels + channel) * 2);
        }
    }
    return tone;
}

QJsonObject matchAcoustic(const QByteArray& pcm, const QAudioFormat& format)
{
    constexpr int hopMs = 10;
    constexpr int hop = hopMs * sampleRate / 1000;
    const int channels = format.channelCount();
    const auto frames = pcm.size() / format.bytesPerFrame();
    if (frames < sampleRate * acousticMinimumMs / 1000)
        return {{"matched", false}, {"reason", "insufficient_pcm"}};

    using Bands = std::array<double, toneFrequencies.size()>;
    std::array<Bands, windowFrames> real{}, imaginary{};
    for (int i = 0; i < windowFrames; ++i) {
        for (std::size_t band = 0; band < toneFrequencies.size(); ++band) {
            const double phase = tau * toneFrequencies[band] * i / sampleRate;
            real[i][band] = std::cos(phase);
            imaginary[i][band] = std::sin(phase);
        }
    }
    std::vector<Bands> power, shares;
    Bands maxima{};
    for (qsizetype offset = 0; offset + windowFrames <= frames; offset += hop) {
        Bands re{}, im{}, strength{}, fraction{};
        double energy = 0;
        for (int i = 0; i < windowFrames; ++i) {
            double sample = 0;
            for (int channel = 0; channel < channels; ++channel)
                sample += qFromLittleEndian<qint16>(pcm.constData() + ((offset + i) * channels + channel) * 2);
            sample /= 32768.0 * channels;
            energy += sample * sample;
            for (std::size_t band = 0; band < toneFrequencies.size(); ++band) {
                re[band] += sample * real[i][band];
                im[band] += sample * imaginary[i][band];
            }
        }
        for (std::size_t band = 0; band < toneFrequencies.size(); ++band) {
            const auto projected = 2 * (re[band] * re[band] + im[band] * im[band]) / windowFrames;
            fraction[band] = energy > 0 ? std::min(1.0, projected / energy) : 0.0;
            strength[band] = std::sqrt(projected);
            maxima[band] = std::max(maxima[band], strength[band]);
        }
        power.push_back(strength);
        shares.push_back(fraction);
    }
    constexpr int blocks = toneLengthMs / hopMs;
    int bestStart = 0;
    double best = -1;
    for (int start = 150 / hopMs; start <= 850 / hopMs && std::size_t(start + blocks) <= power.size(); ++start) {
        double sum = 0, sumSquares = 0, inTone = 0;
        for (int block = 0; block < blocks; ++block) {
            for (std::size_t band = 0; band < toneFrequencies.size(); ++band) {
                const auto value = power[start + block][band] / std::max(maxima[band], 1e-12);
                sum += value;
                sumSquares += value * value;
                const auto eventMs = (block + 1) * hopMs - int(band) * tonePeriodMs;
                if (eventMs >= 0 && eventMs < toneMs) inTone += value;
            }
        }
        constexpr double count = blocks * toneFrequencies.size();
        constexpr double ones = (toneMs / hopMs) * toneFrequencies.size();
        const auto variance = sumSquares - sum * sum / count;
        const auto score = variance > 0 ? (inTone - sum * ones / count) / std::sqrt(variance * (ones - ones * ones / count)) : 0.0;
        if (score > best) { best = score; bestStart = start; }
    }
    QJsonArray tones;
    bool matched = best >= 0.65;
    constexpr int guardBlocks = 50 / hopMs;
    for (std::size_t band = 0; band < toneFrequencies.size(); ++band) {
        double average = 0;
        const auto onset = bestStart + int(band) * tonePeriodMs / hopMs;
        for (int block = guardBlocks; block < toneMs / hopMs - guardBlocks; ++block)
            average += shares[onset + block][band];
        average /= toneMs / hopMs - 2 * guardBlocks;
        matched = matched && average >= 0.30;
        tones.append(QJsonObject{{"expected_hz", toneFrequencies[band]}, {"mean_tone_power_fraction", average}});
    }
    return {{"matched", matched}, {"envelope_correlation", best}, {"tones", tones},
        {"candidate_start_ms_on_pcm_timeline", bestStart * hopMs},
        {"matched_start_ms_on_pcm_timeline", matched ? QJsonValue(bestStart * hopMs) : QJsonValue()}};
}

bool playTone(QAudioSink& sink, QBuffer& audio, QJsonObject& report)
{
    QEventLoop loop;
    QObject::connect(&sink, &QAudioSink::stateChanged, &loop, [&](QtAudio::State state) {
        if (state == QtAudio::IdleState || state == QtAudio::StoppedState) loop.quit();
    });
    sink.start(&audio);
    if (sink.state() == QtAudio::ActiveState) {
        QTimer::singleShot(toneLengthMs + 1000, &loop, &QEventLoop::quit);
        loop.exec();
    }
    report.insert("sink_error", int(sink.error()));
    report.insert("sink_processed_ms", sink.processedUSecs() / 1000.0);
    const bool finished = sink.state() == QtAudio::IdleState && sink.error() == QtAudio::NoError && audio.atEnd();
    sink.stop();
    return finished;
}

class AcousticWindow {
public:
    explicit AcousticWindow(const QAudioFormat& format)
        : frameBytes_(format.bytesPerFrame()), warmup_(format.bytesForDuration(acousticWarmupMs * 1000)),
          preroll_(format.bytesForDuration(acousticPrerollMs * 1000)),
          limit_(format.bytesForDuration(acousticCaptureMs * 1000))
    {
        pcm.reserve(limit_);
    }

    void append(QByteArrayView bytes)
    {
        const auto skip = std::min(warmup_ - warmed_, bytes.size());
        warmed_ += skip;
        pcm.append(bytes.sliced(skip, std::min(limit_ - pcm.size(), bytes.size() - skip)));
    }

    bool readyForTone() const { return pcm.size() >= preroll_; }
    bool complete() const { return pcm.size() == limit_; }
    qsizetype warmupFrames() const { return warmed_ / frameBytes_; }
    qsizetype frames() const { return pcm.size() / frameBytes_; }

    QByteArray pcm;

private:
    const qsizetype frameBytes_, warmup_, preroll_, limit_;
    qsizetype warmed_ = 0;
};

QByteArray sampleAcoustic(const QAudioDevice& microphone, const QAudioFormat& format, QAudioSink& speaker,
                          QBuffer& tone, QJsonObject& report, QElapsedTimer& afterCapture)
{
    QAudioSource source(microphone, format);
    source.setBufferFrameCount(sampleRate / 4);
    AcousticWindow window(format);
    QElapsedTimer active;
    active.start();
    report.insert("capture_attempted", true);
    auto* input = source.start();
    const bool started = input && source.error() == QtAudio::NoError;
    report.insert("capture_started", started);
    if (started) {
        QEventLoop recording;
        bool toneRequested = false;
        bool timedOut = false;
        int overruns = 0;
        const auto outputFinished = [&] {
            return toneRequested && tone.atEnd() && speaker.state() == QtAudio::IdleState;
        };
        const auto drain = [&] {
            if (active.elapsed() >= acousticWallLimitMs) {
                timedOut = true;
                recording.quit();
                return;
            }
            const auto chunk = input->readAll();
            if (!chunk.isEmpty() && !report.contains("first_pcm_wall_ms"))
                report.insert("first_pcm_wall_ms", active.elapsed());
            window.append(chunk);
            if (!toneRequested && window.readyForTone()) {
                toneRequested = true;
                report.insert("play_requested_ms", active.elapsed());
                report.insert("valid_frames_at_play_request", window.frames());
                speaker.start(&tone);
            }
            if ((window.complete() && outputFinished()) || speaker.error() != QtAudio::NoError)
                recording.quit();
        };
        QObject::connect(input, &QIODevice::readyRead, &recording, drain);
        QObject::connect(&source, &QAudioSource::stateChanged, &recording, [&](QtAudio::State state) {
            if (state == QtAudio::StoppedState) recording.quit();
            if (state == QtAudio::IdleState && (window.warmupFrames() || window.frames())) ++overruns;
        });
        // Also drain on the timer so a lost or coalesced readyRead cannot strand the last device period.
        QTimer pump;
        pump.setTimerType(Qt::PreciseTimer);
        QObject::connect(&pump, &QTimer::timeout, &recording, drain);
        pump.start(10);
        drain();
        if (!timedOut && speaker.error() == QtAudio::NoError && !(window.complete() && outputFinished()))
            recording.exec();
        if (!timedOut && active.elapsed() < acousticWallLimitMs && source.state() != QtAudio::StoppedState) {
            window.append(input->readAll());
        }
        report.insert("capture_deadline_reached", timedOut);
        report.insert("source_ring_overruns", overruns);
        report.insert("source_buffer_frames", source.bufferFrameCount());
        report.insert("source_processed_ms", source.processedUSecs() / 1000.0);
    }
    report.insert("source_error", int(source.error()));
    report.insert("sink_error", int(speaker.error()));
    report.insert("sink_processed_ms", speaker.processedUSecs() / 1000.0);
    report.insert("tone_delivered_to_output", tone.atEnd() && speaker.state() == QtAudio::IdleState);
    source.stop();
    speaker.stop();
    afterCapture.start();
    report.insert("capture_wall_ms", active.elapsed());
    report.insert("warmup_discarded_pcm_frames", window.warmupFrames());
    report.insert("valid_pcm_frames", window.frames());
    report.insert("effective_capture_ms", 1000.0 * window.frames() / sampleRate);
    window.pcm.chop(window.pcm.size() % format.bytesPerFrame());
    return std::move(window.pcm);
}

int acousticExperiment(QCoreApplication& app, const QStringList& args, QJsonObject& report, QString& reason)
{
    const auto mode = args.at(1);
    const bool selfTest = mode == QStringLiteral("--acoustic-self-test");
    const bool toneOnly = mode == QStringLiteral("--acoustic-tone");
    const auto block = [&](const char* why) { reason = QString::fromLatin1(why); return 2; };
    const auto fail = [&](const char* why) { reason = QString::fromLatin1(why); return 1; };
    report.insert("retained_raw_media", false);
    report.insert("tone_length_ms", toneLengthMs);
    report.insert("tone_software_volume", double(toneVolume));
    report.insert("sample_rate_hz", sampleRate);
    report.insert("checks", QJsonObject{{"min_envelope_correlation", 0.65}, {"min_tone_power_fraction", 0.30},
        {"min_pcm_pearson_r", minCorrelation}, {"min_capture_ms", acousticMinimumMs}, {"max_capture_peak_dbfs", -0.1}});
    report.insert("scope", selfTest ? "memory-only synthetic fixture" : "acoustic stimulus match and in-memory recovery");
    if (toneOnly || !selfTest) report.insert("physical_latency_ms", QJsonValue());

    auto format = pcmFormat(1);
    QByteArray pcm;
    QElapsedTimer stopped;
    const auto ffmpeg = toneOnly ? QString() : QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (!toneOnly && ffmpeg.isEmpty()) return block("ffmpeg_missing");
    if (selfTest) {
        pcm = QByteArray(format.bytesForDuration(acousticCaptureMs * 1000), '\0');
        const auto stimulus = toneSequence(1);
        pcm.replace(format.bytesForDuration(430000), stimulus.size(), stimulus);
        const auto warmupBytes = format.bytesForDuration(acousticWarmupMs * 1000);
        AcousticWindow fixture(format);
        fixture.append(QByteArray(warmupBytes - 1, '\x01'));
        const auto nearPreroll = format.bytesForDuration(acousticPrerollMs * 1000) - 1;
        const QByteArray partial = QByteArray(1, '\x01') + pcm.first(nearPreroll);
        fixture.append(partial);
        const bool premature = fixture.readyForTone();
        fixture.append(QByteArrayView(pcm).sliced(nearPreroll, 1));
        const bool preroll = fixture.readyForTone() && !fixture.complete();
        fixture.append(pcm.sliced(nearPreroll + 1) + QByteArray(19, '\x01'));
        const auto shortMatch = matchAcoustic(pcm.first(format.bytesForDuration(acousticMinimumMs * 1000) - 1), format);
        const bool frameWindow = !premature && preroll && fixture.complete() && fixture.pcm == pcm
            && shortMatch.value("reason").toString() == QStringLiteral("insufficient_pcm");
        report.insert("frame_window_check", frameWindow);
        if (!frameWindow) return fail("capture_frame_window_self_test_failed");
        QByteArray other(pcm.size(), '\0');
        for (qsizetype i = 0; i < other.size() / 2; ++i)
            qToLittleEndian(qint16(3000 * std::sin(tau * 420 * i / sampleRate)), other.data() + i * 2);
        const auto negative = matchAcoustic(other, format);
        report.insert("different_tone_check", negative);
        if (negative.value("matched").toBool()) return fail("different_tone_was_matched");
    } else {
        const auto output = selectedRealtek(QMediaDevices::audioOutputs(), args.at(3));
        report.insert("output", args.at(3));
        if (output.isNull() || !output.isFormatSupported(pcmFormat(2))) return block("realtek_output_unavailable_for_pcm_48k");
        auto audio = toneSequence(2);
        QBuffer buffer(&audio);
        buffer.open(QIODevice::ReadOnly);
        QAudioSink sink(output, pcmFormat(2));
        sink.setVolume(toneVolume);
        if (toneOnly) return playTone(sink, buffer, report) ? 0 : block("tone_output_unavailable");

        const auto microphone = selectedRealtek(QMediaDevices::audioInputs(), args.at(4));
        report.insert("input", args.at(4));
        if (!consoleHandle(STD_INPUT_HANDLE)) return block("interactive_console_required");
        if (microphone.isNull()) return block("realtek_input_unavailable");
        if (!microphone.isFormatSupported(format)) format = pcmFormat(2);
        if (!microphone.isFormatSupported(format)) return block("realtek_input_pcm_48k_unsupported");
        const auto permission = app.checkPermission(QMicrophonePermission{});
        report.insert("permission", permissionName(permission));
        if (permission != Qt::PermissionStatus::Granted) return block("microphone_permission_required");
        report.insert("capture_limit_ms", acousticCaptureMs);
        report.insert("capture_wall_limit_ms", acousticWallLimitMs);
        report.insert("warmup_target_ms", acousticWarmupMs);
        report.insert("preroll_target_ms", acousticPrerollMs);
        pcm = sampleAcoustic(microphone, format, sink, buffer, report, stopped);
        if (!report.value("capture_started").toBool() || report.value("source_error").toInt() != 0)
            return block("microphone_capture_unavailable");
        if (report.value("source_ring_overruns").toInt() != 0) return fail("microphone_capture_overrun");
        if (report.value("sink_error").toInt() != 0 || !report.value("tone_delivered_to_output").toBool())
            return block("tone_output_during_capture_unavailable");
    }
    report.insert("channels", format.channelCount());
    const auto signal = levels(pcm, format);
    report.insert("pcm", signal);
    if (pcm.isEmpty()) return fail("no_complete_pcm_frames");
    const auto match = matchAcoustic(pcm, format);
    report.insert("capture_match", match);
    if (signal.value("valid_pcm_frames").toInteger() < sampleRate * acousticMinimumMs / 1000)
        return fail("insufficient_valid_pcm");
    const auto encoded = opus(ffmpeg, pcm, format.channelCount(), true);
    if (encoded.isEmpty()) return fail("opus_encode_failed");
    QJsonObject link;
    const auto received = modem(encoded, link);
    report.insert("link", link);
    if (received != encoded || link.value("rejected_frames").toInteger() != 0) return fail("modem_integrity_failed");
    const auto restored = opus(ffmpeg, received, format.channelCount(), false);
    if (restored.isEmpty()) return fail("opus_decode_failed");
    if (!selfTest) report.insert("capture_stop_to_recovered_pcm_ms", double(stopped.nsecsElapsed()) / 1e6);
    const auto recovery = matchAcoustic(restored, format);
    report.insert("recovery_match", recovery);
    const auto r = correlation(pcm, restored);
    report.insert("pcm_pearson_r", r);
    report.insert("recovered_pcm_frames", restored.size() / format.bytesPerFrame());
    if (!match.value("matched").toBool() || !recovery.value("matched").toBool()) return fail("acoustic_reference_not_matched");
    if (signal.value("peak_dbfs").toDouble() >= -0.1 || r.toDouble() < minCorrelation) return fail("acoustic_pcm_quality_failed");
    return 0;
}

void offerPlayback(const QByteArray& pcm, const QAudioFormat& format)
{
    FlushConsoleInputBuffer(GetStdHandle(STD_INPUT_HANDLE));
    display(QStringLiteral("按 Y 听一次恢复语音，按任意其他键或等待 10 秒退出。"));
    QElapsedTimer selection;
    selection.start();
    while (selection.elapsed() < 10000 && !_kbhit()) QThread::msleep(30);
    if (!_kbhit()) return;
    const auto key = _getwch();
    if (key != L'Y' && key != L'y') return;
    const auto output = QMediaDevices::defaultAudioOutput();
    if (output.isNull() || !output.isFormatSupported(format)) {
        display(QStringLiteral("默认输出设备不支持恢复的 PCM 格式。"));
        return;
    }
    QBuffer data;
    data.setData(pcm);
    data.open(QIODevice::ReadOnly);
    QAudioSink sink(output, format);
    sink.setVolume(0.2f);
    QEventLoop playback;
    QObject::connect(&sink, &QAudioSink::stateChanged, &playback, [&](QtAudio::State state) {
        if (state == QtAudio::IdleState || state == QtAudio::StoppedState) playback.quit();
    });
    sink.start(&data);
    if (sink.error() == QtAudio::NoError && sink.state() == QtAudio::ActiveState) {
        QTimer::singleShot(captureMs + 1500, &playback, &QEventLoop::quit);
        playback.exec();
    }
    const bool played = sink.error() == QtAudio::NoError && sink.state() == QtAudio::IdleState && data.atEnd();
    sink.stop();
    display(played ? QStringLiteral("回放结束。") : QStringLiteral("回放未完成。"));
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    const auto mode = args.value(1);
    const bool record = mode == QStringLiteral("--record");
    const bool selfTest = mode == QStringLiteral("--self-test");
    const bool preflight = mode == QStringLiteral("--preflight");
    const bool inventory = mode == QStringLiteral("--audio-endpoints") && args.size() == 3;
    const bool acoustic = (mode == QStringLiteral("--acoustic-self-test") && args.size() == 3)
        || (mode == QStringLiteral("--acoustic-tone") && args.size() == 4)
        || (mode == QStringLiteral("--acoustic-record") && args.size() == 5);
    const bool listen = record && args.size() == 4 && args.at(3) == QStringLiteral("--listen");
    if ((!inventory && !acoustic && ((!record && !preflight && !selfTest) || (args.size() != 3 && !listen)))
        || !args.value(2).endsWith(QStringLiteral(".json"), Qt::CaseInsensitive)) {
        display(QStringLiteral("用法：psklab_manual_voice.exe {--preflight|--self-test|--record} <结果.json> [--listen]"));
        display(QStringLiteral("验收：--audio-endpoints / --acoustic-self-test / --acoustic-tone / --acoustic-record <结果.json> [扬声器] [麦克风]"));
        return 2;
    }

    QSaveFile out(args.at(2));
    if (!out.open(QIODevice::WriteOnly)) {
        display(QStringLiteral("无法写入结果路径，请检查输出目录。"));
        return 3;
    }
    QJsonObject report{{"schema_version", 1}, {"mode", mode.sliced(2)}, {"capture_attempted", false}};
    const auto finish = [&](int code, QString reason = {}) {
        const auto verdict = code == 0 ? QStringLiteral("PASS") : code == 1 ? QStringLiteral("FAIL") : QStringLiteral("BLOCKED");
        report.insert("verdict", verdict);
        if (!reason.isEmpty()) report.insert("reason", reason);
        const auto data = QJsonDocument(report).toJson();
        if (out.write(data) != data.size() || !out.commit()) {
            display(QStringLiteral("无法保存结果 JSON。"));
            return 3;
        }
        display(verdict + (reason.isEmpty() ? QString() : QStringLiteral(" · ") + reason));
        display(QStringLiteral("结果已保存到 %1").arg(out.fileName()));
        return code;
    };

    if (inventory) {
        report.insert("inputs", describeAudioDevices(QMediaDevices::audioInputs()));
        report.insert("outputs", describeAudioDevices(QMediaDevices::audioOutputs()));
        report.insert("microphone_permission", permissionName(app.checkPermission(QMicrophonePermission{})));
        report.insert("windows_effects", realtekAudioEffects());
        return finish(0);
    }
    if (acoustic) {
        QString reason;
        const int code = acousticExperiment(app, args, report, reason);
        if (mode == QStringLiteral("--acoustic-record") && report.value("capture_attempted").toBool())
            report.insert("audio_effects", realtekAudioEffects());
        return finish(code, reason);
    }

    if (record && (!consoleHandle(STD_INPUT_HANDLE) || !consoleHandle(STD_OUTPUT_HANDLE)))
        return finish(2, QStringLiteral("interactive_console_required"));

    QAudioDevice microphone;
    auto format = pcmFormat(1);
    if (!selfTest) {
        int matches = 0;
        for (const auto& input : QMediaDevices::audioInputs()) {
            if (!input.description().contains(QStringLiteral("Realtek"), Qt::CaseInsensitive)) continue;
            microphone = input;
            ++matches;
        }
        report.insert("matching_realtek_inputs", matches);
        auto permission = app.checkPermission(QMicrophonePermission{});
        report.insert("permission", permissionName(permission));
        if (matches != 1 || microphone.isNull()) return finish(2, QStringLiteral("need_one_realtek_input"));
        report.insert("device", microphone.description());
        if (!microphone.isFormatSupported(format)) format = pcmFormat(2);
        if (!microphone.isFormatSupported(format)) return finish(2, QStringLiteral("realtek_pcm_format_unsupported"));
        if (record && permission == Qt::PermissionStatus::Undetermined) {
            permission = requestMicrophone(app);
            report.insert("permission", permissionName(permission));
        }
        if (permission != Qt::PermissionStatus::Granted) return finish(2, QStringLiteral("microphone_permission_required"));
    }
    report.insert("sample_rate_hz", sampleRate);
    report.insert("channels", format.channelCount());
    report.insert("pcm_format", QStringLiteral("s16le"));
    const auto ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (ffmpeg.isEmpty()) return finish(2, QStringLiteral("ffmpeg_missing"));
    const auto silence = QByteArray(format.bytesForFrames(windowFrames), '\0');
    const auto probe = opus(ffmpeg, silence, format.channelCount(), true);
    const bool codecReady = !probe.isEmpty() && opus(ffmpeg, probe, format.channelCount(), false).size() == silence.size();
    report.insert("opus_pipe_check", codecReady);
    if (!codecReady) return finish(2, QStringLiteral("libopus_round_trip_unavailable"));
    if (preflight) return finish(0);

    QElapsedTimer pipeline;
    QByteArray pcm;
    if (record) {
        report.insert("requested_capture_ms", captureMs);
        display(QStringLiteral("设备：%1").arg(microphone.description()));
        display(QStringLiteral("准备读：数字通信系统语音测试，一二三四五"));
        for (int second = countdownSeconds; second > 0; --second) {
            display(QString::number(second));
            QThread::sleep(1);
        }
        pcm = capture(microphone, format, report, pipeline);
    } else {
        pcm = fixture();
        pipeline.start();
    }
    const auto signal = levels(pcm, format);
    report.insert("pcm", signal);
    if (record && (!report.value("capture_started").toBool() || report.value("source_error").toInt() != 0))
        return finish(2, QStringLiteral("microphone_capture_unavailable"));
    if (pcm.isEmpty()) return finish(1, QStringLiteral("no_complete_pcm_frames"));

    QElapsedTimer stage;
    stage.start();
    auto encoded = opus(ffmpeg, pcm, format.channelCount(), true);
    report.insert("opus_encode_ms", double(stage.nsecsElapsed()) / 1e6);
    if (encoded.isEmpty()) return finish(1, QStringLiteral("opus_encode_failed"));
    QJsonObject link;
    auto received = modem(encoded, link);
    report.insert("link", link);
    if (link.value("rejected_frames").toInteger() != 0 || received != encoded)
        return finish(1, QStringLiteral("modem_integrity_failed"));
    encoded.clear();

    stage.restart();
    const auto restored = opus(ffmpeg, received, format.channelCount(), false);
    report.insert("opus_decode_ms", double(stage.nsecsElapsed()) / 1e6);
    if (restored.isEmpty()) return finish(1, QStringLiteral("opus_decode_failed"));
    report.insert(record ? "capture_stop_to_recovered_pcm_ms" : "fixture_to_recovered_pcm_ms",
                  double(pipeline.nsecsElapsed()) / 1e6);
    const auto r = correlation(pcm, restored);
    report.insert("recovered_pcm_frames", restored.size() / format.bytesPerFrame());
    report.insert("pcm_pearson_r", r);
    report.insert("checks", QJsonObject{{"min_capture_frames", minimumFrames}, {"max_silence_ratio", maxQuietRatio},
        {"max_clipping_ratio", maxClipRatio}, {"min_pcm_pearson_r", minCorrelation}});
    const bool quality = signal.value("valid_pcm_frames").toInteger() >= minimumFrames
        && signal.value("silence_ratio").toDouble() <= maxQuietRatio
        && signal.value("clipping_ratio").toDouble() <= maxClipRatio;
    const bool sameSize = restored.size() == pcm.size();
    const bool recovery = sameSize && r.toDouble() >= minCorrelation;
    pcm.clear();
    received.clear();
    const auto status = finish(quality && recovery ? 0 : 1,
                               !quality ? QStringLiteral("capture_quality_check_failed") :
                               !recovery ? QStringLiteral("pcm_recovery_check_failed") : QString());
    if (listen && status != 3 && sameSize) offerPlayback(restored, format);
    return status;
}
