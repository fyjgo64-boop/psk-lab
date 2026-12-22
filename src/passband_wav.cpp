#include "passband_wav.hpp"

#include <QFile>
#include <QSaveFile>
#include <QtEndian>
#include <algorithm>
#include <cmath>

namespace passband {
QString payloadText(const psk::Telegram& msg)
{
    if (msg.status!=psk::TelegramStatus::delivered) return {};
    const auto bytes=QByteArray::fromRawData(reinterpret_cast<const char*>(msg.payload.data()),msg.payload.size());
    return msg.binary ? QString::fromLatin1(bytes.toHex(' ').toUpper()) : QString::fromUtf8(bytes);
}

QString status(const psk::Telegram& msg)
{
    switch (msg.status) {
    case psk::TelegramStatus::noPreamble: return "未捕获前导";
    case psk::TelegramStatus::truncated: return "样点不足";
    case psk::TelegramStatus::badHeader: return "帧头无效";
    case psk::TelegramStatus::badCrc: return "正文 CRC 错误";
    case psk::TelegramStatus::delivered: return "两级 CRC 通过";
    }
    return "未交付";
}

bool writeWav(const QString& path,const psk::Run& run)
{
    if (!run.telegram) return false;
    const auto& samples=run.nodes[std::size_t(psk::Node::channel)];
    if (samples.empty()) return false;
    double peak=1.e-12;
    for (auto v:samples) peak=std::max(peak,std::abs(v.real()));
    const auto size=quint32(samples.size()*2);
    QByteArray bytes("RIFF");
    const auto word=[&](quint32 v,int count=4){
        char b[4];
        qToLittleEndian(v,b);
        bytes.append(b,count);
    };
    // Standard mono PCM. No private chunks, transmitted bits or start time.
    word(36+size);
    bytes.append("WAVEfmt ");
    word(16);word(1,2);word(1,2);word(run.config.sampleRate);word(2*run.config.sampleRate);
    word(2,2);word(16,2);bytes.append("data");word(size);
    for (auto v:samples) word(quint16(std::lround(v.real()*32000/peak)),2);
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes)==bytes.size() && file.commit();
}

QString decodeWav(const QString& path,psk::PassbandReceiver preset)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return file.errorString();
    if (file.size()<44 || file.size()>2*1024*1024) return "仅接受 60 秒内的单声道 PCM16 WAV";
    const auto b=file.readAll();
    const auto w=[&](int i){return qFromLittleEndian<quint16>(b.constData()+i);};
    const auto d=[&](int i){return qFromLittleEndian<quint32>(b.constData()+i);};
    if (b.size()<44 || !b.startsWith("RIFF") || b.mid(8,4)!="WAVE" || d(4)!=quint32(b.size()-8)) return "无效或截断的 WAV";
    int fs=0,begin=0,size=0;
    for (int i=12;i+8<=b.size();) {
        const auto n=d(i+4);
        if (n>quint32(b.size()-i-8)) return "WAV 数据块已截断";
        const auto name=b.mid(i,4);
        if (name=="fmt ") {
            if (n<16 || w(i+8)!=1 || w(i+10)!=1 || w(i+20)!=2 || w(i+22)!=16)
                return "需要单声道 PCM16 WAV";
            fs=int(d(i+12));
        } else if (name=="data") {
            begin=i+8;
            size=int(n);
        }
        i+=8+int(n)+(n&1);
    }
    if (std::find(psk::sampleRates.begin(),psk::sampleRates.end(),fs)==psk::sampleRates.end())
        return "采样率须为 8000、6400、4000 或 2000 Hz";
    if (!begin || size<2 || size%2 || size>120*fs) return "请检查 WAV 长度和完整性";
    preset.sampleRate=fs;
    psk::Signal samples(size/2);
    for (int i=0;i<size/2;++i) samples[i]=qFromLittleEndian<qint16>(b.constData()+begin+2*i)/32768.;
    try {
        auto rx=psk::receiveTelegram(preset,std::move(samples));
        const auto& msg=*rx.telegram;
        const QString mod=preset.modulation==psk::Psk::bpsk?"BPSK":preset.modulation==psk::Psk::qpsk?"QPSK":"8PSK";
        auto text=QString("%1 Hz · %2 · %3").arg(fs).arg(mod,status(msg));
        if (preset.mode==psk::SyncMode::closed)
            text+=QString(" · 相关 %1 · 频偏 %2 Hz").arg(rx.sync.pilotCorrelation,0,'f',3).arg(rx.sync.frequencyHz,0,'f',2);
        if (msg.status==psk::TelegramStatus::delivered)
            text+=QString(" · %1 B · %2").arg(msg.payload.size()).arg(payloadText(msg));
        return text;
    } catch (const std::exception& e) {
        return QString::fromUtf8(e.what());
    }
}
} // namespace passband
