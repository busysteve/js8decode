#include "DecoderSession.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>

#include "Formatter.hpp"
#include "js8/JS8Submode.hpp"
#include "js8/decodedtext.h"
#include "js8/varicode.h"

namespace js8decode
{

namespace
{

char submodeToChar(int submode)
{
    switch (submode)
    {
        case Varicode::JS8CallNormal: return 'A';
        case Varicode::JS8CallFast:   return 'B';
        case Varicode::JS8CallTurbo:  return 'C';
        case Varicode::JS8CallSlow:   return 'E';
        case Varicode::JS8CallUltra:  return 'I';
        default:                      return '?';
    }
}

std::int64_t wallNowMs()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(
        system_clock::now().time_since_epoch()).count();
}

} // namespace

DecoderSession::DecoderSession(Options const & opts)
    : m_opts(opts)
    , m_clock(opts.timeOffsetMs)
{
    if (m_opts.submodes.empty())
    {
        m_opts.submodes = {
            Varicode::JS8CallNormal,
            Varicode::JS8CallFast,
            Varicode::JS8CallTurbo,
            Varicode::JS8CallSlow
        };
    }

    m_autoSyncActive = m_opts.autoSync;
    m_autoSyncDecodesRemaining = m_opts.autoSyncStopAfter;
    if (m_autoSyncActive && m_opts.autoSyncTimeoutSec > 0)
    {
        m_autoSyncDeadlineMs = wallNowMs() + static_cast<std::int64_t>(m_opts.autoSyncTimeoutSec) * 1000LL;
    }
}

DecoderSession::~DecoderSession()
{
    requestStop();
    if (m_workerThread.joinable())
    {
        m_workerThread.join();
    }
}

void DecoderSession::requestStop()
{
    m_stopRequested.store(true, std::memory_order_release);
    m_workerCv.notify_all();
}

int DecoderSession::submodeBit(int submode)
{
    switch (submode)
    {
        case Varicode::JS8CallNormal: return 1 << 0;
        case Varicode::JS8CallFast:   return 1 << 1;
        case Varicode::JS8CallTurbo:  return 1 << 2;
        case Varicode::JS8CallSlow:   return 1 << 3;
        case Varicode::JS8CallUltra:  return 1 << 4;
        default:                      return 0;
    }
}

bool DecoderSession::isAutoSyncActive() const
{
    if (!m_autoSyncActive)
    {
        return false;
    }
    if (m_opts.autoSyncStopAfter > 0 && m_autoSyncDecodesRemaining <= 0)
    {
        return false;
    }
    if (m_autoSyncDeadlineMs > 0 && wallNowMs() >= m_autoSyncDeadlineMs)
    {
        return false;
    }
    return true;
}

void DecoderSession::initRingBufferLocked()
{
    std::memset(&m_ringData, 0, sizeof(m_ringData));
    unsigned int const msInMin = m_clock.msInPeriod(JS8_NTMAX);
    int const kin = std::min(
        static_cast<int>((static_cast<std::uint64_t>(msInMin) * JS8_RX_SAMPLE_RATE) / 1000ULL),
        JS8_RX_SAMPLE_SIZE - 1);
    m_ringData.params.kin = kin;
    m_lastSecondInMinute = m_clock.secondInPeriod(JS8_NTMAX);
    m_lastDecodeStart.clear();
    m_lastCompletedCycle.clear();
    m_decodeQueue.clear();
}

void DecoderSession::appendSamplesLocked(std::int16_t const * samples, std::size_t count)
{
    unsigned int const ns = m_clock.secondInPeriod(JS8_NTMAX);
    if (ns < m_lastSecondInMinute)
    {
        // Wrapped around the 60-second minute boundary
        m_ringData.params.kin = 0;
    }
    m_lastSecondInMinute = ns;

    int kin = m_ringData.params.kin;
    for (std::size_t i = 0; i < count; ++i)
    {
        if (kin < 0 || kin >= JS8_RX_SAMPLE_SIZE)
        {
            kin = 0;
        }
        m_ringData.d2[kin++] = samples[i];
    }
    if (kin >= JS8_RX_SAMPLE_SIZE)
    {
        kin = 0;
    }
    m_ringData.params.kin = kin;
}

