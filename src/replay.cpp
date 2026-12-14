#include "replay.hpp"
#include "resource_trace.hpp"
#include "experiment.hpp"
#include "window.hpp"
#include "stream.hpp"

#include <QBuffer>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QRegularExpression>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QImageReader>
#include <QJsonDocument>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace diagnostics {
namespace {
constexpr int maxShots = 12;
constexpr int intervalMs = 250;
constexpr int maxWidth = 960, maxHeight = 540;
constexpr qsizetype maxJpeg = 240 * 1024;
}

ReplayHistory::ReplayHistory(bool pictures) : pictures_(pictures) { clock_.start(); }

// This and submitted() run on the UI thread. Use real elapsed time, not the requested FPS.
bool ReplayHistory::beginSample()
{
    if (!pictures_ || clock_.elapsed() < nextMs_) return false;
    nextMs_ = clock_.elapsed() + intervalMs;
    return true;
}

void ReplayHistory::observe(const StreamResult& result)
{
    const std::lock_guard lock(mutex_);
    counters_ = {{"elapsed_ms", clock_.elapsed()}, {"packets", static_cast<qint64>(result.media.frames)},
        {"rejected", static_cast<qint64>(result.media.dropped)}, {"decoded", result.media.decodedFrames},
        {"encoded", result.media.encodedFrames}, {"rx_bytes", result.media.recoveredBytes}};
}

void ReplayHistory::submitted(qint64 index, qint64 ptsMs, quint64 count, QImage image)
{
    const qint64 now = clock_.elapsed();
    if (image.width() > maxWidth || image.height() > maxHeight)
        image = image.scaled(maxWidth, maxHeight, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    const std::lock_guard lock(mutex_);
    latest_ = {{"video_index", index}, {"pts_ms", ptsMs}, {"presented", static_cast<qint64>(count)},
               {"elapsed_ms", now}};
    if (!pictures_ || image.isNull()) return;
    auto state = latest_;
    if (counters_.value("elapsed_ms").toInteger() <= now) state.insert("counters", counters_);
    history_.push_back({state, std::move(image)});
    if (history_.size() > maxShots) history_.pop_front();
}

QJsonArray ReplayHistory::capture(QJsonObject& details, bool includePictures) const
{
    std::deque<Sample> samples;
    {
        const std::lock_guard lock(mutex_);
        details.insert("elapsed_ms", clock_.elapsed());
        details.insert("last_submission", latest_);
        details.insert("counters", counters_);
        details.insert("picture_logging", pictures_);
        if (includePictures) samples = history_;
    }
    // JPEG compression and file writes never hold the shared history lock.
    QJsonArray frames;
    for (auto& sample : samples) {
        QByteArray bytes;
        QBuffer output(&bytes);
        if (!output.open(QIODevice::WriteOnly) || !sample.image.save(&output, "JPEG", 82)
            || bytes.size() > maxJpeg) continue;
        sample.state.insert("jpeg", QString::fromLatin1(bytes.toBase64()));
        frames.append(sample.state);
    }
    return frames;
}

namespace {
QString timeText(qint64 ms)
{
    if (ms < 0) return QStringLiteral("—");
    return QStringLiteral("%1:%2:%3.%4").arg(ms / 3600000, 2, 10, QChar('0'))
        .arg(ms / 60000 % 60, 2, 10, QChar('0')).arg(ms / 1000 % 60, 2, 10, QChar('0'))
        .arg(ms % 1000, 3, 10, QChar('0'));
}

QString value(const QJsonObject& obj, const char* key)
{
    const auto v = obj.value(key);
    return v.isDouble() ? QString::number(v.toDouble(), 'g', 12) : QStringLiteral("—");
}

QString headline(const QJsonObject& event)
{
    return QStringLiteral("%1   %2   %3").arg(event.value("utc").toString().mid(11,12),
        event.value("stage").toString().left(36), event.value("message").toString().simplified().left(155));
}

// Treat a log as data. Only decode inline, size-bounded JPEGs. A log may not open files or contact a server.
QImage decode(const QString& base64)
{
    if (base64.isEmpty() || base64.size() > maxJpeg * 4 / 3) return {};
    auto bytes = QByteArray::fromBase64(base64.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
    if (!bytes.startsWith("\xff\xd8") || !bytes.endsWith("\xff\xd9")) return {};
    QBuffer input(&bytes);
    if (!input.open(QIODevice::ReadOnly)) return {};
    QImageReader reader(&input, "JPEG");
    reader.setAutoDetectImageFormat(false);
    const auto size = reader.size();
    if (size.isEmpty() || size.width() > maxWidth || size.height() > maxHeight) return {};
    return reader.read();
}

class Picture final : public QWidget {
public:
    QImage image;
    QString placeholder;
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), QColor("#060e18"));
        if (image.isNull()) {
            painter.setPen(QColor("#bdd0e4"));
            painter.drawText(rect().adjusted(12, 10, -12, -10), Qt::AlignCenter | Qt::TextWordWrap, placeholder);
            return;
        }
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        const auto fit = image.size().scaled(size(), Qt::KeepAspectRatio);
        painter.drawImage(QRect((width() - fit.width()) / 2, (height() - fit.height()) / 2, fit.width(), fit.height()), image);
    }
};

