#pragma once

#include "media.hpp"
#include <QJsonArray>
#include <QList>

struct ReceivedSegment {
    QString path;
    qint64 startUs = 0;
    qint64 durationUs = 0;
    int frames = 0;
};

struct VideoQuality {
    QString error;
    double psnr = 0;
    double ssim = 0;
    bool infinitePsnr = false;
    int frames = 0;
    int width = 0;
    int height = 0;
    QJsonArray segments;
};

VideoQuality measureQuality(const QString& source, const QString& received, const QString& workingDirectory,
                            const TransferCancelled& cancelled = {}, qint64 sourceOffsetUs = 0);
bool writeQualityReport(const QString& path, const VideoQuality& quality);
VideoQuality measureSegments(const QString& source, const QList<ReceivedSegment>& segments,
                             const TransferCancelled& cancelled);
