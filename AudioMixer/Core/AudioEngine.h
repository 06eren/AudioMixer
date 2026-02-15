#pragma once

#include <atomic>
#include <array>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <Mmdeviceapi.h>
#include <wrl/client.h>

#include "../Utils/Logger.h"

namespace Core {

enum class EngineState {
    Uninitialized,
    Initialized,
    Running,
    Recovering,
    Stopped,
    Error
};

enum class ChannelMode {
    Stereo = 0,
    Mono = 1
};

enum class ResampleQuality {
    Standard = 0,
    High = 1,
    UltraLow = 2
};

static constexpr size_t kEqBandCount = 10;

struct PlaybackOptions {
    ChannelMode channelMode{ChannelMode::Stereo};
    float gain{1.0f};
    ResampleQuality quality{ResampleQuality::High};
    int targetLatencyMs{12};
    int syncAggressiveness{5}; // 1..10
    bool limiterEnabled{true};
    int limiterStrength{6};    // 1..10
    bool eqEnabled{true};
    std::array<float, kEqBandCount> eqBandDb{};
    bool delayEnabled{false};
    int delayMs{140};       // 10..700
    int delayFeedback{25};  // 0..85
    int delayMix{15};       // 0..70
};

struct AudioDeviceInfo {
    std::wstring id;
    std::wstring friendlyName;
    UINT32 sampleRate{0};
    WORD channels{0};
    bool isDefault{false};
};

class AudioEngine {
public:
    AudioEngine();
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    bool Initialize(std::shared_ptr<Utils::Logger> logger);
    void Shutdown();

    std::vector<AudioDeviceInfo> EnumerateOutputDevices();
    bool SetActiveDeviceIds(std::vector<std::wstring> ids);
    void SetPlaybackOptions(const PlaybackOptions& options);
    PlaybackOptions GetPlaybackOptions() const;
    bool Start();
    void Stop();

    void SetDevicesChangedCallback(std::function<void()> callback);
    EngineState GetState() const;

private:
    class NotificationClient;

    struct StreamContext {
        std::wstring deviceId;
        std::wstring deviceName;
        std::thread worker;
        std::atomic<bool> stopRequested{false};
        std::atomic<double> sourceCursorFrame{0.0};
        double limiterGain{1.0};
        double driftIntegral{0.0};
    };

    struct CaptureContext {
        std::thread worker;
        std::atomic<bool> stopRequested{false};
    };

    class SharedStereoBuffer;

    void CaptureThreadProc(CaptureContext* context);
    void RenderThreadProc(StreamContext* context);
    void SetState(EngineState state);
    void NotifyDevicesChanged();
    void HandleDeviceEvent(const wchar_t* eventName, const wchar_t* deviceId);

    void LogInfo(const std::wstring& message) const;
    void LogSuccess(const std::wstring& message) const;
    void LogWarning(const std::wstring& message) const;
    void LogError(const std::wstring& message) const;

    std::wstring ResolveDeviceName(const std::wstring& deviceId) const;

    mutable std::mutex mutex_;
    std::shared_ptr<Utils::Logger> logger_;
    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator_;
    Microsoft::WRL::ComPtr<NotificationClient> notificationClient_;
    std::function<void()> devicesChangedCallback_;
    std::vector<std::wstring> activeDeviceIds_;
    std::unique_ptr<CaptureContext> captureContext_;
    std::vector<std::unique_ptr<StreamContext>> activeStreams_;
    std::unique_ptr<SharedStereoBuffer> sharedBuffer_;
    std::atomic<int> channelModeValue_{static_cast<int>(ChannelMode::Stereo)};
    std::atomic<float> gainValue_{1.0f};
    std::atomic<int> qualityValue_{static_cast<int>(ResampleQuality::High)};
    std::atomic<int> targetLatencyMsValue_{12};
    std::atomic<int> syncAggressivenessValue_{5};
    std::atomic<int> limiterEnabledValue_{1};
    std::atomic<int> limiterStrengthValue_{6};
    std::atomic<int> eqEnabledValue_{1};
    std::array<std::atomic<int>, kEqBandCount> eqBandDbTenthValue_{};
    std::atomic<int> delayEnabledValue_{0};
    std::atomic<int> delayMsValue_{140};
    std::atomic<int> delayFeedbackValue_{25};
    std::atomic<int> delayMixValue_{15};
    std::wstring currentCaptureDeviceId_;
    std::wstring currentCaptureDeviceName_;
    std::atomic<ULONGLONG> lastDeviceNotifyTick_{0};
    std::mutex captureReadyMutex_;
    std::condition_variable captureReadyCv_;
    bool captureReady_{false};
    std::atomic<EngineState> state_;
};

} // namespace Core