class ReplayPanel final : public QWidget {
public:
    explicit ReplayPanel(QWidget* parent) : QWidget(parent)
    {
        setObjectName(QStringLiteral("diagnosticReplay"));
        auto* column = new QVBoxLayout(this);
        auto* navigation = new QHBoxLayout;
        auto* previous = new QPushButton(QStringLiteral("上一事件"));
        auto* next = new QPushButton(QStringLiteral("下一事件"));
        outcome_->setObjectName(QStringLiteral("replayOutcome"));
        events_->setObjectName(QStringLiteral("replayEvents"));
        events_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        events_->setMinimumContentsLength(12);
        navigation->addWidget(events_, 1);
        navigation->addWidget(previous);
        navigation->addWidget(next);
        navigation->addWidget(outcome_);
        navigation->addWidget(experiment_);
        experiment_->setObjectName("m8OpenRecording");
        experiment_->setToolTip(QStringLiteral("仅在关联的本机实验包已写完后可打开"));
        connect(experiment_,&QPushButton::clicked,this,[this]{
            auto* dialog=dynamic_cast<QDialog*>(window());
            auto* app=dialog?dynamic_cast<Window*>(dialog->parentWidget()):nullptr;
            QString archivePath;
            // Resolve only a generated basename. Never take an absolute path or a URL
            // from a log. Support a portable folder with a logs/ subdirectory.
            for (const auto& base : {localFolder_,m8::directory()}) {
                if (!base.startsWith("D:/",Qt::CaseInsensitive)) continue;
                for (const auto& candidate : {base,QDir::cleanPath(base+"/..")}) {
                    if (candidate!=base && QFileInfo(base).fileName()!="logs") continue;
                    QFileInfo file(QDir(candidate),archiveName_);
                    if (file.isFile() && !file.isSymLink() && file.canonicalPath()==candidate) {
                        archivePath=file.absoluteFilePath();
                        break;
                    }
                }
                if (!archivePath.isEmpty()) break;
            }
            if (!app || archivePath.isEmpty()) {
                status_->setText(QStringLiteral("未找到对应的本机实验包。请等写入完成，或在实验复现页手动导入。"));
                return;
            }
            dialog->hide();
            app->selectPage(4);
            m8::open(*app,archivePath,archiveRun_);
        });
        auto* middle = new QHBoxLayout;
        picture_->setObjectName(QStringLiteral("replayPicture"));
        picture_->setMinimumSize(320, 180);
        metrics_->setMinimumWidth(240);
        metrics_->setMaximumWidth(310);
        metrics_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
        middle->addWidget(picture_, 1);
        middle->addWidget(metrics_);
        auto* transport = new QHBoxLayout;
        play_->setObjectName(QStringLiteral("replayPlay"));
        seek_->setObjectName(QStringLiteral("replaySeek"));
        position_->setObjectName(QStringLiteral("replayPosition"));
        status_->setObjectName(QStringLiteral("replayStatus"));
        for (auto* label : {file_, metrics_, status_, position_}) {
            label->setTextFormat(Qt::PlainText);
            label->setWordWrap(true);
            label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        }
        transport->addWidget(play_);
        transport->addWidget(seek_, 1);
        column->addWidget(file_);
        column->addLayout(navigation);
        column->addWidget(status_);
        column->addLayout(middle, 1);
        column->addWidget(position_);
        column->addLayout(transport);
        timer_.setSingleShot(true);
        connect(events_, &QComboBox::currentIndexChanged, this, [this](int i) { select(i); });
        connect(previous, &QPushButton::clicked, this, [this] { if (events_->currentIndex() > 0) events_->setCurrentIndex(events_->currentIndex() - 1); });
        connect(next, &QPushButton::clicked, this, [this] {
            if (events_->currentIndex() + 1 < events_->count()) events_->setCurrentIndex(events_->currentIndex() + 1);
        });
        connect(outcome_, &QPushButton::clicked, this, [this] { events_->setCurrentIndex(outcomeIndex_); });
        connect(seek_, &QSlider::valueChanged, this, [this] { showShot(); });
        connect(seek_, &QSlider::sliderPressed, this, [this] { pause(); });
        connect(play_, &QPushButton::clicked, this, [this] {
            if (timer_.isActive()) { pause(); return; }
            if (seek_->value() == seek_->maximum()) seek_->setValue(0);
            advance();
        });
        connect(&timer_, &QTimer::timeout, this, [this] { seek_->setValue(seek_->value() + 1); advance(); });
        reset(QStringLiteral("导入本机 JSONL 日志，或选择“回放本次日志”。"));
    }

