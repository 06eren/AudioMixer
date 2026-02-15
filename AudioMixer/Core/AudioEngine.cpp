#include "AudioEngine.h"

#include <Audioclient.h>
#include <Functiondiscoverykeys_devpkey.h>
#include <algorithm>
#include <array>
#include <avrt.h>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mmreg.h>
#include <propidl.h>
#include <sstream>

#include <ksmedia.h>

#pragma comment(lib, "Ole32.lib")
#pragma comment(lib, "Avrt.lib")

namespace {

constexpr float kOutLimit = 0.98f;
constexpr std::array<float, Core::kEqBandCount> kEqCentersHz{
    31.0f, 62.0f, 125.0f, 250.0f, 500.0f, 1000.0f, 2000.0f, 4000.0f, 8000.0f, 16000.0f
};

float CubicHermite(float y0, float y1, float y2, float y3, float t)
{
    const float c0 = y1;
    const float c1 = 0.5f * (y2 - y0);
    const float c2 = y0 - (2.5f * y1) + (2.0f * y2) - (0.5f * y3);
    const float c3 = (0.5f * (y3 - y0)) + (1.5f * (y1 - y2));
    return ((c3 * t + c2) * t + c1) * t + c0;
}

std::wstring HrToHex(HRESULT hr)
{
    std::wstringstream ss;
    ss << L"0x" << std::hex << std::uppercase << static_cast<unsigned long>(hr);
    return ss.str();
}

bool IsF32(const WAVEFORMATEX* f)
{
    if (!f) return false;
    if (f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT && f->wBitsPerSample == 32) return true;
    if (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE && f->cbSize >= 22) {
        const auto* e = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(f);
        return (e->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) && (f->wBitsPerSample == 32);
    }
    return false;
}

bool IsS16(const WAVEFORMATEX* f)
{
    if (!f) return false;
    if (f->wFormatTag == WAVE_FORMAT_PCM && f->wBitsPerSample == 16) return true;
    if (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE && f->cbSize >= 22) {
        const auto* e = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(f);
        return (e->SubFormat == KSDATAFORMAT_SUBTYPE_PCM) && (f->wBitsPerSample == 16);
    }
    return false;
}

float Clamp(float v)
{
    if (v > kOutLimit) return kOutLimit;
    if (v < -kOutLimit) return -kOutLimit;
    return v;
}

float SoftLimit(float v, float strength)
{
    const float absV = std::fabs(v);
    if (absV <= 0.90f) {
        return v;
    }

    const float sign = (v >= 0.0f) ? 1.0f : -1.0f;
    const float excess = absV - 0.90f;
    const float compressed = 0.90f + (excess / (1.0f + (excess * strength)));
    return Clamp(sign * compressed);
}

struct BiquadCoefficients {
    float b0{1.0f};
    float b1{0.0f};
    float b2{0.0f};
    float a1{0.0f};
    float a2{0.0f};
};

struct BiquadState {
    float z1{0.0f};
    float z2{0.0f};
};

BiquadCoefficients MakePeakingEq(float sampleRate, float centerHz, float q, float gainDb)
{
    BiquadCoefficients c{};
    if (sampleRate <= 0.0f || centerHz <= 0.0f || q <= 0.0f || centerHz >= (sampleRate * 0.49f) || std::fabs(gainDb) < 0.01f) {
        return c;
    }

    const float w0 = 2.0f * 3.14159265358979323846f * (centerHz / sampleRate);
    const float alpha = std::sin(w0) / (2.0f * q);
    const float a = std::pow(10.0f, gainDb / 40.0f);
    const float cosW0 = std::cos(w0);

    float b0 = 1.0f + (alpha * a);
    float b1 = -2.0f * cosW0;
    float b2 = 1.0f - (alpha * a);
    float a0 = 1.0f + (alpha / a);
    float a1 = -2.0f * cosW0;
    float a2 = 1.0f - (alpha / a);

    if (std::fabs(a0) < 1e-12f) {
        return c;
    }

    const float invA0 = 1.0f / a0;
    c.b0 = b0 * invA0;
    c.b1 = b1 * invA0;
    c.b2 = b2 * invA0;
    c.a1 = a1 * invA0;
    c.a2 = a2 * invA0;
    return c;
}

inline float ProcessBiquad(float x, const BiquadCoefficients& c, BiquadState& s)
{
    const float y = (c.b0 * x) + s.z1;
    s.z1 = (c.b1 * x) - (c.a1 * y) + s.z2;
    s.z2 = (c.b2 * x) - (c.a2 * y);
    return y;
}

std::wstring DeviceName(IMMDevice* device)
{
    if (!device) return {};
    Microsoft::WRL::ComPtr<IPropertyStore> s;
    if (FAILED(device->OpenPropertyStore(STGM_READ, &s))) return {};
    PROPVARIANT v;
    PropVariantInit(&v);
    std::wstring n;
    if (SUCCEEDED(s->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR && v.pwszVal) n = v.pwszVal;
    PropVariantClear(&v);
    return n;
}

} // namespace

namespace Core {

class AudioEngine::SharedStereoBuffer {
public:
    void Reset(UINT32 rate, UINT32 sec)
    {
        if (rate == 0) {
            rate_ = 0;
            cap_ = 0;
            data_.clear();
            write_.store(0, std::memory_order_release);
            return;
        }
        rate_ = rate;
        cap_ = static_cast<uint64_t>(rate) * static_cast<uint64_t>(sec);
        if (cap_ < rate) cap_ = rate;
        data_.assign(static_cast<size_t>(cap_ * 2ULL), 0.0f);
        write_.store(0, std::memory_order_release);
    }

    UINT32 SampleRate() const { return rate_; }
    uint64_t Latest() const { return write_.load(std::memory_order_acquire); }
    uint64_t Earliest(uint64_t latest) const { return (latest > cap_) ? (latest - cap_) : 0; }

    void Push(const float* stereo, UINT32 frames)
    {
        if (!stereo || frames == 0 || cap_ == 0 || data_.empty()) return;
        const uint64_t begin = write_.load(std::memory_order_relaxed);
        for (UINT32 i = 0; i < frames; ++i) {
            const uint64_t r = (begin + i) % cap_;
            const size_t o = static_cast<size_t>(r * 2ULL);
            const size_t in = static_cast<size_t>(i * 2U);
            data_[o] = stereo[in];
            data_[o + 1] = stereo[in + 1];
        }
        write_.store(begin + frames, std::memory_order_release);
    }

