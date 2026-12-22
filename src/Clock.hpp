#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <string>

#include "js8/commons.h"

namespace js8decode
{

// Thread-safe UTC clock with configurable millisecond timing offset (drift),
// mirroring JS8Call's DriftingDateTime semantics.
class DriftingClock
{
public:
    DriftingClock() = default;

    explicit DriftingClock(std::int64_t initialDriftMs)
        : m_driftMs(initialDriftMs)
    {}

    std::int64_t driftMs() const
    {
        return m_driftMs.load(std::memory_order_relaxed);
    }

    void setDriftMs(std::int64_t ms)
    {
        m_driftMs.store(ms, std::memory_order_relaxed);
    }

    std::int64_t incrementDriftMs(std::int64_t deltaMs)
    {
        return m_driftMs.fetch_add(deltaMs, std::memory_order_relaxed) + deltaMs;
    }

    std::int64_t nowMs() const
    {
        using namespace std::chrono;
        auto const sysMs = duration_cast<milliseconds>(
            system_clock::now().time_since_epoch()).count();
        return sysMs + driftMs();
    }

    std::int64_t nowSecs() const
    {
        return nowMs() / 1000;
    }

    unsigned int secondInPeriod(unsigned int periodSeconds) const
    {
        std::int64_t const ms = nowMs();
        std::int64_t const modDay = ((ms % 86400000LL) + 86400000LL) % 86400000LL;
        unsigned int const secInDay = static_cast<unsigned int>(modDay / 1000LL);
        return secInDay % periodSeconds;
    }

    unsigned int msInPeriod(unsigned int periodSeconds) const
    {
        std::int64_t const ms = nowMs();
        std::int64_t const periodMs = static_cast<std::int64_t>(periodSeconds) * 1000LL;
        std::int64_t const modDay = ((ms % 86400000LL) + 86400000LL) % 86400000LL;
        return static_cast<unsigned int>(modDay % periodMs);
    }

    static std::tm toUtcTm(std::int64_t epochMs)
    {
        std::time_t secs = static_cast<std::time_t>(epochMs / 1000);
        if (epochMs < 0 && (epochMs % 1000) != 0)
        {
            secs -= 1;
        }
        std::tm result{};
        gmtime_r(&secs, &result);
        return result;
    }

    // Compute JS8Call nutc integer (HHMMSS) shifted by deltaSecs and snapped to period.
    int computeNutc(unsigned int periodSeconds, int deltaSecs = 0) const
    {
        std::int64_t const shiftedMs = nowMs() + static_cast<std::int64_t>(deltaSecs) * 1000LL;
        std::tm const tm = toUtcTm(shiftedMs);
        int const sec = tm.tm_sec - (tm.tm_sec % static_cast<int>(periodSeconds));
        return code_time(tm.tm_hour, tm.tm_min, sec);
    }

    std::string utcDateString() const
    {
        std::tm const tm = toUtcTm(nowMs());
        std::ostringstream oss;
        oss << std::setfill('0')
            << std::setw(4) << (tm.tm_year + 1900) << '-'
            << std::setw(2) << (tm.tm_mon + 1) << '-'
            << std::setw(2) << tm.tm_mday;
        return oss.str();
    }

    static std::string formatUtcIso(std::int64_t epochMs)
    {
        std::tm const tm = toUtcTm(epochMs);
        std::ostringstream oss;
        oss << std::setfill('0')
            << std::setw(4) << (tm.tm_year + 1900) << '-'
            << std::setw(2) << (tm.tm_mon + 1) << '-'
            << std::setw(2) << tm.tm_mday << 'T'
            << std::setw(2) << tm.tm_hour << ':'
            << std::setw(2) << tm.tm_min << ':'
            << std::setw(2) << tm.tm_sec << 'Z';
        return oss.str();
    }

private:
    std::atomic<std::int64_t> m_driftMs{0};
};

} // namespace js8decode
