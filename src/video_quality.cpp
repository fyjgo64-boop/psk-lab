#include "video_quality.hpp"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>

namespace {

struct Command {
    QByteArray output;
    QByteArray diagnostics;
    bool ok = false;
};

Command run(const QString& executable, const QStringList& arguments, const QString& directory,
            const TransferCancelled& cancelled)
{
    QProcess child;
    child.setWorkingDirectory(directory);
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("TEMP"), directory);
    environment.insert(QStringLiteral("TMP"), directory);
    child.setProcessEnvironment(environment);
    child.start(executable, arguments, QIODevice::ReadOnly);
    if (!child.waitForStarted(5000)) return {{}, child.errorString().toUtf8(), false};
    Command result;
    while (child.state() != QProcess::NotRunning) {
        if (cancelled && cancelled()) {
            child.kill();
            child.waitForFinished(2000);
            return {{}, QStringLiteral("画质测量已取消。").toUtf8(), false};
        }
        child.waitForFinished(100);
        result.diagnostics = (result.diagnostics + child.readAllStandardError()).right(16384);
    }
    result.output = child.readAllStandardOutput();
    result.diagnostics = (result.diagnostics + child.readAllStandardError()).right(16384);
    result.ok = child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0;
    return result;
}

} // namespace

VideoQuality measureQuality(const QString& source, const QString& received, const QString& workingDirectory,
                            const TransferCancelled& cancelled, qint64 sourceOffsetUs)
{
    const auto ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    const auto ffprobe = QStandardPaths::findExecutable(QStringLiteral("ffprobe"));
    if (ffmpeg.isEmpty() || ffprobe.isEmpty() || !QFileInfo(source).isFile() || !QFileInfo(received).isFile()) {
        return {QStringLiteral("画质测量需要源视频、已恢复视频以及本机 FFmpeg/ffprobe。")};
    }
    const auto referencePath = QFileInfo(source).absoluteFilePath();
    const auto recoveredPath = QFileInfo(received).absoluteFilePath();
    const auto probe = run(ffprobe, {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-select_streams"),
        QStringLiteral("v:0"), QStringLiteral("-show_entries"), QStringLiteral("stream=width,height,avg_frame_rate,r_frame_rate"),
        QStringLiteral("-of"), QStringLiteral("json"), recoveredPath}, workingDirectory, cancelled);
    if (!probe.ok) return {QString::fromUtf8(probe.diagnostics).trimmed()};
    const auto streams = QJsonDocument::fromJson(probe.output).object().value(QStringLiteral("streams")).toArray();
    if (streams.isEmpty()) return {QStringLiteral("恢复文件中没有可比较的视频流。")};
    const auto format = streams.at(0).toObject();
    const int width = format.value(QStringLiteral("width")).toInt();
    const int height = format.value(QStringLiteral("height")).toInt();
    auto fps = format.value(QStringLiteral("avg_frame_rate")).toString();
    if (fps.isEmpty() || fps == QStringLiteral("0/0")) fps = format.value(QStringLiteral("r_frame_rate")).toString();
    const QRegularExpression ratio(QStringLiteral("^[1-9][0-9]{0,8}/[1-9][0-9]{0,8}$"));
    if (width < 1 || height < 1 || !ratio.match(fps).hasMatch()) return {QStringLiteral("恢复视频的分辨率或帧率不可用。")};
    // Round both clocks to a frame tick before framesync. MKV's 33 ms and 1/30 s
    // must select the same frame. Preserve gaps instead of numbering frames anew.
    const auto filters = QStringLiteral(
        "[0:v]fps=%1,scale=%2:%3,format=yuv420p,setpts=PTS-STARTPTS,settb=1/(%1),split=2[refp][refs];"
        "[1:v]format=yuv420p,setpts=PTS-STARTPTS,settb=1/(%1),split=2[rxp][rxs];"
        "[rxp][refp]psnr=shortest=1[p];[rxs][refs]ssim=shortest=1[s]").arg(fps).arg(width).arg(height);
    QStringList arguments{QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("info"),
        QStringLiteral("-nostdin"), QStringLiteral("-progress"), QStringLiteral("pipe:1"), QStringLiteral("-nostats")};
    if (sourceOffsetUs > 0) arguments << QStringLiteral("-ss") << QString::number(sourceOffsetUs / 1e6, 'f', 6);
    arguments += {
        QStringLiteral("-i"), referencePath, QStringLiteral("-i"), recoveredPath, QStringLiteral("-filter_complex_threads"), QStringLiteral("2"),
        QStringLiteral("-filter_complex"), filters, QStringLiteral("-map"), QStringLiteral("[p]"), QStringLiteral("-map"),
        QStringLiteral("[s]"), QStringLiteral("-f"), QStringLiteral("null"), QStringLiteral("-")};
    const auto compare = run(ffmpeg, arguments, workingDirectory, cancelled);
    const QString log = QString::fromLocal8Bit(compare.diagnostics);
    const auto psnr = QRegularExpression(QStringLiteral("PSNR.*?average:([0-9.]+|inf)")).match(log);
    const auto ssim = QRegularExpression(QStringLiteral("SSIM.*?All:([0-9.]+)")).match(log);
    if (!compare.ok || !psnr.hasMatch() || !ssim.hasMatch()) {
        return {QStringLiteral("画质测量失败\n%1").arg(log.right(1200).trimmed())};
    }
    VideoQuality result;
    result.infinitePsnr = psnr.captured(1) == QStringLiteral("inf");
    result.psnr = psnr.captured(1).toDouble();
    result.ssim = ssim.captured(1).toDouble();
    for (const auto& line : compare.output.split('\n')) {
        if (line.startsWith("frame=")) result.frames = std::max(result.frames, line.sliced(6).trimmed().toInt());
    }
    return result;
}

bool writeQualityReport(const QString& path, const VideoQuality& quality)
{
    const QJsonObject value{{"error", quality.error}, {"frames", quality.frames}, {"ssim", quality.ssim},
        {"psnr_db", quality.infinitePsnr ? QJsonValue(QStringLiteral("inf")) : QJsonValue(quality.psnr)}};
    QSaveFile file(path);
    const auto data = QJsonDocument(value).toJson();
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}