    void PushSilence(UINT32 frames)
    {
        if (frames == 0 || cap_ == 0 || data_.empty()) return;
        const uint64_t begin = write_.load(std::memory_order_relaxed);
        for (UINT32 i = 0; i < frames; ++i) {
            const uint64_t r = (begin + i) % cap_;
            const size_t o = static_cast<size_t>(r * 2ULL);
            data_[o] = 0.0f;
            data_[o + 1] = 0.0f;
        }
        write_.store(begin + frames, std::memory_order_release);
    }

    bool Read(double pos, uint64_t latest, float& l, float& r) const
    {
        l = 0.0f;
        r = 0.0f;
        if (cap_ == 0 || data_.empty() || pos < 0.0) return false;
        const uint64_t f0 = static_cast<uint64_t>(pos);
        const uint64_t f1 = f0 + 1ULL;
        const uint64_t e = Earliest(latest);
        if (f0 < e || f1 >= latest) return false;
        const double frac = pos - static_cast<double>(f0);
        float l0 = 0.0f, r0 = 0.0f, l1 = 0.0f, r1 = 0.0f;
        ReadAt(f0, l0, r0);
        ReadAt(f1, l1, r1);
        l = l0 + static_cast<float>((l1 - l0) * frac);
        r = r0 + static_cast<float>((r1 - r0) * frac);
        return true;
    }

    bool ReadCubic(double pos, uint64_t latest, float& l, float& r) const
    {
        l = 0.0f;
        r = 0.0f;
        if (cap_ == 0 || data_.empty() || pos < 0.0) return false;

        const uint64_t i1 = static_cast<uint64_t>(pos);
        const uint64_t i2 = i1 + 1ULL;
        const uint64_t i3 = i1 + 2ULL;
        if (i1 == 0) {
            return Read(pos, latest, l, r);
        }
        const uint64_t i0 = i1 - 1ULL;

        const uint64_t e = Earliest(latest);
        if (i0 < e || i3 >= latest) {
            return Read(pos, latest, l, r);
        }

        const float t = static_cast<float>(pos - static_cast<double>(i1));
        float l0 = 0.0f, r0 = 0.0f;
        float l1 = 0.0f, r1 = 0.0f;
        float l2 = 0.0f, r2 = 0.0f;
        float l3 = 0.0f, r3 = 0.0f;
        ReadAt(i0, l0, r0);
        ReadAt(i1, l1, r1);
        ReadAt(i2, l2, r2);
        ReadAt(i3, l3, r3);

        l = CubicHermite(l0, l1, l2, l3, t);
        r = CubicHermite(r0, r1, r2, r3, t);
        return true;
    }

private:
    void ReadAt(uint64_t f, float& l, float& r) const
    {
        const uint64_t ring = f % cap_;
        const size_t o = static_cast<size_t>(ring * 2ULL);
        l = data_[o];
        r = data_[o + 1];
    }

    std::vector<float> data_;
    UINT32 rate_{0};
    uint64_t cap_{0};
    std::atomic<uint64_t> write_{0};
};

class AudioEngine::NotificationClient final : public IMMNotificationClient {
public:
    explicit NotificationClient(AudioEngine* o) : refs_(1), owner_(o) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (riid == IID_IUnknown || riid == __uuidof(IMMNotificationClient)) {
            *out = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs_)); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG v = static_cast<ULONG>(InterlockedDecrement(&refs_));
        if (v == 0) delete this;
        return v;
    }

    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR id) override
    {
        if (owner_ && flow == eRender && role == eConsole) owner_->HandleDeviceEvent(L"default_changed", id);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR id) override { if (owner_) owner_->HandleDeviceEvent(L"added", id); return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR id) override { if (owner_) owner_->HandleDeviceEvent(L"removed", id); return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR id, DWORD st) override
    {
        if (owner_ && (st == DEVICE_STATE_ACTIVE || st == DEVICE_STATE_UNPLUGGED || st == DEVICE_STATE_NOTPRESENT || st == DEVICE_STATE_DISABLED)) {
            owner_->HandleDeviceEvent((st == DEVICE_STATE_ACTIVE) ? L"active" : L"state_changed", id);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR id, const PROPERTYKEY) override
    {
        UNREFERENCED_PARAMETER(id);
        return S_OK;
    }

private:
    ~NotificationClient() = default;
    LONG refs_;
    AudioEngine* owner_;
};

AudioEngine::AudioEngine()
    : sharedBuffer_(std::make_unique<SharedStereoBuffer>()), state_(EngineState::Uninitialized)
{
}

AudioEngine::~AudioEngine()
{
    Shutdown();
}

bool AudioEngine::Initialize(std::shared_ptr<Utils::Logger> logger)
{
    std::lock_guard<std::mutex> lock(mutex_);
    logger_ = std::move(logger);
    if (enumerator_) return true;

    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator_));
    if (FAILED(hr)) {
        LogError(L"MMDeviceEnumerator create failed: " + HrToHex(hr));
        SetState(EngineState::Error);
        return false;
    }

    notificationClient_.Attach(new NotificationClient(this));
    hr = enumerator_->RegisterEndpointNotificationCallback(notificationClient_.Get());
    if (FAILED(hr)) LogWarning(L"Notification registration failed: " + HrToHex(hr));

    SetState(EngineState::Initialized);
    LogSuccess(L"Audio engine ready.");
    return true;
}

void AudioEngine::Shutdown()
{
    Stop();
    std::lock_guard<std::mutex> lock(mutex_);
    if (enumerator_ && notificationClient_) {
        enumerator_->UnregisterEndpointNotificationCallback(notificationClient_.Get());
    }
    notificationClient_.Reset();
    enumerator_.Reset();
    activeDeviceIds_.clear();
    currentCaptureDeviceId_.clear();
    currentCaptureDeviceName_.clear();
    SetState(EngineState::Uninitialized);
}

