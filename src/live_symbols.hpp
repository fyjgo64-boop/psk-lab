#pragma once

#include "av_container.hpp"
#include "media.hpp"

#include <QFutureWatcher>
#include <QJsonObject>
#include <QWidget>
#include <deque>

class QComboBox;
class QLabel;
class FileSymbolView;

// The live reader sees accepted bytes in actual delivery order, before
// decoder buffering. A Matroska picture is linked to the RF packet which
// delivered its last byte, not to the newest packet when paint() runs.
class StreamSymbolFeed {
public:
    struct Packet {
        psk::LinkConfig link;
        QByteArray payload;
        quint64 revision=0;
        quint32 sequence=0;
        double start=0;
        qint64 video=-1,pts=-1;
        qint64 begin=0,end=0,packetStart=0;
        std::size_t samples=0,errors=0,corrections=0;
        bool last=false,valid=false;
        FileTraceFrame reconstruct() const;
    };
    struct Selection {
        FileTraceFrame air;
        Packet current,media;
        bool mapped=false,missing=false;
    };
    void deliver(const psk::LinkConfig& link,quint64 revision,quint32 sequence,bool last,
                 const QByteArray& bytes,const psk::Delivery& frame,double start,
                 const std::shared_ptr<psk::SymbolTrace>& raw);
    Selection select(qint64 videoIndex,qint64 pts,int mode) const;
private:
    mutable std::mutex gate_;
    RawAvReader reader_;
    std::deque<Packet> video_,audio_;
    FileTraceFrame air_;
    Packet current_;
    qint64 bytes_=0,videoIndex_=0;
    bool mapping_=true;
};

class LiveSymbols final : public QWidget {
public:
    explicit LiveSymbols(QWidget* parent=nullptr);
    void begin(std::shared_ptr<StreamSymbolFeed> feed, bool audio);
    void sample(qint64 videoIndex,qint64 pts,bool final=false);
    void pending(const psk::LinkConfig& link,quint64 revision);
    QJsonObject evidence() const;
private:
    void present(const StreamSymbolFeed::Packet& packet,const FileTraceFrame& frame);
    FileSymbolView* graph_;
    QComboBox* mode_;
    QLabel* status_;
    std::shared_ptr<StreamSymbolFeed> feed_,task_;
    QFutureWatcher<FileTraceFrame> job_;
    StreamSymbolFeed::Packet waiting_;
    int taskMode_=0;
    quint64 requested_=0;
    int matched_=0,airUpdates_=0,failed_=0;
    int audioMatches_=0;
    qint64 lastIndex_=-1,lastPts_=-1;
    QJsonObject lastMatch_;
};