    bool load(const QString& path)
    {
        reset(QStringLiteral("没有可回放的记录。"));
        QFile input(path);
        if (path.isEmpty() || !QFileInfo(input).isFile() || !input.open(QIODevice::ReadOnly)) {
            reset(QStringLiteral("暂无日志或无法读取文件。"));
            return false;
        }
        // Retain a bounded tail of the journal. Ignore a partial line if a writer is still flushing.
        localFolder_=QFileInfo(input).canonicalPath();
        constexpr qint64 limit = 48 * 1024 * 1024, lineLimit = 5 * 1024 * 1024;
        const auto end = input.size();
        bool truncated = end > limit;
        if (truncated && !input.seek(end - limit)) return false;
        bool skip = truncated;
        int invalid = 0;
        while (input.pos() < end) {
            const auto line = input.readLine(std::min(lineLimit, end - input.pos() + 1));
            if (line.isEmpty()) break;
            const bool more = !line.endsWith('\n') && input.pos() < end;
            const bool discard = skip || more;
            skip = more;
            if (discard) { ++invalid; continue; }
            auto event = QJsonDocument::fromJson(line).object();
            if (!event.value("stage").isString() || !event.value("details").isObject()
                || !event.value("message").isString() || event.value("receiver_frames").toArray().size() > maxShots) {
                ++invalid;
                continue;
            }
            rows_.push_back(std::move(event));
            if (rows_.size() > 2000) { rows_.pop_front(); truncated = true; }
        }
        if (rows_.empty()) {
            reset(QStringLiteral("未找到有效的 PSK Lab 事件，请导入运行日志（.jsonl）。"));
            return false;
        }
        file_->setText(QStringLiteral("%1 · %2 条事件 · UTC%3%4").arg(QFileInfo(input).fileName()).arg(rows_.size())
            .arg(truncated ? QStringLiteral(" · 仅显示末段") : QString{},
                 invalid ? QStringLiteral(" · 已跳过 %1 条不完整或无效记录").arg(invalid) : QString{}));
        int selected = 0, highest = -1;
        {
            const QSignalBlocker blocker(events_);
            for (const auto& row : rows_) {
                const int rank = (row.value("details").toObject().contains("experiment")?8:0)
                    + (!row.value("receiver_frames").toArray().isEmpty() ? 4 : 0)
                    + (row.value("stage") == "link.reject" ? 3 : row.value("level") == "error" ? 2 : 0);
                if (rank > highest) { selected = events_->count(); highest = rank; }
                events_->addItem(headline(row));
            }
            events_->setCurrentIndex(selected);
        }
        select(selected);
        return true;
    }

private:
    void pause()
    {
        timer_.stop();
        play_->setText(QStringLiteral("播放采样"));
    }