void DecoderSession::applyDriftLocked(std::int64_t newDriftMs)
{
    std::int64_t const prevDrift = m_clock.driftMs();
    if (newDriftMs == prevDrift)
    {
        return;
    }

    int const prevKin = m_ringData.params.kin;
    m_clock.setDriftMs(newDriftMs);

    unsigned int const msInMin = m_clock.msInPeriod(JS8_NTMAX);
    int const newKin = std::min(
        static_cast<int>((static_cast<std::uint64_t>(msInMin) * JS8_RX_SAMPLE_RATE) / 1000ULL),
        JS8_RX_SAMPLE_SIZE - 1);

    int const delta = newKin - prevKin;
    if (delta < 0)
    {
        std::rotate(std::begin(m_ringData.d2),
                    std::begin(m_ringData.d2) - delta,
                    std::end(m_ringData.d2));
    }
    else if (delta > 0)
    {
        std::rotate(std::rbegin(m_ringData.d2),
                    std::rbegin(m_ringData.d2) + delta,
                    std::rend(m_ringData.d2));
    }

    m_ringData.params.kin = newKin;
    m_lastSecondInMinute = m_clock.secondInPeriod(JS8_NTMAX);

    // Adjust lastDecodeStart markers so sliding scheduler stays continuous
    for (auto & [submode, lastStart] : m_lastDecodeStart)
    {
        lastStart = (lastStart + delta) % JS8_RX_SAMPLE_SIZE;
        if (lastStart < 0) lastStart += JS8_RX_SAMPLE_SIZE;
    }

    if (!m_opts.quiet)
    {
        std::fprintf(stderr,
                     "[auto-sync] timing offset adjusted: %+lld ms -> %+lld ms (delta %+lld ms)\n",
                     static_cast<long long>(prevDrift),
                     static_cast<long long>(newDriftMs),
                     static_cast<long long>(newDriftMs - prevDrift));
        std::fflush(stderr);
    }
}

bool DecoderSession::enqueueReadyDecodesLocked(int k)
{
    constexpr int maxSamples = JS8_RX_SAMPLE_SIZE;
    constexpr int oneSecondSamples = JS8_RX_SAMPLE_RATE;

    bool const slidingAll = (m_opts.timingMode == TimingMode::Sliding) || isAutoSyncActive();
    int decodesQueued = 0;

    for (int submode : m_opts.submodes)
    {
        int const cycle = JS8::Submode::computeCycleForDecode(submode, k);
        int const cycleFrames = static_cast<int>(JS8::Submode::framesPerCycle(submode));
        int const cycleFramesNeeded = static_cast<int>(JS8::Submode::framesForSymbols(submode));

        int cycleFramesReady = k - (cycle * cycleFrames);
        if (cycleFramesReady < 0)
        {
            cycleFramesReady = k + (maxSamples - (cycle * cycleFrames));
        }

        if (m_lastDecodeStart.find(submode) == m_lastDecodeStart.end())
        {
            m_lastDecodeStart[submode] = k;
        }

        int const lastDecodeStart = m_lastDecodeStart[submode];
        int incrementedBy = k - lastDecodeStart;
        if (k < lastDecodeStart)
        {
            incrementedBy = maxSamples - lastDecodeStart + k;
        }

        if (slidingAll)
        {
            if (incrementedBy >= oneSecondSamples)
            {
                DecodeTask task;
                task.submode = submode;
                task.size = cycleFrames;
                task.start = k - task.size;
                if (task.start < 0)
                {
                    task.start += maxSamples;
                }
                m_decodeQueue.push_back(task);
                m_lastDecodeStart[submode] = k;
                ++decodesQueued;
            }
            continue;
        }

        // Standard cycle-aligned scheduling (mirrors JS8Call's decodeEnqueueReadyExperiment,
        // plus an explicit full-cycle decode immediately after a cycle boundary so late
        // signals with positive DT are never clipped).
        auto prevCycleIt = m_lastCompletedCycle.find(submode);
        if (prevCycleIt == m_lastCompletedCycle.end())
        {
            m_lastCompletedCycle[submode] = cycle;
        }
        else if (prevCycleIt->second != cycle)
        {
            // Just crossed into a new cycle: decode the full previous cycle once
            int prevCycleStart = (cycle * cycleFrames) - cycleFrames;
            if (prevCycleStart < 0) prevCycleStart += maxSamples;

            DecodeTask task;
            task.submode = submode;
            task.start = prevCycleStart;
            task.size = cycleFrames;
            m_decodeQueue.push_back(task);
            m_lastCompletedCycle[submode] = cycle;
            m_lastDecodeStart[submode] = k;
            ++decodesQueued;
            continue;
        }

        if ((incrementedBy >= (3 * oneSecondSamples) / 2 && cycleFramesReady >= cycleFramesNeeded) ||
            (incrementedBy >= oneSecondSamples && cycleFramesReady >= cycleFramesNeeded - (3 * oneSecondSamples) / 2))
        {
            DecodeTask task;
            task.submode = submode;
            task.start = cycle * cycleFrames;
            task.size = std::min(cycleFramesReady, cycleFrames);
            m_decodeQueue.push_back(task);
            m_lastDecodeStart[submode] = k;
            ++decodesQueued;
        }
    }

    return decodesQueued > 0;
}

