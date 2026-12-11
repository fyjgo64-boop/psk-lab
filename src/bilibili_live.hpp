#pragma once

#include "media.hpp"

#include <QUrl>

struct BilibiliLiveSource {
    QUrl stream;
    QString roomId;
    QString format;
    QString error;
};

bool isBilibiliLiveLink(const QString& text);
BilibiliLiveSource resolveBilibiliLive(const QString& text, const TransferCancelled& cancelled = {});
int checkBilibiliLiveResolver();