    void hideEvent(QHideEvent*) override { pause(); }

    void reset(const QString& message)
    {
        pause();
        events_->clear();
        rows_.clear();
        shots_ = {};
        file_->clear();
        status_->clear();
        metrics_->clear();
        position_->clear();
        seek_->setRange(0, 0);
        play_->setEnabled(false);
        seek_->setEnabled(false);
        outcome_->setEnabled(false);
        experiment_->hide();
        picture_->image = {};
        picture_->placeholder = message;
        picture_->update();
    }

    void advance()
    {
        const int i = seek_->value();
        if (i >= seek_->maximum()) { pause(); return; }
        const auto time = [this](int n) { return shots_.at(n).toObject().value("elapsed_ms").toDouble(); };
        play_->setText(QStringLiteral("暂停"));
        timer_.start(static_cast<int>(std::clamp(time(i + 1) - time(i), 40.0, 60000.0)));
    }

    void select(int i)
    {
        pause();
        if (i < 0 || i >= static_cast<int>(rows_.size())) return;
        const auto& row = rows_[i];
        const auto details = row.value("details").toObject();
        const auto run = details.value("run_id").toString();
        archiveName_ = details.value("experiment").toString();
        archiveRun_ = run;
        static const QRegularExpression validName(QStringLiteral("^[0-9]{8}-[0-9]{6}-[0-9]{3}-[a-f0-9]{32}\\.pskexp$"));
        if (!validName.match(archiveName_).hasMatch()) archiveName_.clear();
        experiment_->setVisible(!archiveName_.isEmpty());
        outcomeIndex_ = -1;
        for (int j = i + 1; !run.isEmpty() && j < static_cast<int>(rows_.size()); ++j) {
            if (rows_[j].value("stage") == "stream" && rows_[j].value("details").toObject().value("run_id") == run) {
                outcomeIndex_ = j;
                break;
            }
        }
        outcome_->setEnabled(outcomeIndex_ >= 0);
        const auto observed = details.value("observed").toObject();
        auto link = details.value("link").toObject();
        if (link.isEmpty()) link = details.value("last_link_change").toObject();
        if (link.isEmpty()) link = details.value("initial_link").toObject();
        const auto last = details.value("last_submission").toObject();
        const auto src = details.value("source").toString();
        const auto origin = src == "live" ? QStringLiteral("直播") : src == "camera" ? QStringLiteral("摄像头")
            : src == "recording" ? QStringLiteral("录像") : src == "fixture" ? QStringLiteral("合成采集")
            : src == "multiplex" ? QStringLiteral("无线多业务") : src == "file" ? QStringLiteral("文件") : QStringLiteral("运行事件");
        const QStringList modes{QStringLiteral("单载波 PSK"), QStringLiteral("固定 OFDM"), QStringLiteral("自适应 OFDM")};
        QStringList lines{origin + "  " + details.value("codec").toString().left(12)};
        if (details.value("height").toInt() > 0)
            lines << QStringLiteral("目标  %1p · %2 fps").arg(value(details,"height"), value(details,"fps"));
        if (!link.isEmpty()) {
            lines << modes.value(link.value("link").toInt(-1), QStringLiteral("链路未知"))
                  << QStringLiteral("采样 SNR  %1 dB").arg(value(link, "snr_db"))
                  << QStringLiteral("复基带  %1 MS/s").arg(link.value("sample_rate_hz").toDouble() / 1e6)
                  << QStringLiteral("回波  %1    FEC  %2").arg(value(link,"echo_gain"),
                     link.value("fec").toBool() ? QStringLiteral("开") : QStringLiteral("关"));
            const auto carrier = link.value("carrier").toObject();
            const auto mode = carrier.value("mode").toString();
            if (mode == "closed" || mode == "open") {
                lines << QStringLiteral("载波恢复%1    频偏 %2 Hz    相跳 %3°")
                    .arg(mode == "closed" ? QStringLiteral("开启") : QStringLiteral("关闭"),
                         value(carrier,"offset_hz"),value(carrier,"step_deg"));
            }
        }
        if (details.contains("elapsed_ms"))
            lines << QStringLiteral("片段用时  %1").arg(timeText(details.value("elapsed_ms").toInteger(-1)));
        if (!last.isEmpty()) lines << QStringLiteral("最后提交  #%1").arg(value(last,"video_index"));
        if (details.contains("sequence")) lines << QStringLiteral("通信分组  #%1").arg(value(details,"sequence"));
        if (!observed.isEmpty()) lines << QStringLiteral("拒收判据  %1").arg(observed.value("reason").toString().left(24))
            << QStringLiteral("纠错前误码  %1 位").arg(value(observed,"bit_errors"))
            << QStringLiteral("非零综合征  %1").arg(value(observed,"syndromes"));
        if (details.contains("rejected")) lines << QStringLiteral("累计拒帧  %1").arg(value(details,"rejected"));
        if (details.contains("queue_drops")) lines << QStringLiteral("队列丢弃  %1 包").arg(value(details,"queue_drops"));
        if (details.contains("matched")) lines << (details.value("matched").toBool() ? QStringLiteral("原判决与复算一致") : QStringLiteral("复算结果不同"));
        if (details.contains("decoded")) lines << QStringLiteral("编码 / 解码 / 提交  %1 / %2 / %3").arg(value(details,"encoded"), value(details,"decoded"), value(details,"presented"))
            << QStringLiteral("预览丢帧  %1").arg(value(details,"preview_drops"));
        if (details.contains("presentation_gap_max_ms"))
            lines << QStringLiteral("最长提交间隔  %1 ms").arg(details.value("presentation_gap_max_ms").toDouble(), 0, 'f', 1);
        if (details.contains("audio_dropped_samples") && details.value("audio").toBool())
            lines << QStringLiteral("音频欠载 / 丢弃  %1 / %2").arg(value(details,"audio_underruns"), value(details,"audio_dropped_samples"));
        const auto resourceSummary=details.value("system_resources").toObject();
        if (resourceSummary.value("worst_gap").isObject()) {
            lines << resources::describe(resourceSummary.value("worst_gap").toObject());
            const auto incident=resourceSummary.value("last_incident").toObject();
            if (!incident.isEmpty()) lines << QStringLiteral("最近异常  %1 s  ·  %2")
                .arg(incident.value("us").toDouble()/1e6,0,'f',2).arg(incident.value("incident").toString().left(100));
        }
        if (details.contains("file_position")) lines << QStringLiteral("文件进度  %1 / %2 B").arg(value(details,"file_position"), value(details,"total_bytes"));
        metrics_->setText(lines.join(u'\n'));
        const auto stage = row.value("stage").toString();
        const auto reason = observed.value("reason").toString();
        QString title = row.value("message").toString().left(512);
        if (stage == "link.reject") {
            const auto symptom = reason == "header" ? QStringLiteral("帧头校验失败")
                : reason == "crc32" ? QStringLiteral("负载 CRC32 校验失败")
                : reason == "sequence" ? QStringLiteral("通信帧序号不符") : QStringLiteral("接收校验失败");
            title = QStringLiteral("%1，分组 #%2 未交付。").arg(symptom, value(details,"sequence"));
            if (!row.value("receiver_frames").toArray().isEmpty())
                title += QStringLiteral("下方显示异常前接收端已提交的画面。");
        }
        status_->setText(title);
        shots_ = row.value("receiver_frames").toArray();
        if (row.value("stage") == "link.replay" && i > 0) {
            const auto& prior = rows_[i-1];
            const auto d = prior.value("details").toObject();
            if (prior.value("stage") == "link.reject" && details.value("run_id").isString()
                && details.value("run_id") == d.value("run_id") && details.value("sequence") == d.value("sequence"))
                shots_ = prior.value("receiver_frames").toArray();
        }
        const QSignalBlocker block(seek_);
        seek_->setRange(0, std::max(0, static_cast<int>(shots_.size()) - 1));
        seek_->setValue(seek_->maximum());
        play_->setEnabled(shots_.size() > 1);
        seek_->setEnabled(shots_.size() > 1);
        showShot();
    }