std::vector<AudioDeviceInfo> AudioEngine::EnumerateOutputDevices()
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<AudioDeviceInfo> out;
    if (!enumerator_) return out;

    Microsoft::WRL::ComPtr<IMMDeviceCollection> col;
    HRESULT hr = enumerator_->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col);
    if (FAILED(hr)) {
        LogError(L"EnumAudioEndpoints failed: " + HrToHex(hr));
        return out;
    }

    std::wstring defaultId;
    {
        Microsoft::WRL::ComPtr<IMMDevice> d;
        if (SUCCEEDED(enumerator_->GetDefaultAudioEndpoint(eRender, eConsole, &d))) {
            LPWSTR id = nullptr;
            if (SUCCEEDED(d->GetId(&id)) && id) {
                defaultId = id;
                CoTaskMemFree(id);
            }
        }
    }

    UINT n = 0;
    if (FAILED(col->GetCount(&n))) return out;
    out.reserve(n);

    for (UINT i = 0; i < n; ++i) {
        Microsoft::WRL::ComPtr<IMMDevice> d;
        if (FAILED(col->Item(i, &d))) continue;

        AudioDeviceInfo info{};
        LPWSTR id = nullptr;
        if (SUCCEEDED(d->GetId(&id)) && id) {
            info.id = id;
            info.isDefault = (info.id == defaultId);
            CoTaskMemFree(id);
        }

        info.friendlyName = DeviceName(d.Get());

        Microsoft::WRL::ComPtr<IAudioClient> c;
        if (SUCCEEDED(d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(c.GetAddressOf())))) {
            WAVEFORMATEX* f = nullptr;
            if (SUCCEEDED(c->GetMixFormat(&f)) && f) {
                info.sampleRate = f->nSamplesPerSec;
                info.channels = f->nChannels;
                CoTaskMemFree(f);
            }
        }

        if (info.friendlyName.empty()) info.friendlyName = L"Unknown Device";
        out.push_back(std::move(info));
    }

    return out;
}

bool AudioEngine::SetActiveDeviceIds(std::vector<std::wstring> ids)
{
    std::lock_guard<std::mutex> lock(mutex_);
    activeDeviceIds_.clear();
    for (auto& id : ids) if (!id.empty()) activeDeviceIds_.push_back(std::move(id));
    if (activeDeviceIds_.empty()) {
        LogWarning(L"No output device selected.");
        return false;
    }
    return true;
}

void AudioEngine::SetPlaybackOptions(const PlaybackOptions& options)
{
    float g = options.gain;
    if (g < 0.0f) g = 0.0f;
    if (g > 3.5f) g = 3.5f;

    int latencyMs = options.targetLatencyMs;
    if (latencyMs < 2) latencyMs = 2;
    if (latencyMs > 80) latencyMs = 80;

    int syncAggressiveness = options.syncAggressiveness;
    if (syncAggressiveness < 1) syncAggressiveness = 1;
    if (syncAggressiveness > 10) syncAggressiveness = 10;

    int limiterStrength = options.limiterStrength;
    if (limiterStrength < 1) limiterStrength = 1;
    if (limiterStrength > 10) limiterStrength = 10;

    int delayMs = options.delayMs;
    if (delayMs < 10) delayMs = 10;
    if (delayMs > 700) delayMs = 700;

    int delayFeedback = options.delayFeedback;
    if (delayFeedback < 0) delayFeedback = 0;
    if (delayFeedback > 85) delayFeedback = 85;

    int delayMix = options.delayMix;
    if (delayMix < 0) delayMix = 0;
    if (delayMix > 70) delayMix = 70;

    channelModeValue_.store(static_cast<int>(options.channelMode), std::memory_order_release);
    gainValue_.store(g, std::memory_order_release);
    qualityValue_.store(static_cast<int>(options.quality), std::memory_order_release);
    targetLatencyMsValue_.store(latencyMs, std::memory_order_release);
    syncAggressivenessValue_.store(syncAggressiveness, std::memory_order_release);
    limiterEnabledValue_.store(options.limiterEnabled ? 1 : 0, std::memory_order_release);
    limiterStrengthValue_.store(limiterStrength, std::memory_order_release);
    eqEnabledValue_.store(options.eqEnabled ? 1 : 0, std::memory_order_release);
    for (size_t i = 0; i < kEqBandCount; ++i) {
        int dbTenth = static_cast<int>(std::lround(options.eqBandDb[i] * 10.0f));
        if (dbTenth < -120) dbTenth = -120;
        if (dbTenth > 120) dbTenth = 120;
        eqBandDbTenthValue_[i].store(dbTenth, std::memory_order_release);
    }
    delayEnabledValue_.store(options.delayEnabled ? 1 : 0, std::memory_order_release);
    delayMsValue_.store(delayMs, std::memory_order_release);
    delayFeedbackValue_.store(delayFeedback, std::memory_order_release);
    delayMixValue_.store(delayMix, std::memory_order_release);
}

PlaybackOptions AudioEngine::GetPlaybackOptions() const
{
    PlaybackOptions o;
    o.channelMode = static_cast<ChannelMode>(channelModeValue_.load(std::memory_order_acquire));
    o.gain = gainValue_.load(std::memory_order_acquire);
    o.quality = static_cast<ResampleQuality>(qualityValue_.load(std::memory_order_acquire));
    o.targetLatencyMs = targetLatencyMsValue_.load(std::memory_order_acquire);
    o.syncAggressiveness = syncAggressivenessValue_.load(std::memory_order_acquire);
    o.limiterEnabled = limiterEnabledValue_.load(std::memory_order_acquire) != 0;
    o.limiterStrength = limiterStrengthValue_.load(std::memory_order_acquire);
    o.eqEnabled = eqEnabledValue_.load(std::memory_order_acquire) != 0;
    for (size_t i = 0; i < kEqBandCount; ++i) {
        o.eqBandDb[i] = static_cast<float>(eqBandDbTenthValue_[i].load(std::memory_order_acquire)) / 10.0f;
    }
    o.delayEnabled = delayEnabledValue_.load(std::memory_order_acquire) != 0;
    o.delayMs = delayMsValue_.load(std::memory_order_acquire);
    o.delayFeedback = delayFeedbackValue_.load(std::memory_order_acquire);
    o.delayMix = delayMixValue_.load(std::memory_order_acquire);
    return o;
}