bool DecoderSession::buildDecodeSnapshotLocked(dec_data & snapshot)
{
    if (m_decodeQueue.empty())
    {
        return false;
    }

    // Throttle decode dispatch slightly (matching JS8Call's 800-1000ms pacing)
    std::int64_t const now = wallNowMs();
    if (m_lastDecodeStartMs > 0 && (now - m_lastDecodeStartMs) < 900)
    {
        return false;
    }

    int minSubmode = -1;
    m_ringData.params.nsubmodes = 0;

    while (!m_decodeQueue.empty())
    {
        DecodeTask task = m_decodeQueue.front();
        m_decodeQueue.pop_front();

        if (minSubmode == -1 || task.submode < minSubmode)
        {
            minSubmode = task.submode;
        }

        int const maxSz = static_cast<int>(JS8::Submode::framesPerCycle(task.submode));
        int const clampedSz = std::clamp(task.size, 0, maxSz);

        switch (task.submode)
        {
            case Varicode::JS8CallNormal:
                m_ringData.params.kposA = task.start;
                m_ringData.params.kszA = clampedSz;
                m_ringData.params.nsubmodes |= submodeBit(task.submode);
                break;
            case Varicode::JS8CallFast:
                m_ringData.params.kposB = task.start;
                m_ringData.params.kszB = clampedSz;
                m_ringData.params.nsubmodes |= submodeBit(task.submode);
                break;
            case Varicode::JS8CallTurbo:
                m_ringData.params.kposC = task.start;
                m_ringData.params.kszC = clampedSz;
                m_ringData.params.nsubmodes |= submodeBit(task.submode);
                break;
            case Varicode::JS8CallSlow:
                m_ringData.params.kposE = task.start;
                m_ringData.params.kszE = clampedSz;
                m_ringData.params.nsubmodes |= submodeBit(task.submode);
                break;
            case Varicode::JS8CallUltra:
                m_ringData.params.kposI = task.start;
                m_ringData.params.kszI = clampedSz;
                m_ringData.params.nsubmodes |= submodeBit(task.submode);
                break;
            default:
                break;
        }
    }

    if (minSubmode == -1 || m_ringData.params.nsubmodes == 0)
    {
        return false;
    }

    unsigned int const period = JS8::Submode::period(minSubmode);
    m_ringData.params.syncStats = m_opts.syncStats || isAutoSyncActive();
    m_ringData.params.newdat = true;
    m_ringData.params.nutc = m_clock.computeNutc(period, 2 - static_cast<int>(period));
    m_ringData.params.nfqso = m_opts.freqFocus;
    m_ringData.params.nfa = m_opts.freqMin;
    m_ringData.params.nfb = m_opts.freqMax;

    snapshot = m_ringData;
    m_lastDecodeStartMs = now;
    return true;
}

void DecoderSession::workerLoop()
{
    while (true)
    {
        dec_data localData{};
        {
            std::unique_lock<std::mutex> lk(m_workerMutex);
            m_workerCv.wait(lk, [this]() {
                return m_stopRequested.load(std::memory_order_acquire) || m_jobPending;
            });

            if (m_stopRequested.load(std::memory_order_acquire) && !m_jobPending)
            {
                break;
            }

            localData = m_jobData;
            m_jobPending = false;
            m_workerBusy = true;
        }

        auto const t0 = std::chrono::steady_clock::now();
        std::vector<std::int64_t> driftSamples;
        m_currentSyncStart = -1;

        m_engine.decode(localData, [this, &driftSamples](JS8::Event::Variant const & ev) {
            handleDecodeEvent(ev, false, 0, driftSamples);
        });

        if (!driftSamples.empty())
        {
            processAutoSyncBatch(driftSamples, false);
        }

        std::int64_t const now = wallNowMs();
        pruneDuplicates(now);
        flushExpiredReassembly(now);

        if (m_opts.verbose)
        {
            auto const ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count();
            std::fprintf(stderr, "[decode] pass finished in %lld ms (nsubmodes=0x%x, drift=%+lld ms)\n",
                         static_cast<long long>(ms),
                         localData.params.nsubmodes,
                         static_cast<long long>(m_clock.driftMs()));
            std::fflush(stderr);
        }

        {
            std::lock_guard<std::mutex> lk(m_workerMutex);
            m_workerBusy = false;
        }
    }
}