    void showShot()
    {
        const auto i = events_->currentIndex();
        if (i < 0 || i >= static_cast<int>(rows_.size())) return;
        const auto details = rows_[i].value("details").toObject();
        const auto last = details.value("last_submission").toObject();
        const auto shot = shots_.isEmpty() ? QJsonObject{} : shots_.at(seek_->value()).toObject();
        picture_->image = decode(shot.value("jpeg").toString());
        picture_->placeholder = !shot.isEmpty() ? QStringLiteral("此画面损坏或尺寸超限。")
            : !details.contains("picture_logging") ? QStringLiteral("未记录画面 · 仅能查看事件和已记录的参数")
            : !details.value("picture_logging").toBool() ? QStringLiteral("未记录画面 · 当时未开启画面保存")
            : last.isEmpty() ? QStringLiteral("此时接收端还没有提交画面")
            : QStringLiteral("此事件没有附带画面，请查看首次拒帧或片段结束事件。");
        picture_->update();
        const auto state = shot.isEmpty() ? last : shot;
        const auto pts = state.value("pts_ms").toInteger(-1);
        const auto start = details.value("media_start_us").toInteger(0) / 1000;
        const bool inferred = !details.value("native_preview").toBool() && !details.value("audio").toBool();
        QString caption;
        if (pts >= 0 && pts < 1000000000000LL) {
            caption = QStringLiteral("%1接收进度  %2  ·  视频帧 #%3  ·  已提交 %4 帧")
                .arg(inferred ? QStringLiteral("估算") : QString{}, timeText(start + pts), value(state,"video_index"), value(state,"presented"));
        }
        if (!shot.isEmpty()) {
            const auto counters = shot.value("counters").toObject();
            const auto delta = details.value("elapsed_ms").toDouble() - shot.value("elapsed_ms").toDouble();
            caption += QStringLiteral("\n采样 %1 / %2  ·  事件前 %3 ms")
                .arg(seek_->value() + 1).arg(shots_.size()).arg(delta, 0, 'f', 0);
            if (counters.contains("elapsed_ms")) {
                const auto lag = shot.value("elapsed_ms").toDouble() - counters.value("elapsed_ms").toDouble();
                caption += QStringLiteral("  ·  画面前 %1 ms 的统计  %2 个分组，解码 %3 帧")
                    .arg(lag, 0, 'f', 0).arg(value(counters,"packets"), value(counters,"decoded"));
            }
        }
        position_->setText(caption);
    }

    QLabel* file_ = new QLabel;
    QComboBox* events_ = new QComboBox;
    QPushButton* outcome_ = new QPushButton(QStringLiteral("片段结果"));
    int outcomeIndex_ = -1;
    QPushButton* experiment_ = new QPushButton(QStringLiteral("打开 M8"));
    QString archiveName_,archiveRun_,localFolder_;
    QLabel* status_ = new QLabel;
    Picture* picture_ = new Picture;
    QLabel* metrics_ = new QLabel;
    QLabel* position_ = new QLabel;
    QPushButton* play_ = new QPushButton;
    QSlider* seek_ = new QSlider(Qt::Horizontal);
    QTimer timer_;
    std::deque<QJsonObject> rows_;
    QJsonArray shots_;
};
} // namespace

QWidget* replayPanel(QWidget* parent) { return new ReplayPanel(parent); }

bool importLog(QWidget* panel, const QString& path)
{
    auto* replay = dynamic_cast<ReplayPanel*>(panel);
    return replay && replay->load(path);
}

} // namespace diagnostics
