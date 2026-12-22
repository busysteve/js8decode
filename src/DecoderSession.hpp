#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "AudioInput.hpp"
#include "Clock.hpp"
#include "Options.hpp"
#include "js8/JS8.hpp"
#include "js8/commons.h"

namespace js8decode
{

struct DecodedRecord
{
    std::int64_t epochMs = 0;
    std::string utcDate;
    int utc = 0;                // HHMMSS integer
    int snr = 0;
    float dt = 0.0f;
    std::int64_t driftMs = 0;
    float freq = 0.0f;
    std::uint64_t dialFreqHz = 0;
    int submode = 0;
    char submodeChar = '?';
    std::string submodeName;
    std::string rawFrame;       // 12-char frame
    int bits = 0;               // 3-bit flags
    int frameType = 0;
    std::string frameTypeName;
    float quality = 0.0f;
    bool lowConfidence = false;
    bool isHeartbeat = false;
    bool isAlt = false;
    bool isCompound = false;
    bool isDirected = false;
    std::string fromCall;
    std::string toCall;
    std::string cmd;
    std::string extra;
    std::string text;           // Unpacked text
    std::string allTxtLine;     // JS8Call ALL.TXT representation
    bool isReassembled = false;
    std::string assembledText;
};

class DecoderSession
{
public:
    explicit DecoderSession(Options const & opts);
    ~DecoderSession();

    DecoderSession(DecoderSession const &) = delete;
    DecoderSession & operator=(DecoderSession const &) = delete;

    // Run live PulseAudio decode loop until stop() is called or stream errors.
    int runPulseAudio();

    // Run offline WAV file decode and exit.
    int runWavFile();

    // Request graceful shutdown (safe to call from signal handler thread / main).
    void requestStop();

    // Access final statistics
    std::size_t totalDecodes() const { return m_totalDecodes.load(); }
    std::int64_t currentDriftMs() const { return m_clock.driftMs(); }

private:
    struct DecodeTask
    {
        int submode = 0;
        int start = 0;
        int size = 0;
    };

    struct DupeKey
    {
        int submode;
        std::string frame;
        bool operator<(DupeKey const & o) const
        {
            if (submode != o.submode) return submode < o.submode;
            return frame < o.frame;
        }
    };

    struct ReassemblyBuffer
    {
        int submode = 0;
        int freqOffset = 0;
        std::int64_t lastUpdatedMs = 0;
        std::string text;
        std::string fromCall;
        std::string toCall;
        std::string cmd;
        std::string extra;
        int lastSnr = 0;
        float lastDt = 0.0f;
        int lastUtc = 0;
        std::string lastUtcDate;
        bool active = false;
    };

    // Ring buffer & clock drift management (must hold m_bufMutex)
    void initRingBufferLocked();
    void appendSamplesLocked(std::int16_t const * samples, std::size_t count);
    void applyDriftLocked(std::int64_t newDriftMs);

    // Scheduling (must hold m_bufMutex)
    bool enqueueReadyDecodesLocked(int k);
    bool buildDecodeSnapshotLocked(dec_data & snapshot);

    // Decode worker loop (live mode)
    void workerLoop();

    // Event handling
    void handleDecodeEvent(JS8::Event::Variant const & event,
                           bool isWavMode,
                           std::int64_t wavWindowOffsetMs,
                           std::vector<std::int64_t> & driftSamples);
    void processAutoSyncBatch(std::vector<std::int64_t> const & driftSamples,
                              bool isWavMode);
    bool isDuplicate(int submode, std::string const & rawFrame, std::int64_t nowMs);
    void pruneDuplicates(std::int64_t nowMs);
    void handleReassembly(DecodedRecord const & rec);
    void flushExpiredReassembly(std::int64_t nowMs);
    void emitRecord(DecodedRecord const & rec);

    bool isAutoSyncActive() const;
    static int submodeBit(int submode);

    Options m_opts;
    DriftingClock m_clock;
    JS8::Engine m_engine;

    std::atomic<bool> m_stopRequested{false};
    std::atomic<std::size_t> m_totalDecodes{0};

    // Shared sample ring buffer state
    mutable std::mutex m_bufMutex;
    dec_data m_ringData{};
    unsigned int m_lastSecondInMinute = 999;
    std::map<int, int> m_lastDecodeStart;
    std::map<int, int> m_lastCompletedCycle;
    std::deque<DecodeTask> m_decodeQueue;
    std::int64_t m_lastDecodeStartMs = 0;

    // Async decode worker synchronization
    std::mutex m_workerMutex;
    std::condition_variable m_workerCv;
    bool m_jobPending = false;
    bool m_workerBusy = false;
    dec_data m_jobData{};
    std::thread m_workerThread;

    // Auto-sync state
    bool m_autoSyncActive = false;
    int m_autoSyncDecodesRemaining = 0;
    std::int64_t m_autoSyncDeadlineMs = 0;
    std::int64_t m_driftMmaMs = 0;
    int m_driftMmaCount = 0;
    int m_currentSyncStart = -1;

    // Dedupe and reassembly state
    std::map<DupeKey, std::int64_t> m_dupeCache;
    std::map<int, ReassemblyBuffer> m_reassemblyBuffers;
};

} // namespace js8decode
