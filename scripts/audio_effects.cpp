#include "audio_effects.hpp"

#include <QJsonArray>

#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Capture.h>
#include <winrt/Windows.Media.Devices.h>
#include <winrt/Windows.Media.Effects.h>
#include <winrt/Windows.Media.Render.h>

#include <future>

namespace {

using namespace winrt::Windows::Media;
using winrt::Windows::Devices::Enumeration::DeviceInformation;
using Effects::AudioEffectType;

QString errorCode(const winrt::hresult_error& error)
{
    return QStringLiteral("0x%1").arg(quint32(error.code().value), 8, 16, QLatin1Char('0'));
}

template<typename Query>
QJsonObject readEffects(const char* category, const char* processing, const Query& query)
{
    QJsonObject record{{"category", category}, {"processing", processing}};
    try {
        QJsonArray effects;
        bool aec = false;
        for (const auto& effect : query()) {
            const auto type = effect.AudioEffectType();
            QString name;
            switch (type) {
            case AudioEffectType::AcousticEchoCancellation: name = QStringLiteral("AcousticEchoCancellation"); aec = true; break;
            case AudioEffectType::NoiseSuppression: name = QStringLiteral("NoiseSuppression"); break;
            case AudioEffectType::AutomaticGainControl: name = QStringLiteral("AutomaticGainControl"); break;
            case AudioEffectType::VirtualSurround: name = QStringLiteral("VirtualSurround"); break;
            case AudioEffectType::VirtualHeadphones: name = QStringLiteral("VirtualHeadphones"); break;
            default: break;
            }
            effects.append(QJsonObject{{"type", int(type)}, {"name", name}});
        }
        record.insert("effects", effects);
        record.insert("aec_reported", aec);
    } catch (const winrt::hresult_error& error) {
        record.insert("error_hresult", errorCode(error));
    }
    return record;
}

QJsonObject endpoints(bool capture)
{
    QJsonObject result;
    QJsonArray realtek;
    try {
        const auto selector = capture ? Devices::MediaDevice::GetAudioCaptureSelector()
                                      : Devices::MediaDevice::GetAudioRenderSelector();
        for (const auto& endpoint : DeviceInformation::FindAllAsync(selector).get()) {
            const auto name = QString::fromStdWString(std::wstring(endpoint.Name()));
            if (!name.contains(QStringLiteral("Realtek"), Qt::CaseInsensitive)) continue;
            const auto id = endpoint.Id();
            using Effects::AudioEffectsManager;
            QJsonArray chains;
            for (const auto raw : {false, true}) {
                const auto processing = raw ? AudioProcessing::Raw : AudioProcessing::Default;
                const auto* label = raw ? "Raw" : "Default";
                if (capture) {
                    chains.append(readEffects("Other", label, [&] {
                        return AudioEffectsManager::CreateAudioCaptureEffectsManager(id, Capture::MediaCategory::Other, processing)
                            .GetAudioCaptureEffects();
                    }));
                    chains.append(readEffects("Communications", label, [&] {
                        return AudioEffectsManager::CreateAudioCaptureEffectsManager(id, Capture::MediaCategory::Communications, processing)
                            .GetAudioCaptureEffects();
                    }));
                } else {
                    chains.append(readEffects("Media", label, [&] {
                        return AudioEffectsManager::CreateAudioRenderEffectsManager(id, Render::AudioRenderCategory::Media, processing)
                            .GetAudioRenderEffects();
                    }));
                    chains.append(readEffects("Communications", label, [&] {
                        return AudioEffectsManager::CreateAudioRenderEffectsManager(id, Render::AudioRenderCategory::Communications, processing)
                            .GetAudioRenderEffects();
                    }));
                }
            }
            realtek.append(QJsonObject{{"name", name}, {"chains", chains}});
        }
    } catch (const winrt::hresult_error& error) {
        result.insert("error_hresult", errorCode(error));
    }
    result.insert("realtek_endpoints", realtek);
    return result;
}

} // namespace

QJsonObject realtekAudioEffects()
{
    // Use a separate apartment so Qt's audio/COM thread model is unaffected.
    return std::async(std::launch::async, []() -> QJsonObject {
        try {
            winrt::init_apartment();
        } catch (const winrt::hresult_error& error) {
            return {{"error_hresult", errorCode(error)}};
        }
        const auto result = QJsonObject{{"api", "Windows.Media.Effects.AudioEffectsManager"},
            {"scope", "reported chains for endpoint/category/processing; Qt stream mode and acoustic cause unverified"},
            {"capture", endpoints(true)}, {"render", endpoints(false)}};
        winrt::uninit_apartment();
        return result;
    }).get();
}
