#pragma once

#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include <windows.h>

namespace Utils {

enum class LogLevel {
    Info,
    Success,
    Warning,
    Error
};

struct LogEntry {
    SYSTEMTIME timestamp{};
    LogLevel level{LogLevel::Info};
    std::wstring message;
};

class Logger {
public:
    using Sink = std::function<void(const LogEntry&)>;

    void AddSink(Sink sink);
    void Log(LogLevel level, std::wstring message);
    void Info(std::wstring message);
    void Success(std::wstring message);
    void Warning(std::wstring message);
    void Error(std::wstring message);

private:
    std::mutex mutex_;
    std::vector<Sink> sinks_;
};

} // namespace Utils