bool AudioEngine::Start()
{
    std::vector<std::wstring> selected;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_ == EngineState::Running) return true;
        if (activeDeviceIds_.empty()) {
            LogError(L"Start failed: no output selected.");
            return false;
        }
        selected = activeDeviceIds_;
        activeStreams_.clear();
        currentCaptureDeviceId_.clear();
        currentCaptureDeviceName_.clear();
        captureReady_ = false;
    }

    captureContext_ = std::make_unique<CaptureContext>();
    try {
        captureContext_->worker = std::thread(&AudioEngine::CaptureThreadProc, this, captureContext_.get());
    } catch (...) {
        captureContext_.reset();
        LogError(L"Capture thread start failed.");
        return false;
    }

    {
        std::unique_lock<std::mutex> lk(captureReadyMutex_);
        const bool ok = captureReadyCv_.wait_for(lk, std::chrono::seconds(2), [this]() { return captureReady_; });
        if (!ok) {
            LogError(L"Capture init timeout.");
            Stop();
            return false;
        }
    }

    std::wstring capId;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        capId = currentCaptureDeviceId_;
    }

    std::vector<std::wstring> targets;
    targets.reserve(selected.size());
    for (const auto& id : selected) {
        if (!capId.empty() && id == capId) {
            LogWarning(L"Capture source output skipped to prevent feedback loop.");
            continue;
        }
        targets.push_back(id);
    }

    if (targets.empty()) {
        const auto available = EnumerateOutputDevices();
        for (const auto& d : available) {
            if (!capId.empty() && d.id == capId) {
                continue;
            }
            if (std::find(targets.begin(), targets.end(), d.id) == targets.end()) {
                targets.push_back(d.id);
            }
        }
        if (!targets.empty()) {
            LogWarning(L"Only capture source was selected. Fallback applied: all other active outputs selected.");
        }
    }

    if (targets.empty()) {
        LogError(L"No valid target output. Select at least one output different from default playback device.");
        Stop();
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        const uint64_t latest = sharedBuffer_->Latest();
        const uint64_t srcRate = sharedBuffer_->SampleRate();
        const int latencyMs = targetLatencyMsValue_.load(std::memory_order_acquire);
        const ResampleQuality qualityMode = static_cast<ResampleQuality>(qualityValue_.load(std::memory_order_acquire));
        uint64_t pre = static_cast<uint64_t>((static_cast<uint64_t>(srcRate) * static_cast<uint64_t>(latencyMs)) / 1000ULL);
        if (qualityMode == ResampleQuality::UltraLow) {
            pre = pre / 3;
        }
        if (pre < (srcRate / 500)) {
            pre = srcRate / 500;
        }
        const double startPos = static_cast<double>((latest > pre) ? (latest - pre) : 0);

        for (const auto& id : targets) {
            auto s = std::make_unique<StreamContext>();
            s->deviceId = id;
            s->deviceName = ResolveDeviceName(id);
            s->sourceCursorFrame.store(startPos, std::memory_order_release);
            try {
                s->worker = std::thread(&AudioEngine::RenderThreadProc, this, s.get());
                activeStreams_.push_back(std::move(s));
            } catch (...) {
                LogError(L"Render thread start failed: " + id);
            }
        }
    }

    if (activeStreams_.empty()) {
        LogError(L"No render stream started.");
        Stop();
        return false;
    }

    SetState(EngineState::Running);
    LogSuccess(L"Routing started.");
    return true;
}

void AudioEngine::Stop()
{
    std::vector<std::unique_ptr<StreamContext>> streams;
    std::unique_ptr<CaptureContext> cap;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& s : activeStreams_) s->stopRequested.store(true, std::memory_order_release);
        if (captureContext_) captureContext_->stopRequested.store(true, std::memory_order_release);
        streams.swap(activeStreams_);
        cap.swap(captureContext_);
    }

    for (auto& s : streams) if (s->worker.joinable()) s->worker.join();
    if (cap && cap->worker.joinable()) cap->worker.join();

    {
        std::lock_guard<std::mutex> lk(captureReadyMutex_);
        captureReady_ = false;
    }

    SetState(EngineState::Stopped);
}

void AudioEngine::SetDevicesChangedCallback(std::function<void()> callback)
{
    std::lock_guard<std::mutex> lock(mutex_);
    devicesChangedCallback_ = std::move(callback);
}

EngineState AudioEngine::GetState() const
{
    return state_.load(std::memory_order_acquire);
}

