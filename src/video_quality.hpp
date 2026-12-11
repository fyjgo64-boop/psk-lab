#pragma once

#include "media.hpp"

struct VideoQuality {
    QString error;
    double psnr = 0;
    double ssim = 0;
    bool infinitePsnr = false;
    int frames = 0;
};

VideoQuality measureQuality(const QString& source, const QString& received, const QString& workingDirectory,
                            const TransferCancelled& cancelled = {}, qint64 sourceOffsetUs = 0);
bool writeQualityReport(const QString& path, const VideoQuality& quality);