void DecoderSession::handleDecodeEvent(JS8::Event::Variant const & event,
                                       bool isWavMode,
                                       std::int64_t wavWindowOffsetMs,
                                       std::vector<std::int64_t> & driftSamples)
{
    std::visit([&](auto && e) {
        using T = std::decay_t<decltype(e)>;

        if constexpr (std::is_same_v<T, JS8::Event::SyncStart>)
        {
            m_currentSyncStart = e.position;
        }
        else if constexpr (std::is_same_v<T, JS8::Event::SyncState>)
        {
            if (m_opts.syncStats)
            {
                if (e.type == JS8::Event::SyncState::Type::DECODED)
                {
                    std::fprintf(stderr, "[sync] DECODED mode=%c freq=%.1f Hz dt=%+.2fs sync=%.2f\n",
                                 submodeToChar(e.mode),
                                 static_cast<double>(e.frequency),
                                 static_cast<double>(e.dt),
                                 static_cast<double>(e.sync.decoded));
                }
                else
                {
                    std::fprintf(stderr, "[sync] CAND    mode=%c freq=%.1f Hz dt=%+.2fs score=%d\n",
                                 submodeToChar(e.mode),
                                 static_cast<double>(e.frequency),
                                 static_cast<double>(e.dt),
                                 e.sync.candidate);
                }
                std::fflush(stderr);
            }
        }
        else if constexpr (std::is_same_v<T, JS8::Event::Decoded>)
        {
            DecodedText decoded(e);

            if (m_opts.hasMinSnr && decoded.snr() < m_opts.minSnr)
            {
                return;
            }

            if (!m_opts.showLowConfidence && decoded.isLowConfidence())
            {
                return;
            }

            std::string const rawFrame = decoded.frame().toStdString();
            std::int64_t const nowMs = isWavMode ? wavWindowOffsetMs : wallNowMs();

            if (m_opts.dedupe && isDuplicate(decoded.submode(), rawFrame, nowMs))
            {
                if (m_opts.verbose)
                {
                    std::fprintf(stderr, "[dedupe] skipped duplicate frame %c:%s\n",
                                 submodeToChar(decoded.submode()), rawFrame.c_str());
                    std::fflush(stderr);
                }
                return;
            }

            // Compute timing offset auto-detect observation BEFORE emitting
            if (isAutoSyncActive() && m_currentSyncStart >= 0)
            {
                // Event::Decoded.xdt already has Mode::ASTART subtracted (see JS8.cpp).
                // Therefore the transmitted cycle boundary in our drifted minute is:
                //   signalCycleStartSec = (syncStart / 12000.0) + xdt
                double const windowStartSec = isWavMode
                    ? (static_cast<double>(wavWindowOffsetMs) / 1000.0)
                    : (static_cast<double>(m_currentSyncStart) / static_cast<double>(JS8_RX_SAMPLE_RATE));

                double const signalCycleStartSec = windowStartSec + static_cast<double>(e.xdt);
                double const periodSec = static_cast<double>(JS8::Submode::period(decoded.submode()));

                double phase = std::fmod(signalCycleStartSec, periodSec);
                if (phase < 0.0) phase += periodSec;

                // Shortest signed adjustment in (-period/2, +period/2] to align
                // signalCycleStartSec onto a cycle boundary.
                double const deltaSec = (phase <= periodSec * 0.5) ? -phase : (periodSec - phase);
                std::int64_t const deltaMs = static_cast<std::int64_t>(std::llround(deltaSec * 1000.0));
                std::int64_t const periodMs = static_cast<std::int64_t>(periodSec * 1000.0);

                std::int64_t newDrift = m_clock.driftMs() + deltaMs;
                // Wrap into (-periodMs/2, +periodMs/2]
                newDrift = newDrift % periodMs;
                if (newDrift > periodMs / 2) newDrift -= periodMs;
                if (newDrift < -periodMs / 2) newDrift += periodMs;

                if (m_opts.autoSyncMaxDriftMs > 0)
                {
                    newDrift = std::clamp(newDrift, -m_opts.autoSyncMaxDriftMs, m_opts.autoSyncMaxDriftMs);
                }

                driftSamples.push_back(newDrift);

                if (m_opts.verbose || isWavMode)
                {
                    std::fprintf(stderr,
                                 "[auto-sync] signal %c at %.1f Hz: window=%.2fs xdt=%+.2fs -> detected offset %+lld ms\n",
                                 submodeToChar(decoded.submode()),
                                 static_cast<double>(e.frequency),
                                 windowStartSec,
                                 static_cast<double>(e.xdt),
                                 static_cast<long long>(newDrift));
                    std::fflush(stderr);
                }
            }

            if (m_opts.dedupe)
            {
                m_dupeCache[{decoded.submode(), rawFrame}] = nowMs;
            }

            // Populate DecodedRecord
            DecodedRecord rec;
            rec.epochMs = isWavMode ? (m_clock.nowMs() + wavWindowOffsetMs) : m_clock.nowMs();
            rec.utcDate = m_clock.utcDateString();
            rec.utc = decoded.time();
            rec.snr = decoded.snr();
            rec.dt = decoded.dt();
            rec.driftMs = m_clock.driftMs();
            rec.freq = e.frequency;
            rec.dialFreqHz = m_opts.dialFreqHz;
            rec.submode = decoded.submode();
            rec.submodeChar = submodeToChar(decoded.submode());
            rec.submodeName = JS8::Submode::name(decoded.submode()).toStdString();
            rec.rawFrame = rawFrame;
            rec.bits = decoded.bits();
            rec.frameType = decoded.frameType();
            rec.frameTypeName = Varicode::frameTypeString(decoded.frameType()).toStdString();
            rec.quality = e.quality;
            rec.lowConfidence = decoded.isLowConfidence();
            rec.isHeartbeat = decoded.isHeartbeat();
            rec.isAlt = decoded.isAlt();
            rec.isCompound = decoded.isCompound();
            rec.isDirected = decoded.isDirectedMessage();
            rec.extra = decoded.extra().toStdString();
            rec.text = decoded.message().toStdString();
            rec.allTxtLine = decoded.string().toStdString();

            if (decoded.isHeartbeat() && decoded.isCompound())
            {
                rec.fromCall = decoded.compoundCall().toStdString();
                rec.toCall = decoded.isAlt() ? "@ALLCALL" : "@HB";
                rec.cmd = decoded.isAlt() ? "CQ" : "HEARTBEAT";
            }
            else if (decoded.isDirectedMessage())
            {
                auto const parts = decoded.directedMessage();
                if (parts.size() >= 1) rec.fromCall = parts.at(0).toStdString();
                if (parts.size() >= 2) rec.toCall = parts.at(1).toStdString();
                if (parts.size() >= 3) rec.cmd = parts.at(2).trimmed().toStdString();
                if (parts.size() >= 4 && rec.extra.empty())
                {
                    rec.extra = parts.mid(3).join(' ').toStdString();
                }
            }
            else if (decoded.isCompound())
            {
                rec.fromCall = decoded.compoundCall().toStdString();
            }

            if (!m_opts.reassembleOnly)
            {
                emitRecord(rec);
            }

            if (m_opts.reassemble || m_opts.reassembleOnly)
            {
                handleReassembly(rec);
            }
        }
        else if constexpr (std::is_same_v<T, JS8::Event::DecodeStarted>)
        {
            if (m_opts.verbose)
            {
                std::fprintf(stderr, "[decode] started nsubmodes=0x%x\n", e.submodes);
                std::fflush(stderr);
            }
        }
        else if constexpr (std::is_same_v<T, JS8::Event::DecodeFinished>)
        {
            // Handled after m_engine.decode returns
        }
    }, event);
}