void AudioEngine::CaptureThreadProc(CaptureContext* context)
{
    if (!context) return;

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninit = SUCCEEDED(hr);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
        LogError(L"CoInitializeEx failed (capture): " + HrToHex(hr));
        return;
    }

    DWORD mmcssTaskIndex = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmcssTaskIndex);

    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> en;
    Microsoft::WRL::ComPtr<IMMDevice> dev;
    Microsoft::WRL::ComPtr<IAudioClient> ac;
    Microsoft::WRL::ComPtr<IAudioCaptureClient> cap;
    WAVEFORMATEX* fmt = nullptr;
    WAVEFORMATEX* altFmt = nullptr;
    HANDLE ev = nullptr;
    bool started = false;
    bool ready = false;
    std::vector<float> scratch;

    do {
        hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
        if (FAILED(hr)) { LogError(L"Capture enumerator failed: " + HrToHex(hr)); break; }

        hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
        if (FAILED(hr)) { LogError(L"Default endpoint open failed: " + HrToHex(hr)); break; }

        std::wstring id;
        LPWSTR raw = nullptr;
        if (SUCCEEDED(dev->GetId(&raw)) && raw) {
            id = raw;
            CoTaskMemFree(raw);
        }
        std::wstring name = DeviceName(dev.Get());

        hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(ac.GetAddressOf()));
        if (FAILED(hr)) { LogError(L"Capture activate failed: " + HrToHex(hr)); break; }

        hr = ac->GetMixFormat(&fmt);
        if (FAILED(hr) || !fmt) { LogError(L"Capture format failed: " + HrToHex(hr)); break; }

        // Prefer 48kHz float stereo to reduce cross-device resampling artifacts.
        WAVEFORMATEXTENSIBLE preferred{};
        preferred.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        preferred.Format.nChannels = 2;
        preferred.Format.nSamplesPerSec = 48000;
        preferred.Format.wBitsPerSample = 32;
        preferred.Format.nBlockAlign = static_cast<WORD>((preferred.Format.nChannels * preferred.Format.wBitsPerSample) / 8);
        preferred.Format.nAvgBytesPerSec = preferred.Format.nBlockAlign * preferred.Format.nSamplesPerSec;
        preferred.Format.cbSize = 22;
        preferred.Samples.wValidBitsPerSample = 32;
        preferred.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
        preferred.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;

        WAVEFORMATEX* useFmt = fmt;
        hr = ac->IsFormatSupported(AUDCLNT_SHAREMODE_SHARED, reinterpret_cast<WAVEFORMATEX*>(&preferred), &altFmt);
        if (hr == S_OK) {
            if (altFmt) {
                CoTaskMemFree(altFmt);
                altFmt = nullptr;
            }
            useFmt = reinterpret_cast<WAVEFORMATEX*>(&preferred);
        } else if (hr == S_FALSE && altFmt) {
            useFmt = altFmt;
        } else if (FAILED(hr)) {
            altFmt = nullptr;
        }

        REFERENCE_TIME defaultPeriod = 0;
        REFERENCE_TIME minPeriod = 0;
        ac->GetDevicePeriod(&defaultPeriod, &minPeriod);
        int latencyMsHint = targetLatencyMsValue_.load(std::memory_order_acquire);
        int captureMs = std::clamp((latencyMsHint + 1) / 2, 2, 12);
        REFERENCE_TIME desiredBuffer = static_cast<REFERENCE_TIME>(captureMs) * 10000;
        if (minPeriod > 0 && desiredBuffer < minPeriod) {
            desiredBuffer = minPeriod;
        }

        hr = ac->Initialize(
            AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_NOPERSIST,
            desiredBuffer,
            0,
            useFmt,
            nullptr);
        if (FAILED(hr)) {
            hr = ac->Initialize(
                AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_NOPERSIST,
                0,
                0,
                useFmt,
                nullptr);
        }
        if (FAILED(hr)) { LogError(L"Capture initialize failed: " + HrToHex(hr)); break; }

        if (useFmt != fmt && useFmt != reinterpret_cast<WAVEFORMATEX*>(&preferred)) {
            CoTaskMemFree(fmt);
            fmt = altFmt;
            altFmt = nullptr;
        } else if (useFmt == reinterpret_cast<WAVEFORMATEX*>(&preferred)) {
            CoTaskMemFree(fmt);
            fmt = nullptr;
            const size_t bytes = sizeof(WAVEFORMATEXTENSIBLE);
            fmt = static_cast<WAVEFORMATEX*>(CoTaskMemAlloc(bytes));
            if (!fmt) {
                LogError(L"Capture format allocation failed.");
                break;
            }
            memcpy(fmt, &preferred, bytes);
        }

        hr = ac->GetService(IID_PPV_ARGS(&cap));
        if (FAILED(hr)) { LogError(L"Capture service failed: " + HrToHex(hr)); break; }

        ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!ev) { LogError(L"Capture event create failed."); break; }

        hr = ac->SetEventHandle(ev);
        if (FAILED(hr)) { LogError(L"Capture set event failed: " + HrToHex(hr)); break; }

        sharedBuffer_->Reset(fmt->nSamplesPerSec, 6);
        {
            std::lock_guard<std::mutex> lk(captureReadyMutex_);
            captureReady_ = true;
            ready = true;
        }
        {
            std::lock_guard<std::mutex> lk(mutex_);
            currentCaptureDeviceId_ = id;
            currentCaptureDeviceName_ = name.empty() ? L"Default Render Device" : name;
        }
        captureReadyCv_.notify_all();

        hr = ac->Start();
        if (FAILED(hr)) { LogError(L"Capture start failed: " + HrToHex(hr)); break; }
        started = true;

        while (!context->stopRequested.load(std::memory_order_acquire)) {
            const DWORD wr = WaitForSingleObject(ev, 100);
            if (wr == WAIT_TIMEOUT) continue;
            if (wr != WAIT_OBJECT_0) break;

            UINT32 packets = 0;
            hr = cap->GetNextPacketSize(&packets);
            if (FAILED(hr)) break;

            while (packets > 0) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                hr = cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
                if (FAILED(hr)) break;

                if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) || !data) {
                    sharedBuffer_->PushSilence(frames);
                } else if (IsF32(fmt)) {
                    scratch.resize(static_cast<size_t>(frames) * 2ULL);
                    const float* in = reinterpret_cast<const float*>(data);
                    const UINT32 ch = (fmt->nChannels > 0) ? fmt->nChannels : 1;
                    for (UINT32 f = 0; f < frames; ++f) {
                        const size_t b = static_cast<size_t>(f * ch);
                        const float l = in[b];
                        const float r = (ch > 1) ? in[b + 1] : l;
                        scratch[static_cast<size_t>(f * 2U)] = l;
                        scratch[static_cast<size_t>(f * 2U) + 1] = r;
                    }
                    sharedBuffer_->Push(scratch.data(), frames);
                } else if (IsS16(fmt)) {
                    scratch.resize(static_cast<size_t>(frames) * 2ULL);
                    const int16_t* in = reinterpret_cast<const int16_t*>(data);
                    const UINT32 ch = (fmt->nChannels > 0) ? fmt->nChannels : 1;
                    for (UINT32 f = 0; f < frames; ++f) {
                        const size_t b = static_cast<size_t>(f * ch);
                        const float l = static_cast<float>(in[b]) / 32768.0f;
                        const float r = (ch > 1) ? static_cast<float>(in[b + 1]) / 32768.0f : l;
                        scratch[static_cast<size_t>(f * 2U)] = l;
                        scratch[static_cast<size_t>(f * 2U) + 1] = r;
                    }
                    sharedBuffer_->Push(scratch.data(), frames);
                } else {
                    sharedBuffer_->PushSilence(frames);
                }

                cap->ReleaseBuffer(frames);
                hr = cap->GetNextPacketSize(&packets);
                if (FAILED(hr)) packets = 0;
            }
        }
    } while (false);

    if (!ready) {
        std::lock_guard<std::mutex> lk(captureReadyMutex_);
        captureReady_ = false;
        captureReadyCv_.notify_all();
    }

    if (started && ac) ac->Stop();
    if (ev) CloseHandle(ev);
    if (altFmt) CoTaskMemFree(altFmt);
    if (fmt) CoTaskMemFree(fmt);
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    if (uninit) CoUninitialize();
}

