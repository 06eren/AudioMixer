#pragma once

#include <array>
#include <memory>
#include <string>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "../Core/AudioEngine.h"
#include "../Utils/Logger.h"

namespace UI {

class MainWindow {
public:
    explicit MainWindow(HINSTANCE instance);
    ~MainWindow();

    bool CreateAndShow(int commandShow);

private:
    static LRESULT CALLBACK StaticWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT WindowProc(UINT message, WPARAM wParam, LPARAM lParam);

    bool OnCreate();
    void OnDestroy();
    void OnResize(int width, int height);
    void OnCommand(WORD commandId, WORD notifyCode);
    void OnHScroll(HWND control);

    void RefreshDeviceList();
    std::vector<std::wstring> GetSelectedDeviceIds() const;
    void StartEngine();
    void StopEngine();
    void ApplyPlaybackOptionsFromUi();

    void AppendLog(const Utils::LogEntry& entry);
    void UpdateStatusText(const std::wstring& status);
    void UpdateButtons();

    HINSTANCE instance_;
    HWND hwnd_{nullptr};

    HWND statusLabel_{nullptr};
    HWND modeLabel_{nullptr};
    HWND modeCombo_{nullptr};
    HWND qualityLabel_{nullptr};
    HWND qualityCombo_{nullptr};
    HWND syncLabel_{nullptr};
    HWND syncSlider_{nullptr};
    HWND limiterCheck_{nullptr};
    HWND limiterLabel_{nullptr};
    HWND limiterSlider_{nullptr};
    HWND eqEnableCheck_{nullptr};
    std::array<HWND, Core::kEqBandCount> eqLabels_{};
    std::array<HWND, Core::kEqBandCount> eqSliders_{};
    HWND delayEnableCheck_{nullptr};
    HWND delayTimeLabel_{nullptr};
    HWND delayTimeSlider_{nullptr};
    HWND delayFeedbackLabel_{nullptr};
    HWND delayFeedbackSlider_{nullptr};
    HWND delayMixLabel_{nullptr};
    HWND delayMixSlider_{nullptr};
    HWND gainLabel_{nullptr};
    HWND gainSlider_{nullptr};
    HWND latencyLabel_{nullptr};
    HWND latencySlider_{nullptr};
    HWND autoRefreshCheck_{nullptr};
    HWND devicesList_{nullptr};
    HWND startButton_{nullptr};
    HWND stopButton_{nullptr};
    HWND refreshButton_{nullptr};
    HWND logEdit_{nullptr};

    HFONT uiFont_{nullptr};
    HBRUSH backgroundBrush_{nullptr};
    HBRUSH surfaceBrush_{nullptr};

    std::shared_ptr<Utils::Logger> logger_;
    Core::AudioEngine engine_;
    std::vector<Core::AudioDeviceInfo> devices_;
    bool isRunning_{false};
    bool autoRefreshEnabled_{false};

    static constexpr UINT kMessageAppendLog = WM_APP + 1;
    static constexpr UINT kMessageDeviceGraphChanged = WM_APP + 2;
};

} // namespace UI