void DecoderSession::processAutoSyncBatch(std::vector<std::int64_t> const & driftSamples,
                                          bool isWavMode)
{
    if (!isAutoSyncActive() || driftSamples.empty())
    {
        return;
    }

    if (m_driftMmaCount == 0)
    {
        m_driftMmaCount = 1;
        m_driftMmaMs = m_clock.driftMs();
    }

    for (std::int64_t sample : driftSamples)
    {
        m_driftMmaMs = (((m_driftMmaCount - 1) * m_driftMmaMs) + sample) / m_driftMmaCount;
        if (m_driftMmaCount < 60)
        {
            ++m_driftMmaCount;
        }
    }

    if (m_opts.autoSyncStopAfter > 0)
    {
        m_autoSyncDecodesRemaining -= static_cast<int>(driftSamples.size());
        if (m_autoSyncDecodesRemaining <= 0)
        {
            m_autoSyncActive = false;
            if (!m_opts.quiet)
            {
                std::fprintf(stderr,
                             "[auto-sync] locked after %d decode(s) at offset %+lld ms; stopping auto-sync\n",
                             m_opts.autoSyncStopAfter,
                             static_cast<long long>(m_driftMmaMs));
                std::fflush(stderr);
            }
        }
    }

    if (isWavMode)
    {
        m_clock.setDriftMs(m_driftMmaMs);
        return;
    }

    // Only rotate ring buffer if offset changed noticeably (>= 15 ms deadband)
    if (std::abs(m_driftMmaMs - m_clock.driftMs()) >= 15)
    {
        std::lock_guard<std::mutex> lk(m_bufMutex);
        applyDriftLocked(m_driftMmaMs);
    }
}

bool DecoderSession::isDuplicate(int submode, std::string const & rawFrame, std::int64_t nowMs)
{
    auto const it = m_dupeCache.find({submode, rawFrame});
    if (it == m_dupeCache.end())
    {
        return false;
    }
    std::int64_t const halfPeriodMs = static_cast<std::int64_t>(JS8::Submode::period(submode)) * 500LL;
    return (nowMs - it->second) < halfPeriodMs;
}