void AudioEngine::RenderThreadProc(StreamContext* context)
{
    if (!context) return;

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninit = SUCCEEDED(hr);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
        LogError(L"CoInitializeEx failed (render): " + HrToHex(hr));
        return;
    }

    DWORD mmcssTaskIndex = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmcssTaskIndex);

    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> en;
    Microsoft::WRL::ComPtr<IMMDevice> dev;
    Microsoft::WRL::ComPtr<IAudioClient> ac;
    Microsoft::WRL::ComPtr<IAudioRenderClient> rc;
    WAVEFORMATEX* fmt = nullptr;
    HANDLE ev = nullptr;
    bool started = false;
    std::array<BiquadCoefficients, kEqBandCount> eqCoefficients{};
    std::array<BiquadState, kEqBandCount> eqStateL{};
    std::array<BiquadState, kEqBandCount> eqStateR{};
    std::array<int, kEqBandCount> eqBandCache{};
    bool eqCacheValid = false;
    bool eqEnabledCache = false;
    UINT32 eqRateCache = 0;
    std::vector<float> delayBuffer;
    UINT32 delayBufferFrames = 0;
    uint64_t delayWriteFrame = 0;
    UINT32 delayRateCache = 0;

    do {
        hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
        if (FAILED(hr)) break;
        hr = en->GetDevice(context->deviceId.c_str(), &dev);
        if (FAILED(hr)) break;
        hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(ac.GetAddressOf()));
        if (FAILED(hr)) break;
        hr = ac->GetMixFormat(&fmt);
        if (FAILED(hr) || !fmt) break;

        REFERENCE_TIME defaultPeriod = 0;
        REFERENCE_TIME minPeriod = 0;
        ac->GetDevicePeriod(&defaultPeriod, &minPeriod);
        int latencyMsHint = targetLatencyMsValue_.load(std::memory_order_acquire);
        int renderMs = std::clamp((latencyMsHint + 1) / 2, 2, 12);
        REFERENCE_TIME desiredBuffer = static_cast<REFERENCE_TIME>(renderMs) * 10000;
        if (minPeriod > 0 && desiredBuffer < minPeriod) {
            desiredBuffer = minPeriod;
        }

        hr = ac->Initialize(
            AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_NOPERSIST,
            desiredBuffer,
            0,
            fmt,
            nullptr);
        if (FAILED(hr)) {
            hr = ac->Initialize(
                AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_NOPERSIST,
                0,
                0,
                fmt,
                nullptr);
        }
        if (FAILED(hr)) break;

        UINT32 outBuf = 0;
        hr = ac->GetBufferSize(&outBuf);
        if (FAILED(hr) || outBuf == 0) break;

        hr = ac->GetService(IID_PPV_ARGS(&rc));
        if (FAILED(hr)) break;

        ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!ev) break;
        hr = ac->SetEventHandle(ev);
        if (FAILED(hr)) break;

        auto fill = [&](BYTE* dst, UINT32 frames) {
            if (!dst || frames == 0) return;
            const bool outF32 = IsF32(fmt);
            const bool outS16 = IsS16(fmt);
            if (!outF32 && !outS16) {
                memset(dst, 0, static_cast<size_t>(frames) * fmt->nBlockAlign);
                return;
            }

            const UINT32 outCh = (fmt->nChannels > 0) ? fmt->nChannels : 1;
            const UINT32 srcRate = sharedBuffer_->SampleRate();
            const UINT32 outRate = fmt->nSamplesPerSec;
            if (srcRate == 0 || outRate == 0) {
                memset(dst, 0, static_cast<size_t>(frames) * fmt->nBlockAlign);
                return;
            }

            const uint64_t latest = sharedBuffer_->Latest();
            const uint64_t earliest = sharedBuffer_->Earliest(latest);
            const int latencyMs = targetLatencyMsValue_.load(std::memory_order_acquire);
            const ResampleQuality qualityMode = static_cast<ResampleQuality>(qualityValue_.load(std::memory_order_acquire));
            const bool highQuality = qualityMode == ResampleQuality::High;
            const bool ultraLow = qualityMode == ResampleQuality::UltraLow;
            const bool useCubic = highQuality;

            const double outputBufferInSourceFrames = (static_cast<double>(outBuf) * static_cast<double>(srcRate)) / static_cast<double>(outRate);
            const uint64_t lagMinBase = std::max<uint64_t>(1ULL, srcRate / 1000ULL);
            const double lagBufferFactor = ultraLow ? 0.25 : 0.35;
            const uint64_t lagMinFromBuffer = static_cast<uint64_t>(outputBufferInSourceFrames * lagBufferFactor);
            const uint64_t lagFloor = std::max(lagMinBase, lagMinFromBuffer);
            const uint64_t lagCeil = std::max<uint64_t>(lagFloor + 1ULL, srcRate / 8ULL);
            uint64_t lag = std::clamp(
                static_cast<uint64_t>((static_cast<uint64_t>(srcRate) * static_cast<uint64_t>(latencyMs)) / 1000ULL),
                lagFloor,
                lagCeil);
            if (ultraLow) {
                lag = std::max<uint64_t>(lagFloor, (lag * 75ULL) / 100ULL);
            }

            double cur = context->sourceCursorFrame.load(std::memory_order_acquire);
            if (cur < static_cast<double>(earliest) || cur > static_cast<double>(latest)) {
                const uint64_t aligned = (latest > lag) ? (latest - lag) : 0;
                cur = static_cast<double>(aligned);
            }

            const double baseStep = static_cast<double>(srcRate) / static_cast<double>(outRate);
            const double latencyNow = static_cast<double>(latest) - cur;
            const double targetLatency = static_cast<double>(lag);
            const int syncAgg = syncAggressivenessValue_.load(std::memory_order_acquire);
            const bool limiterEnabled = limiterEnabledValue_.load(std::memory_order_acquire) != 0;
            const int limiterStrength = limiterStrengthValue_.load(std::memory_order_acquire);
            const float limiterK = 2.5f + (static_cast<float>(limiterStrength) * 1.35f);
            const bool eqEnabled = eqEnabledValue_.load(std::memory_order_acquire) != 0;
            const bool delayEnabled = delayEnabledValue_.load(std::memory_order_acquire) != 0;
            const int delayMs = delayMsValue_.load(std::memory_order_acquire);
            const int delayFeedbackPercent = delayFeedbackValue_.load(std::memory_order_acquire);
            const int delayMixPercent = delayMixValue_.load(std::memory_order_acquire);

            std::array<int, kEqBandCount> eqBandsNow{};
            for (size_t b = 0; b < kEqBandCount; ++b) {
                eqBandsNow[b] = eqBandDbTenthValue_[b].load(std::memory_order_acquire);
            }

            bool eqNeedsRefresh = (!eqCacheValid) || (eqRateCache != outRate) || (eqEnabledCache != eqEnabled);
            if (!eqNeedsRefresh) {
                for (size_t b = 0; b < kEqBandCount; ++b) {
                    if (eqBandCache[b] != eqBandsNow[b]) {
                        eqNeedsRefresh = true;
                        break;
                    }
                }
            }
            if (eqNeedsRefresh) {
                for (size_t b = 0; b < kEqBandCount; ++b) {
                    const float gainDb = eqEnabled ? (static_cast<float>(eqBandsNow[b]) * 0.1f) : 0.0f;
                    eqCoefficients[b] = MakePeakingEq(static_cast<float>(outRate), kEqCentersHz[b], 1.05f, gainDb);
                    eqBandCache[b] = eqBandsNow[b];
                }
                eqCacheValid = true;
                eqEnabledCache = eqEnabled;
                eqRateCache = outRate;
            }

            if (delayRateCache != outRate || delayBufferFrames == 0) {
                delayRateCache = outRate;
                delayBufferFrames = std::max<UINT32>(2048U, outRate * 2U);
                delayBuffer.assign(static_cast<size_t>(delayBufferFrames) * 2ULL, 0.0f);
                delayWriteFrame = 0;
            }
            const UINT32 delayFrames = std::clamp(
                static_cast<UINT32>((static_cast<uint64_t>(outRate) * static_cast<uint64_t>(std::max(10, delayMs))) / 1000ULL),
                1U,
                (delayBufferFrames > 1U) ? (delayBufferFrames - 1U) : 1U);
            const float delayFeedback = static_cast<float>(std::clamp(delayFeedbackPercent, 0, 85)) / 100.0f;
            const float delayMix = static_cast<float>(std::clamp(delayMixPercent, 0, 70)) / 100.0f;

            if (latencyNow > (targetLatency * 1.40)) {
                cur = static_cast<double>((latest > lag) ? (latest - lag) : 0);
            }

            double correction = 0.0;
            if (targetLatency > 1.0) {
                const double error = latencyNow - targetLatency;
                const double syncScale = 1.0 + (static_cast<double>(syncAgg - 5) * 0.22);
                if (error > 0.0) {
                    const double divisor = ultraLow ? 2.1 : (highQuality ? 3.0 : 2.5);
                    const double maxCatchup = ultraLow ? 0.18 : (highQuality ? 0.11 : 0.14);
                    correction = std::clamp((error / (targetLatency * divisor)) * syncScale, 0.0, maxCatchup);
                } else {
                    const double divisor = ultraLow ? 7.0 : (highQuality ? 10.5 : 8.5);
                    const double maxSlowdown = ultraLow ? -0.030 : (highQuality ? -0.014 : -0.020);
                    correction = std::clamp((error / (targetLatency * divisor)) * syncScale, maxSlowdown, 0.0);
                }
            }
            const double step = baseStep * (1.0 + correction);
            const float gain = gainValue_.load(std::memory_order_acquire);
            const ChannelMode mode = static_cast<ChannelMode>(channelModeValue_.load(std::memory_order_acquire));

            if (outF32) {
                auto* o = reinterpret_cast<float*>(dst);
                for (UINT32 i = 0; i < frames; ++i) {
                    float l = 0.0f, r = 0.0f;
                    const bool ok = useCubic
                        ? sharedBuffer_->ReadCubic(cur, latest, l, r)
                        : sharedBuffer_->Read(cur, latest, l, r);
                    if (!ok) l = r = 0.0f;
                    const float m = (l + r) * 0.5f;
                    float L = (mode == ChannelMode::Mono) ? m : l;
                    float R = (mode == ChannelMode::Mono) ? m : r;

                    if (eqEnabled) {
                        for (size_t b = 0; b < kEqBandCount; ++b) {
                            L = ProcessBiquad(L, eqCoefficients[b], eqStateL[b]);
                            R = ProcessBiquad(R, eqCoefficients[b], eqStateR[b]);
                        }
                    }

                    if (delayEnabled && delayBufferFrames > 1U) {
                        const uint64_t writeIndex = delayWriteFrame % delayBufferFrames;
                        const uint64_t readIndex = (writeIndex + delayBufferFrames - delayFrames) % delayBufferFrames;
                        const size_t writeOffset = static_cast<size_t>(writeIndex * 2ULL);
                        const size_t readOffset = static_cast<size_t>(readIndex * 2ULL);
                        const float delayedL = delayBuffer[readOffset];
                        const float delayedR = delayBuffer[readOffset + 1U];
                        const float mixedL = L + ((delayedL - L) * delayMix);
                        const float mixedR = R + ((delayedR - R) * delayMix);
                        delayBuffer[writeOffset] = Clamp(L + (delayedL * delayFeedback));
                        delayBuffer[writeOffset + 1U] = Clamp(R + (delayedR * delayFeedback));
                        delayWriteFrame++;
                        L = mixedL;
                        R = mixedR;
                    }

                    if (limiterEnabled) {
                        L = SoftLimit(L * gain, limiterK);
                        R = SoftLimit(R * gain, limiterK);
                    } else {
                        L = Clamp(L * gain);
                        R = Clamp(R * gain);
                    }
                    const float monoOut = (L + R) * 0.5f;

                    if (outCh == 1) {
                        *o++ = monoOut;
                    } else {
                        *o++ = L;
                        *o++ = R;
                        for (UINT32 c = 2; c < outCh; ++c) {
                            *o++ = (mode == ChannelMode::Mono) ? monoOut : 0.0f;
                        }
                    }
                    cur += step;
                }
            } else {
                auto* o = reinterpret_cast<int16_t*>(dst);
                for (UINT32 i = 0; i < frames; ++i) {
                    float l = 0.0f, r = 0.0f;
                    const bool ok = useCubic
                        ? sharedBuffer_->ReadCubic(cur, latest, l, r)
                        : sharedBuffer_->Read(cur, latest, l, r);
                    if (!ok) l = r = 0.0f;
                    const float m = (l + r) * 0.5f;
                    float L = (mode == ChannelMode::Mono) ? m : l;
                    float R = (mode == ChannelMode::Mono) ? m : r;

                    if (eqEnabled) {
                        for (size_t b = 0; b < kEqBandCount; ++b) {
                            L = ProcessBiquad(L, eqCoefficients[b], eqStateL[b]);
                            R = ProcessBiquad(R, eqCoefficients[b], eqStateR[b]);
                        }
                    }

                    if (delayEnabled && delayBufferFrames > 1U) {
                        const uint64_t writeIndex = delayWriteFrame % delayBufferFrames;
                        const uint64_t readIndex = (writeIndex + delayBufferFrames - delayFrames) % delayBufferFrames;
                        const size_t writeOffset = static_cast<size_t>(writeIndex * 2ULL);
                        const size_t readOffset = static_cast<size_t>(readIndex * 2ULL);
                        const float delayedL = delayBuffer[readOffset];
                        const float delayedR = delayBuffer[readOffset + 1U];
                        const float mixedL = L + ((delayedL - L) * delayMix);
                        const float mixedR = R + ((delayedR - R) * delayMix);
                        delayBuffer[writeOffset] = Clamp(L + (delayedL * delayFeedback));
                        delayBuffer[writeOffset + 1U] = Clamp(R + (delayedR * delayFeedback));
                        delayWriteFrame++;
                        L = mixedL;
                        R = mixedR;
                    }

                    if (limiterEnabled) {
                        L = SoftLimit(L * gain, limiterK);
                        R = SoftLimit(R * gain, limiterK);
                    } else {
                        L = Clamp(L * gain);
                        R = Clamp(R * gain);
                    }
                    const float monoOut = (L + R) * 0.5f;

                    if (outCh == 1) {
                        *o++ = static_cast<int16_t>(monoOut * 32767.0f);
                    } else {
                        *o++ = static_cast<int16_t>(L * 32767.0f);
                        *o++ = static_cast<int16_t>(R * 32767.0f);
                        for (UINT32 c = 2; c < outCh; ++c) {
                            *o++ = static_cast<int16_t>(((mode == ChannelMode::Mono) ? monoOut : 0.0f) * 32767.0f);
                        }
                    }
                    cur += step;
                }
            }

            context->sourceCursorFrame.store(cur, std::memory_order_release);
        };

        {
            BYTE* d = nullptr;
            const UINT32 initialFrames = std::max<UINT32>(1U, outBuf / 2U);
            if (SUCCEEDED(rc->GetBuffer(initialFrames, &d))) {
                fill(d, initialFrames);
                rc->ReleaseBuffer(initialFrames, 0);
            }
        }

        hr = ac->Start();
        if (FAILED(hr)) break;
        started = true;

        while (!context->stopRequested.load(std::memory_order_acquire)) {
            const DWORD wr = WaitForSingleObject(ev, 100);
            if (wr == WAIT_TIMEOUT) continue;
            if (wr != WAIT_OBJECT_0) break;

            UINT32 pad = 0;
            hr = ac->GetCurrentPadding(&pad);
            if (FAILED(hr)) break;
            const UINT32 n = (outBuf > pad) ? (outBuf - pad) : 0;
            if (n == 0) continue;

            BYTE* d = nullptr;
            hr = rc->GetBuffer(n, &d);
            if (FAILED(hr)) break;
            fill(d, n);
            hr = rc->ReleaseBuffer(n, 0);
            if (FAILED(hr)) break;
        }
    } while (false);

    if (started && ac) ac->Stop();
    if (ev) CloseHandle(ev);
    if (fmt) CoTaskMemFree(fmt);
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    if (uninit) CoUninitialize();
}

