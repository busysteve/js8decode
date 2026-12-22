#include "AudioInput.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>

#include <pulse/error.h>
#include <pulse/pulseaudio.h>
#include <pulse/simple.h>

namespace js8decode
{

namespace
{

// 49-tap FIR lowpass filter coefficients from JS8Call's Detector.cpp
// (fs = 48000 Hz, fc = 4500 Hz, fstop = 6000 Hz, fout = 12000 Hz).
constexpr std::array<float, FirDownsampler::NTAPS> LOWPASS = {
     0.000861074040f,  0.010051920210f,  0.010161983649f,  0.011363155076f,
     0.008706594219f,  0.002613872664f, -0.005202883094f, -0.011720748164f,
    -0.013752163325f, -0.009431602741f,  0.000539063909f,  0.012636767098f,
     0.021494659597f,  0.021951235065f,  0.011564169382f, -0.007656470131f,
    -0.028965787341f, -0.042637874109f, -0.039203309748f, -0.013153301537f,
     0.034320769178f,  0.094717832646f,  0.154224604789f,  0.197758325022f,
     0.213715139513f,  0.197758325022f,  0.154224604789f,  0.094717832646f,
     0.034320769178f, -0.013153301537f, -0.039203309748f, -0.042637874109f,
    -0.028965787341f, -0.007656470131f,  0.011564169382f,  0.021951235065f,
     0.021494659597f,  0.012636767098f,  0.000539063909f, -0.009431602741f,
    -0.013752163325f, -0.011720748164f, -0.005202883094f,  0.002613872664f,
     0.008706594219f,  0.011363155076f,  0.010161983649f,  0.010051920210f,
     0.000861074040f
};

inline std::int16_t clampInt16(float value)
{
    long const rounded = std::lround(value);
    return static_cast<std::int16_t>(
        std::clamp<long>(rounded,
                         std::numeric_limits<std::int16_t>::min(),
                         std::numeric_limits<std::int16_t>::max()));
}

inline std::int16_t extractChannel(std::int16_t const * frame,
                                   unsigned int channels,
                                   ChannelMode mode)
{
    if (channels == 1)
    {
        return frame[0];
    }
    switch (mode)
    {
        case ChannelMode::Left:
            return frame[0];
        case ChannelMode::Right:
            return frame[1];
        case ChannelMode::Mix:
        case ChannelMode::Mono:
        default:
        {
            std::int32_t const sum = static_cast<std::int32_t>(frame[0])
                                   + static_cast<std::int32_t>(frame[1]);
            return static_cast<std::int16_t>(sum / 2);
        }
    }
}

struct PulseListState
{
    pa_mainloop * mainloop = nullptr;
    std::vector<PulseSourceInfo> sources;
    std::string defaultSource;
    std::string error;
    bool serverInfoDone = false;
    bool sourceListDone = false;
    bool failed = false;
};

void onServerInfo(pa_context * /*ctx*/, pa_server_info const * info, void * userdata)
{
    auto * state = static_cast<PulseListState *>(userdata);
    if (info && info->default_source_name)
    {
        state->defaultSource = info->default_source_name;
    }
    state->serverInfoDone = true;
    if (state->serverInfoDone && state->sourceListDone)
    {
        pa_mainloop_quit(state->mainloop, 0);
    }
}

void onSourceInfo(pa_context * /*ctx*/, pa_source_info const * info, int eol, void * userdata)
{
    auto * state = static_cast<PulseListState *>(userdata);
    if (eol < 0)
    {
        state->failed = true;
        state->error = "Failed to enumerate PulseAudio sources";
        pa_mainloop_quit(state->mainloop, 1);
        return;
    }
    if (eol > 0)
    {
        state->sourceListDone = true;
        if (state->serverInfoDone && state->sourceListDone)
        {
            pa_mainloop_quit(state->mainloop, 0);
        }
        return;
    }
    if (info)
    {
        PulseSourceInfo src;
        src.name = info->name ? info->name : "";
        src.description = info->description ? info->description : "";
        src.sampleRate = info->sample_spec.rate;
        src.channels = info->sample_spec.channels;
        src.isMonitor = (info->monitor_of_sink != PA_INVALID_INDEX);
        state->sources.push_back(std::move(src));
    }
}

void onContextState(pa_context * ctx, void * userdata)
{
    auto * state = static_cast<PulseListState *>(userdata);
    switch (pa_context_get_state(ctx))
    {
        case PA_CONTEXT_READY:
        {
            pa_operation * op1 = pa_context_get_server_info(ctx, onServerInfo, userdata);
            if (op1) pa_operation_unref(op1);
            pa_operation * op2 = pa_context_get_source_info_list(ctx, onSourceInfo, userdata);
            if (op2) pa_operation_unref(op2);
            break;
        }
        case PA_CONTEXT_FAILED:
            state->failed = true;
            state->error = pa_strerror(pa_context_errno(ctx));
            pa_mainloop_quit(state->mainloop, 1);
            break;
        case PA_CONTEXT_TERMINATED:
            pa_mainloop_quit(state->mainloop, 0);
            break;
        default:
            break;
    }
}

} // namespace

std::vector<PulseSourceInfo> listPulseSources(std::string & errorOut)
{
    errorOut.clear();
    PulseListState state;

    state.mainloop = pa_mainloop_new();
    if (!state.mainloop)
    {
        errorOut = "Failed to create PulseAudio mainloop";
        return {};
    }

    pa_mainloop_api * api = pa_mainloop_get_api(state.mainloop);
    pa_context * ctx = pa_context_new(api, "js8decode");
    if (!ctx)
    {
        pa_mainloop_free(state.mainloop);
        errorOut = "Failed to create PulseAudio context";
        return {};
    }

    pa_context_set_state_callback(ctx, onContextState, &state);
    if (pa_context_connect(ctx, nullptr, PA_CONTEXT_NOFLAGS, nullptr) < 0)
    {
        errorOut = pa_strerror(pa_context_errno(ctx));
        pa_context_unref(ctx);
        pa_mainloop_free(state.mainloop);
        return {};
    }

    int ret = 0;
    pa_mainloop_run(state.mainloop, &ret);

    pa_context_disconnect(ctx);
    pa_context_unref(ctx);
    pa_mainloop_free(state.mainloop);

    if (state.failed)
    {
        errorOut = state.error;
        return {};
    }

    for (auto & src : state.sources)
    {
        if (!state.defaultSource.empty() && src.name == state.defaultSource)
        {
            src.isDefault = true;
        }
    }

    return state.sources;
}

FirDownsampler::FirDownsampler()
    : m_w(LOWPASS.data())
    , m_t(Vector::Zero())
{}

void FirDownsampler::reset()
{
    m_t.setZero();
}

std::int16_t FirDownsampler::downSample(std::int16_t const * samples4)
{
    m_t.head(SHIFT) = m_t.segment(NDOWN, SHIFT);
    m_t.tail(NDOWN) = Sample(samples4).cast<float>();
    return clampInt16(m_w.dot(m_t));
}

PulseAudioCapture::~PulseAudioCapture()
{
    close();
}

bool PulseAudioCapture::open(std::string const & device,
                             unsigned int captureRate,
                             ChannelMode channelMode,
                             std::string & errorOut)
{
    close();
    errorOut.clear();

    if (captureRate != 48000 && captureRate != 12000)
    {
        errorOut = "Unsupported capture sample rate (must be 48000 or 12000 Hz)";
        return false;
    }

    m_captureRate = captureRate;
    m_channelMode = channelMode;
    m_channels = (channelMode == ChannelMode::Mono) ? 1U : 2U;
    m_downsampler.reset();

    pa_sample_spec spec{};
    spec.format = PA_SAMPLE_S16LE;
    spec.rate = m_captureRate;
    spec.channels = static_cast<std::uint8_t>(m_channels);

    // Configure moderate buffer attributes (~100 ms fragments) for low-latency
    // reliable capture without dropouts.
    pa_buffer_attr attr{};
    attr.maxlength = static_cast<std::uint32_t>(-1);
    attr.fragsize = static_cast<std::uint32_t>((m_captureRate / 10) * m_channels * sizeof(std::int16_t));
    attr.tlength = static_cast<std::uint32_t>(-1);
    attr.prebuf = static_cast<std::uint32_t>(-1);
    attr.minreq = static_cast<std::uint32_t>(-1);

    int paError = 0;
    char const * devPtr = device.empty() ? nullptr : device.c_str();
    m_pa = pa_simple_new(nullptr,
                         "js8decode",
                         PA_STREAM_RECORD,
                         devPtr,
                         "JS8 Audio Input",
                         &spec,
                         nullptr,
                         &attr,
                         &paError);
    if (!m_pa)
    {
        errorOut = std::string("PulseAudio pa_simple_new failed: ") + pa_strerror(paError);
        return false;
    }

    return true;
}

void PulseAudioCapture::close()
{
    if (m_pa)
    {
        pa_simple_free(m_pa);
        m_pa = nullptr;
    }
}

bool PulseAudioCapture::read12kSamples(std::int16_t * outBuffer,
                                       std::size_t outCount,
                                       std::string & errorOut)
{
    if (!m_pa)
    {
        errorOut = "PulseAudio stream is not open";
        return false;
    }

    std::size_t const factor = (m_captureRate == 48000) ? FirDownsampler::NDOWN : 1U;
    std::size_t const inputFrames = outCount * factor;
    std::size_t const inputSamples = inputFrames * m_channels;

    if (m_rawBuf.size() < inputSamples)
    {
        m_rawBuf.resize(inputSamples);
    }

    int paError = 0;
    if (pa_simple_read(m_pa,
                       m_rawBuf.data(),
                       inputSamples * sizeof(std::int16_t),
                       &paError) < 0)
    {
        errorOut = std::string("PulseAudio read failed: ") + pa_strerror(paError);
        return false;
    }

    if (factor == 1)
    {
        if (m_channels == 1)
        {
            std::memcpy(outBuffer, m_rawBuf.data(), outCount * sizeof(std::int16_t));
        }
        else
        {
            for (std::size_t i = 0; i < outCount; ++i)
            {
                outBuffer[i] = extractChannel(&m_rawBuf[i * m_channels], m_channels, m_channelMode);
            }
        }
        return true;
    }

    // 48 kHz -> 12 kHz via 49-tap lowpass FIR decimation
    if (m_channels == 1)
    {
        for (std::size_t i = 0; i < outCount; ++i)
        {
            outBuffer[i] = m_downsampler.downSample(&m_rawBuf[i * FirDownsampler::NDOWN]);
        }
    }
    else
    {
        if (m_monoBuf.size() < inputFrames)
        {
            m_monoBuf.resize(inputFrames);
        }
        for (std::size_t i = 0; i < inputFrames; ++i)
        {
            m_monoBuf[i] = extractChannel(&m_rawBuf[i * m_channels], m_channels, m_channelMode);
        }
        for (std::size_t i = 0; i < outCount; ++i)
        {
            outBuffer[i] = m_downsampler.downSample(&m_monoBuf[i * FirDownsampler::NDOWN]);
        }
    }

    return true;
}

bool loadWavFile(std::string const & path,
                 ChannelMode channelMode,
                 WavData & out,
                 std::string & errorOut)
{
    errorOut.clear();
    out = {};

    std::ifstream ifs(path, std::ios::binary);
    if (!ifs)
    {
        errorOut = "Unable to open WAV file: " + path;
        return false;
    }

    char riffHeader[12];
    if (!ifs.read(riffHeader, sizeof(riffHeader)) ||
        std::memcmp(riffHeader, "RIFF", 4) != 0 ||
        std::memcmp(riffHeader + 8, "WAVE", 4) != 0)
    {
        errorOut = "Invalid WAV file header: " + path;
        return false;
    }

    auto readU16 = [](std::uint8_t const * p) -> std::uint16_t {
        return static_cast<std::uint16_t>(p[0]) |
               (static_cast<std::uint16_t>(p[1]) << 8);
    };
    auto readU32 = [](std::uint8_t const * p) -> std::uint32_t {
        return static_cast<std::uint32_t>(p[0]) |
               (static_cast<std::uint32_t>(p[1]) << 8) |
               (static_cast<std::uint32_t>(p[2]) << 16) |
               (static_cast<std::uint32_t>(p[3]) << 24);
    };

    bool foundFmt = false;
    bool foundData = false;
    std::uint16_t audioFormat = 0;
    std::uint16_t numChannels = 0;
    std::uint32_t sampleRate = 0;
    std::uint16_t bitsPerSample = 0;
    std::vector<std::int16_t> rawPcm;

    while (ifs && (!foundFmt || !foundData))
    {
        std::uint8_t chunkHeader[8];
        if (!ifs.read(reinterpret_cast<char *>(chunkHeader), sizeof(chunkHeader)))
        {
            break;
        }
        std::uint32_t const chunkSize = readU32(chunkHeader + 4);

        if (std::memcmp(chunkHeader, "fmt ", 4) == 0)
        {
            if (chunkSize < 16)
            {
                errorOut = "Truncated WAV fmt chunk";
                return false;
            }
            std::vector<std::uint8_t> fmtBuf(chunkSize);
            if (!ifs.read(reinterpret_cast<char *>(fmtBuf.data()), chunkSize))
            {
                errorOut = "Unexpected EOF in WAV fmt chunk";
                return false;
            }
            audioFormat = readU16(fmtBuf.data());
            numChannels = readU16(fmtBuf.data() + 2);
            sampleRate = readU32(fmtBuf.data() + 4);
            bitsPerSample = readU16(fmtBuf.data() + 14);
            foundFmt = true;
        }
        else if (std::memcmp(chunkHeader, "data", 4) == 0)
        {
            if (chunkSize % 2 != 0)
            {
                errorOut = "Odd byte size in 16-bit WAV data chunk";
                return false;
            }
            rawPcm.resize(chunkSize / sizeof(std::int16_t));
            if (!ifs.read(reinterpret_cast<char *>(rawPcm.data()), chunkSize))
            {
                // Allow slightly truncated files by trimming to actual bytes read
                std::size_t const gotSamples = static_cast<std::size_t>(ifs.gcount()) / sizeof(std::int16_t);
                rawPcm.resize(gotSamples);
            }
            foundData = true;
        }
        else
        {
            ifs.seekg(static_cast<std::streamoff>(chunkSize), std::ios::cur);
        }

        // RIFF chunks are padded to even byte boundaries.
        if (chunkSize & 1U)
        {
            ifs.seekg(1, std::ios::cur);
        }
    }

    if (!foundFmt || !foundData)
    {
        errorOut = "WAV file missing fmt or data chunk";
        return false;
    }

    if (audioFormat != 1 || bitsPerSample != 16)
    {
        errorOut = "Only 16-bit PCM WAV files are supported";
        return false;
    }

    if (numChannels != 1 && numChannels != 2)
    {
        errorOut = "Only mono or stereo WAV files are supported";
        return false;
    }

    if (sampleRate != 12000 && sampleRate != 48000)
    {
        errorOut = "Only 12000 Hz or 48000 Hz WAV files are supported (got "
                 + std::to_string(sampleRate) + " Hz)";
        return false;
    }

    out.originalSampleRate = sampleRate;
    out.originalChannels = numChannels;

    std::size_t const numFrames = rawPcm.size() / numChannels;
    std::vector<std::int16_t> mono(numFrames);
    if (numChannels == 1)
    {
        mono = std::move(rawPcm);
    }
    else
    {
        for (std::size_t i = 0; i < numFrames; ++i)
        {
            mono[i] = extractChannel(&rawPcm[i * numChannels], numChannels, channelMode);
        }
    }

    if (sampleRate == 12000)
    {
        out.samples12k = std::move(mono);
    }
    else
    {
        FirDownsampler ds;
        std::size_t const outCount = mono.size() / FirDownsampler::NDOWN;
        out.samples12k.resize(outCount);
        for (std::size_t i = 0; i < outCount; ++i)
        {
            out.samples12k[i] = ds.downSample(&mono[i * FirDownsampler::NDOWN]);
        }
    }

    return true;
}

} // namespace js8decode