void DecoderSession::pruneDuplicates(std::int64_t nowMs)
{
    for (auto it = m_dupeCache.begin(); it != m_dupeCache.end(); )
    {
        std::int64_t const periodMs = static_cast<std::int64_t>(JS8::Submode::period(it->first.submode)) * 1000LL;
        if ((nowMs - it->second) > periodMs)
        {
            it = m_dupeCache.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void DecoderSession::handleReassembly(DecodedRecord const & rec)
{
    int const freq = static_cast<int>(std::lround(rec.freq));
    int const range = JS8::Submode::rxThreshold(rec.submode);
    bool const isFirst = (rec.bits & Varicode::JS8CallFirst) == Varicode::JS8CallFirst;
    bool const isLast  = (rec.bits & Varicode::JS8CallLast)  == Varicode::JS8CallLast;

    // Single-frame complete message (both FIRST and LAST set, or heartbeat)
    if ((isFirst && isLast) || rec.isHeartbeat)
    {
        if (m_opts.reassembleOnly)
        {
            DecodedRecord out = rec;
            out.isReassembled = true;
            out.assembledText = rec.text;
            emitRecord(out);
        }
        return;
    }

    // Find an existing frequency slot within ±rxThreshold
    auto it = m_reassemblyBuffers.find(freq);
    if (it == m_reassemblyBuffers.end())
    {
        for (int delta = 1; delta <= range; ++delta)
        {
            if (auto f1 = m_reassemblyBuffers.find(freq - delta); f1 != m_reassemblyBuffers.end())
            {
                it = f1;
                break;
            }
            if (auto f2 = m_reassemblyBuffers.find(freq + delta); f2 != m_reassemblyBuffers.end())
            {
                it = f2;
                break;
            }
        }
    }

    if (isFirst)
    {
        if (it != m_reassemblyBuffers.end())
        {
            m_reassemblyBuffers.erase(it);
        }
        ReassemblyBuffer buf;
        buf.submode = rec.submode;
        buf.freqOffset = freq;
        buf.lastUpdatedMs = rec.epochMs;
        buf.text = rec.text;
        buf.fromCall = rec.fromCall;
        buf.toCall = rec.toCall;
        buf.cmd = rec.cmd;
        buf.extra = rec.extra;
        buf.lastSnr = rec.snr;
        buf.lastDt = rec.dt;
        buf.lastUtc = rec.utc;
        buf.lastUtcDate = rec.utcDate;
        buf.active = true;
        m_reassemblyBuffers[freq] = std::move(buf);
        return;
    }

    if (it == m_reassemblyBuffers.end())
    {
        // Continuation or trailing frame without a seen first frame
        if (m_opts.reassembleOnly && isLast)
        {
            DecodedRecord out = rec;
            out.isReassembled = true;
            out.assembledText = rec.text;
            emitRecord(out);
        }
        return;
    }

    ReassemblyBuffer buf = std::move(it->second);
    m_reassemblyBuffers.erase(it);

    buf.freqOffset = freq;
    buf.lastUpdatedMs = rec.epochMs;
    buf.text += rec.text;
    buf.lastSnr = rec.snr;
    buf.lastDt = rec.dt;
    buf.lastUtc = rec.utc;
    buf.lastUtcDate = rec.utcDate;

    if (isLast)
    {
        DecodedRecord out = rec;
        out.isReassembled = true;
        out.assembledText = buf.text;
        if (!buf.fromCall.empty()) out.fromCall = buf.fromCall;
        if (!buf.toCall.empty()) out.toCall = buf.toCall;
        if (!buf.cmd.empty()) out.cmd = buf.cmd;
        emitRecord(out);
    }
    else
    {
        m_reassemblyBuffers[freq] = std::move(buf);
    }
}

void DecoderSession::flushExpiredReassembly(std::int64_t nowMs)
{
    for (auto it = m_reassemblyBuffers.begin(); it != m_reassemblyBuffers.end(); )
    {
        std::int64_t const timeoutMs = static_cast<std::int64_t>(JS8::Submode::period(it->second.submode)) * 2500LL;
        if ((nowMs - it->second.lastUpdatedMs) > timeoutMs)
        {
            if (m_opts.reassembleOnly)
            {
                DecodedRecord out;
                out.epochMs = it->second.lastUpdatedMs;
                out.utcDate = it->second.lastUtcDate;
                out.utc = it->second.lastUtc;
                out.snr = it->second.lastSnr;
                out.dt = it->second.lastDt;
                out.driftMs = m_clock.driftMs();
                out.freq = static_cast<float>(it->second.freqOffset);
                out.dialFreqHz = m_opts.dialFreqHz;
                out.submode = it->second.submode;
                out.submodeChar = submodeToChar(it->second.submode);
                out.submodeName = JS8::Submode::name(it->second.submode).toStdString();
                out.fromCall = it->second.fromCall;
                out.toCall = it->second.toCall;
                out.cmd = it->second.cmd;
                out.isReassembled = true;
                out.assembledText = it->second.text;
                out.text = it->second.text;
                emitRecord(out);
            }
            it = m_reassemblyBuffers.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void DecoderSession::emitRecord(DecodedRecord const & rec)
{
    m_totalDecodes.fetch_add(1, std::memory_order_relaxed);
    std::string const line = formatRecord(rec, m_opts.format);
    std::cout << line << '\n' << std::flush;
}

int DecoderSession::runPulseAudio()
{
    PulseAudioCapture capture;
    std::string error;

    if (!capture.open(m_opts.device, m_opts.sampleRate, m_opts.channelMode, error))
    {
        std::fprintf(stderr, "Error: %s\n", error.c_str());
        return 1;
    }

    {
        std::lock_guard<std::mutex> lk(m_bufMutex);
        initRingBufferLocked();
    }

    if (!m_opts.quiet)
    {
        std::string modeList;
        for (std::size_t i = 0; i < m_opts.submodes.size(); ++i)
        {
            if (i > 0) modeList += ',';
            modeList += JS8::Submode::name(m_opts.submodes[i]).toStdString();
        }
        std::fprintf(stderr,
                     "js8decode listening on PulseAudio (%s, %u Hz -> 12000 Hz) | modes: %s | passband: %d-%d Hz | offset: %+lld ms | auto-sync: %s\n",
                     m_opts.device.empty() ? "default" : m_opts.device.c_str(),
                     m_opts.sampleRate,
                     modeList.c_str(),
                     m_opts.freqMin,
                     m_opts.freqMax,
                     static_cast<long long>(m_clock.driftMs()),
                     m_opts.autoSync ? "on" : "off");
        std::fflush(stderr);
    }

    m_workerThread = std::thread(&DecoderSession::workerLoop, this);

    // Read in 100 ms blocks (1200 samples @ 12 kHz)
    constexpr std::size_t chunk12k = 1200;
    std::vector<std::int16_t> block(chunk12k);

    int exitCode = 0;
    while (!m_stopRequested.load(std::memory_order_acquire))
    {
        if (!capture.read12kSamples(block.data(), chunk12k, error))
        {
            if (!m_stopRequested.load(std::memory_order_acquire))
            {
                std::fprintf(stderr, "Error: %s\n", error.c_str());
                exitCode = 1;
            }
            break;
        }

        // Check auto-sync timeout
        if (m_autoSyncActive && m_autoSyncDeadlineMs > 0 && wallNowMs() >= m_autoSyncDeadlineMs)
        {
            m_autoSyncActive = false;
            if (!m_opts.quiet)
            {
                std::fprintf(stderr, "[auto-sync] timeout reached; stopping auto-sync at offset %+lld ms\n",
                             static_cast<long long>(m_clock.driftMs()));
                std::fflush(stderr);
            }
        }

        dec_data snapshot{};
        bool haveSnapshot = false;

        {
            std::lock_guard<std::mutex> lk(m_bufMutex);
            appendSamplesLocked(block.data(), chunk12k);
            enqueueReadyDecodesLocked(m_ringData.params.kin);

            std::lock_guard<std::mutex> wlk(m_workerMutex);
            if (!m_workerBusy && !m_jobPending)
            {
                haveSnapshot = buildDecodeSnapshotLocked(snapshot);
                if (haveSnapshot)
                {
                    m_jobData = snapshot;
                    m_jobPending = true;
                }
            }
        }

        if (haveSnapshot)
        {
            m_workerCv.notify_one();
        }
    }

    capture.close();
    requestStop();
    if (m_workerThread.joinable())
    {
        m_workerThread.join();
    }

    return exitCode;
}

int DecoderSession::runWavFile()
{
    WavData wav;
    std::string error;
    if (!loadWavFile(m_opts.wavFile, m_opts.channelMode, wav, error))
    {
        std::fprintf(stderr, "Error: %s\n", error.c_str());
        return 1;
    }

    if (!m_opts.quiet)
    {
        std::fprintf(stderr,
                     "js8decode reading WAV %s (%u Hz, %u ch, %.2fs) | offset: %+lld ms | auto-sync: %s\n",
                     m_opts.wavFile.c_str(),
                     wav.originalSampleRate,
                     wav.originalChannels,
                     static_cast<double>(wav.samples12k.size()) / static_cast<double>(JS8_RX_SAMPLE_RATE),
                     static_cast<long long>(m_clock.driftMs()),
                     m_opts.autoSync ? "on" : "off");
        std::fflush(stderr);
    }

    // Apply manual timing offset override to the WAV timeline:
    // Positive driftMs shifts our clock forward (samples appear shifted right by +offsetSamples).
    std::int64_t const offsetSamples = static_cast<std::int64_t>(
        std::llround(static_cast<double>(m_opts.timeOffsetMs) * JS8_RX_SAMPLE_RATE / 1000.0));

    std::vector<std::int16_t> const & src = wav.samples12k;
    std::int64_t const totalSrc = static_cast<std::int64_t>(src.size());

    bool const sliding = m_opts.autoSync || (m_opts.timingMode == TimingMode::Sliding);
    std::vector<std::int64_t> allDriftSamples;

    dec_data data{};

    for (int submode : m_opts.submodes)
    {
        int const cycleFrames = static_cast<int>(JS8::Submode::framesPerCycle(submode));
        int const stepFrames = sliding ? JS8_RX_SAMPLE_RATE : cycleFrames;

        // Determine window start positions in shifted timeline [0 .. maxPos]
        std::int64_t const shiftedLen = std::max<std::int64_t>(0, totalSrc + offsetSamples);
        std::int64_t const lastStart = std::max<std::int64_t>(0, shiftedLen - static_cast<std::int64_t>(JS8::Submode::framesForSymbols(submode)) + JS8_RX_SAMPLE_RATE);

        for (std::int64_t winStart = 0; winStart <= lastStart; winStart += stepFrames)
        {
            if (m_stopRequested.load(std::memory_order_acquire))
            {
                break;
            }

            std::memset(&data, 0, sizeof(data));

            // Copy window [winStart .. winStart + cycleFrames) from shifted timeline
            // where shifted[t] = src[t - offsetSamples]
            int copied = 0;
            for (int i = 0; i < cycleFrames; ++i)
            {
                std::int64_t const srcIdx = (winStart + i) - offsetSamples;
                if (srcIdx >= 0 && srcIdx < totalSrc)
                {
                    data.d2[i] = src[static_cast<std::size_t>(srcIdx)];
                    copied = i + 1;
                }
            }

            if (copied < static_cast<int>(JS8::Submode::framesForSymbols(submode)) / 2)
            {
                if (winStart > 0) break;
            }

            int const sz = std::clamp(std::max(copied, std::min(cycleFrames, static_cast<int>(totalSrc))), 0, cycleFrames);

            data.params.nsubmodes = submodeBit(submode);
            data.params.syncStats = m_opts.syncStats || m_opts.autoSync;
            data.params.newdat = true;
            data.params.nfqso = m_opts.freqFocus;
            data.params.nfa = m_opts.freqMin;
            data.params.nfb = m_opts.freqMax;
            data.params.kin = sz;

            int const winSec = static_cast<int>(winStart / JS8_RX_SAMPLE_RATE);
            data.params.nutc = code_time((winSec / 3600) % 24, (winSec / 60) % 60, winSec % 60);

            switch (submode)
            {
                case Varicode::JS8CallNormal: data.params.kposA = 0; data.params.kszA = sz; break;
                case Varicode::JS8CallFast:   data.params.kposB = 0; data.params.kszB = sz; break;
                case Varicode::JS8CallTurbo:  data.params.kposC = 0; data.params.kszC = sz; break;
                case Varicode::JS8CallSlow:   data.params.kposE = 0; data.params.kszE = sz; break;
                case Varicode::JS8CallUltra:  data.params.kposI = 0; data.params.kszI = sz; break;
                default: break;
            }

            std::vector<std::int64_t> passDrift;
            m_currentSyncStart = 0;
            std::int64_t const winOffsetMs = (winStart * 1000LL) / JS8_RX_SAMPLE_RATE;

            m_engine.decode(data, [this, winOffsetMs, &passDrift](JS8::Event::Variant const & ev) {
                handleDecodeEvent(ev, true, winOffsetMs, passDrift);
            });

            allDriftSamples.insert(allDriftSamples.end(), passDrift.begin(), passDrift.end());

            // For single-cycle standard WAV files (<= period), one pass is sufficient
            if (!sliding && shiftedLen <= cycleFrames)
            {
                break;
            }
        }
    }

    if (m_opts.autoSync && !allDriftSamples.empty())
    {
        processAutoSyncBatch(allDriftSamples, true);
        if (!m_opts.quiet)
        {
            std::fprintf(stderr,
                         "[auto-sync] final estimated timing offset: %+lld ms (from %zu decode(s))\n",
                         static_cast<long long>(m_clock.driftMs()),
                         allDriftSamples.size());
            std::fflush(stderr);
        }
    }

    // Flush any remaining partial reassembly buffers at EOF
    flushExpiredReassembly(std::numeric_limits<std::int64_t>::max() / 2);

    return 0;
}

} // namespace js8decode