void AudioEngine::SetState(EngineState s)
{
    state_.store(s, std::memory_order_release);
}

void AudioEngine::NotifyDevicesChanged()
{
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cb = devicesChangedCallback_;
    }
    if (cb) cb();
}

void AudioEngine::HandleDeviceEvent(const wchar_t* eventName, const wchar_t* deviceId)
{
    const ULONGLONG now = GetTickCount64();
    const ULONGLONG previous = lastDeviceNotifyTick_.load(std::memory_order_acquire);
    if (previous != 0 && (now - previous) < 1200) {
        return;
    }
    lastDeviceNotifyTick_.store(now, std::memory_order_release);

    std::wstring id = deviceId ? deviceId : L"(null)";
    LogInfo(L"Device graph change [" + std::wstring(eventName ? eventName : L"unknown") + L"]: " + id);
    NotifyDevicesChanged();
}

void AudioEngine::LogInfo(const std::wstring& m) const { if (logger_) logger_->Info(m); }
void AudioEngine::LogSuccess(const std::wstring& m) const { if (logger_) logger_->Success(m); }
void AudioEngine::LogWarning(const std::wstring& m) const { if (logger_) logger_->Warning(m); }
void AudioEngine::LogError(const std::wstring& m) const { if (logger_) logger_->Error(m); }

std::wstring AudioEngine::ResolveDeviceName(const std::wstring& id) const
{
    if (!enumerator_ || id.empty()) return {};
    Microsoft::WRL::ComPtr<IMMDevice> d;
    if (FAILED(enumerator_->GetDevice(id.c_str(), &d))) return {};
    std::wstring n = DeviceName(d.Get());
    return n.empty() ? L"Unknown Device" : n;
}

} // namespace Core
