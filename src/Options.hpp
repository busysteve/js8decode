#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "AudioInput.hpp"

namespace js8decode
{

enum class OutputFormat
{
    Text,
    AllTxt,
    Json,
    Raw
};

enum class TimingMode
{
    Standard,
    Sliding
};

struct Options
{
    // Input source
    std::string device;                 // PulseAudio source name (empty = default)
    bool listDevices = false;
    std::string wavFile;                // Offline WAV file path (empty = PulseAudio)
    unsigned int sampleRate = 48000;    // 48000 or 12000
    ChannelMode channelMode = ChannelMode::Mono;

    // Submodes (Varicode::SubmodeType values)
    std::vector<int> submodes;          // Default: Normal, Fast, Turbo, Slow

    // Frequency filter & focus
    int freqMin = 0;                    // nfa (Hz)
    int freqMax = 5000;                 // nfb (Hz)
    int freqFocus = 1500;               // nfqso (Hz)
    std::uint64_t dialFreqHz = 0;       // Optional dial frequency (Hz)
    bool hasMinSnr = false;
    int minSnr = -99;

    // Timing offset & auto-sync
    std::int64_t timeOffsetMs = 0;      // Manual timing offset override (ms)
    bool autoSync = false;              // Enable timing offset auto-detect
    int autoSyncStopAfter = 0;          // 0 = continuous, >0 = stop after N decodes
    int autoSyncTimeoutSec = 0;         // 0 = no timeout
    std::int64_t autoSyncMaxDriftMs = 0;// 0 = unlimited (±period/2)
    TimingMode timingMode = TimingMode::Standard;

    // Output & message handling
    OutputFormat format = OutputFormat::Text;
    bool reassemble = false;            // Emit reassembled multi-frame messages
    bool reassembleOnly = false;        // Only emit complete/reassembled messages
    bool dedupe = true;                 // Suppress duplicate frames within 0.5*period
    bool showLowConfidence = true;      // Include low-confidence decodes
    bool syncStats = false;             // Print sync candidates to stderr
    bool verbose = false;               // Verbose diagnostics to stderr
    bool quiet = false;                 // Suppress info messages on stderr
};

} // namespace js8decode
