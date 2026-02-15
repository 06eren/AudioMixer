#include "Logger.h"

namespace Utils {

void Logger::AddSink(Sink sink)
{
    std::lock_guard<std::mutex> lock(mutex_);
    sinks_.push_back(std::move(sink));
}

void Logger::Log(LogLevel level, std::wstring message)
{
    LogEntry entry;
    GetLocalTime(&entry.timestamp);
    entry.level = level;
    entry.message = std::move(message);

    std::vector<Sink> sinksCopy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        sinksCopy = sinks_;
    }

    for (const auto& sink : sinksCopy) {
        if (sink) {
            sink(entry);
        }
    }
}

void Logger::Info(std::wstring message)
{
    Log(LogLevel::Info, std::move(message));
}

void Logger::Success(std::wstring message)
{
    Log(LogLevel::Success, std::move(message));
}

void Logger::Warning(std::wstring message)
{
    Log(LogLevel::Warning, std::move(message));
}

void Logger::Error(std::wstring message)
{
    Log(LogLevel::Error, std::move(message));
}

} // namespace Utils

