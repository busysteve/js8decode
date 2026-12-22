#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <vendor/Eigen/Dense>

struct pa_simple;

namespace js8decode
{

enum class ChannelMode
{
    Mono,
    Left,
    Right,
    Mix
};

struct PulseSourceInfo
{
    std::string name;
    std::string description;
    std::uint32_t sampleRate = 0;
    std::uint8_t channels = 0;
    bool isMonitor = false;
    bool isDefault = false;
};

// Enumerate available PulseAudio input sources (including monitor sources).
std::vector<PulseSourceInfo> listPulseSources(std::string & errorOut);

// 49-tap FIR lowpass filter for 4:1 decimation from 48 kHz to 12 kHz,
// matching JS8Call's Detector::Filter coefficients exactly.
class FirDownsampler
{
public:
    static constexpr std::size_t NDOWN = 4;
    static constexpr std::size_t NTAPS = 49;
    static constexpr std::size_t SHIFT = NTAPS - NDOWN;

    FirDownsampler();

    void reset();
    std::int16_t downSample(std::int16_t const * samples4);

private:
    using Vector = Eigen::Vector<float, NTAPS>;
    using Sample = Eigen::Map<Eigen::Vector<std::int16_t, NDOWN> const>;

    Eigen::Map<Vector const> m_w;
    Vector m_t;
};

// Blocking PulseAudio capture stream producing 12 kHz mono int16_t samples.
class PulseAudioCapture
{
public:
    PulseAudioCapture() = default;
    ~PulseAudioCapture();

    PulseAudioCapture(PulseAudioCapture const &) = delete;
    PulseAudioCapture & operator=(PulseAudioCapture const &) = delete;

    bool open(std::string const & device,
              unsigned int captureRate,
              ChannelMode channelMode,
              std::string & errorOut);

    void close();

    // Read exactly `outCount` 12 kHz mono samples into `outBuffer`.
    // Returns false on stream error.
    bool read12kSamples(std::int16_t * outBuffer,
                        std::size_t outCount,
                        std::string & errorOut);

    unsigned int captureRate() const { return m_captureRate; }
    ChannelMode channelMode() const { return m_channelMode; }

private:
    pa_simple * m_pa = nullptr;
    unsigned int m_captureRate = 48000;
    ChannelMode m_channelMode = ChannelMode::Mono;
    unsigned int m_channels = 1;
    FirDownsampler m_downsampler;
    std::vector<std::int16_t> m_rawBuf;
    std::vector<std::int16_t> m_monoBuf;
};

struct WavData
{
    unsigned int originalSampleRate = 0;
    unsigned int originalChannels = 0;
    std::vector<std::int16_t> samples12k;
};

// Load a 16-bit PCM WAV file (12 kHz or 48 kHz, mono or stereo) and return
// 12 kHz mono int16_t samples.
bool loadWavFile(std::string const & path,
                 ChannelMode channelMode,
                 WavData & out,
                 std::string & errorOut);

} // namespace js8decode
