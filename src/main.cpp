#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <getopt.h>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "AudioInput.hpp"
#include "DecoderSession.hpp"
#include "Options.hpp"
#include "js8/varicode.h"

namespace
{

constexpr char const * APP_VERSION = "0.1.0";

std::atomic<js8decode::DecoderSession *> g_activeSession{nullptr};

void handleSignal(int /*sig*/)
{
    if (auto * session = g_activeSession.load(std::memory_order_acquire))
    {
        session->requestStop();
    }
}

std::string toLower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool parseSubmodes(std::string const & arg, std::vector<int> & out, std::string & err)
{
    out.clear();
    std::stringstream ss(arg);
    std::string token;

    auto addUnique = [&out](int mode) {
        if (std::find(out.begin(), out.end(), mode) == out.end())
        {
            out.push_back(mode);
        }
    };

    while (std::getline(ss, token, ','))
    {
        std::string const t = toLower(token);
        if (t.empty()) continue;

        if (t == "all" || t == "multi")
        {
            addUnique(Varicode::JS8CallNormal);
            addUnique(Varicode::JS8CallFast);
            addUnique(Varicode::JS8CallTurbo);
            addUnique(Varicode::JS8CallSlow);
        }
        else if (t == "normal" || t == "a" || t == "js8a")
        {
            addUnique(Varicode::JS8CallNormal);
        }
        else if (t == "fast" || t == "b" || t == "js8b")
        {
            addUnique(Varicode::JS8CallFast);
        }
        else if (t == "turbo" || t == "c" || t == "js8c")
        {
            addUnique(Varicode::JS8CallTurbo);
        }
        else if (t == "slow" || t == "e" || t == "js8e")
        {
            addUnique(Varicode::JS8CallSlow);
        }
        else if (t == "ultra" || t == "i" || t == "js8i")
        {
            addUnique(Varicode::JS8CallUltra);
        }
        else
        {
            err = "Unknown submode: '" + token + "' (valid: normal/A, fast/B, turbo/C, slow/E, ultra/I, all)";
            return false;
        }
    }

    if (out.empty())
    {
        err = "At least one submode must be specified";
        return false;
    }
    return true;
}

// Parse time offset: integer ms ("1500", "-800", "+250ms") or float seconds ("+1.2s", "-0.5s")
bool parseTimeOffsetMs(std::string const & arg, std::int64_t & outMs, std::string & err)
{
    std::string s = toLower(arg);
    if (s.empty())
    {
        err = "Empty time offset";
        return false;
    }

    bool isSeconds = false;
    if (s.size() > 2 && s.substr(s.size() - 2) == "ms")
    {
        s.resize(s.size() - 2);
    }
    else if (s.size() > 1 && s.back() == 's')
    {
        isSeconds = true;
        s.pop_back();
    }

    char * endPtr = nullptr;
    double const val = std::strtod(s.c_str(), &endPtr);
    if (!endPtr || *endPtr != '\0' || !std::isfinite(val))
    {
        err = "Invalid time offset: '" + arg + "' (examples: 1500, -800ms, +1.5s)";
        return false;
    }

    outMs = static_cast<std::int64_t>(std::llround(isSeconds ? (val * 1000.0) : val));
    return true;
}

void printUsage(char const * prog)
{
    std::fprintf(stdout,
R"(js8decode %s - Command-line receive-only JS8Call decoder (PulseAudio -> stdout)

Usage:
  %s [OPTIONS]

Audio Input Options:
  -d, --device <source>         PulseAudio source name (default: system default)
  -L, --list-devices            List available PulseAudio input sources and exit
  -r, --rate <hz>               Capture sample rate: 48000 (default) or 12000
  -c, --channel <mode>          Channel selection: mono (default), left, right, mix
      --wav <file>              Decode offline from a 16-bit PCM WAV file (12/48 kHz)

Submode & Passband Options:
  -m, --mode <modes>            Comma-separated submodes: normal(A), fast(B), turbo(C),
                                slow(E), ultra(I), or all (default: all = A,B,C,E)
      --freq-min <hz>           Minimum audio decode frequency in Hz (default: 0)
      --freq-max <hz>           Maximum audio decode frequency in Hz (default: 5000)
      --freq-focus <hz>         Priority/focus audio frequency in Hz (default: 1500)
      --dial-freq <hz>          Radio dial frequency in Hz (e.g. 7078000) for RF display
      --min-snr <db>            Only print decodes with SNR >= <db>

Timing Offset Override & Auto-Detect Options:
  -t, --time-offset <offset>    Manual timing offset override relative to system UTC clock
                                in milliseconds (e.g. 1500, -800, -500ms) or seconds (+1.2s)
  -a, --auto-sync               Enable timing offset auto-detect (sliding 1s sync & lock)
      --auto-sync-stop <N>      Stop auto-sync after locking on N decoded signals (0 = continuous)
      --auto-sync-timeout <sec> Stop auto-sync after <sec> seconds (0 = no timeout)
      --auto-sync-max-drift <ms> Clamp auto-detected timing offset to +/-<ms> (0 = +/-period/2)
      --timing <mode>           Decode timing: standard (default) or sliding (every 1s)

Output & Message Options:
  -f, --format <fmt>            Output format on stdout: text (default), alltxt, json, raw
      --reassemble              Also emit reassembled multi-frame messages on completion
      --reassemble-only         Emit only complete/reassembled messages (suppress partial frames)
      --no-dedupe               Disable duplicate frame suppression within half a cycle
      --hide-low-confidence     Suppress low-confidence decodes (quality < 0.17)
      --sync-stats              Log sync candidate & decode stats to stderr
  -v, --verbose                 Verbose diagnostic output to stderr
  -q, --quiet                   Suppress informational status messages on stderr
  -h, --help                    Show this help message and exit
  -V, --version                 Show version information and exit

Examples:
  %s -L
  %s -d alsa_input.usb-Burr-Brown -m normal,slow --freq-min 500 --freq-max 2500
  %s -t -1200 -f json
  %s --auto-sync --auto-sync-stop 3 --dial-freq 7078000
  %s --wav tests/A_2_9.wav -m normal
)",
                 APP_VERSION, prog, prog, prog, prog, prog, prog);
}

enum LongOptId
{
    OPT_WAV = 1000,
    OPT_FREQ_MIN,
    OPT_FREQ_MAX,
    OPT_FREQ_FOCUS,
    OPT_DIAL_FREQ,
    OPT_MIN_SNR,
    OPT_AUTO_SYNC_STOP,
    OPT_AUTO_SYNC_TIMEOUT,
    OPT_AUTO_SYNC_MAX_DRIFT,
    OPT_TIMING,
    OPT_REASSEMBLE,
    OPT_REASSEMBLE_ONLY,
    OPT_NO_DEDUPE,
    OPT_HIDE_LOW_CONF,
    OPT_SYNC_STATS
};

} // namespace

int main(int argc, char ** argv)
{
    js8decode::Options opts;

    static struct option const longOpts[] = {
        {"device",              required_argument, nullptr, 'd'},
        {"list-devices",        no_argument,       nullptr, 'L'},
        {"rate",                required_argument, nullptr, 'r'},
        {"channel",             required_argument, nullptr, 'c'},
        {"wav",                 required_argument, nullptr, OPT_WAV},
        {"mode",                required_argument, nullptr, 'm'},
        {"freq-min",            required_argument, nullptr, OPT_FREQ_MIN},
        {"nfa",                 required_argument, nullptr, OPT_FREQ_MIN},
        {"freq-max",            required_argument, nullptr, OPT_FREQ_MAX},
        {"nfb",                 required_argument, nullptr, OPT_FREQ_MAX},
        {"freq-focus",          required_argument, nullptr, OPT_FREQ_FOCUS},
        {"nfqso",               required_argument, nullptr, OPT_FREQ_FOCUS},
        {"dial-freq",           required_argument, nullptr, OPT_DIAL_FREQ},
        {"min-snr",             required_argument, nullptr, OPT_MIN_SNR},
        {"time-offset",         required_argument, nullptr, 't'},
        {"drift",               required_argument, nullptr, 't'},
        {"auto-sync",           no_argument,       nullptr, 'a'},
        {"auto-sync-stop",      required_argument, nullptr, OPT_AUTO_SYNC_STOP},
        {"auto-sync-timeout",   required_argument, nullptr, OPT_AUTO_SYNC_TIMEOUT},
        {"auto-sync-max-drift", required_argument, nullptr, OPT_AUTO_SYNC_MAX_DRIFT},
        {"timing",              required_argument, nullptr, OPT_TIMING},
        {"format",              required_argument, nullptr, 'f'},
        {"reassemble",          no_argument,       nullptr, OPT_REASSEMBLE},
        {"reassemble-only",     no_argument,       nullptr, OPT_REASSEMBLE_ONLY},
        {"no-dedupe",           no_argument,       nullptr, OPT_NO_DEDUPE},
        {"hide-low-confidence", no_argument,       nullptr, OPT_HIDE_LOW_CONF},
        {"sync-stats",          no_argument,       nullptr, OPT_SYNC_STATS},
        {"verbose",             no_argument,       nullptr, 'v'},
        {"quiet",               no_argument,       nullptr, 'q'},
        {"help",                no_argument,       nullptr, 'h'},
        {"version",             no_argument,       nullptr, 'V'},
        {nullptr, 0, nullptr, 0}
    };

    std::string err;
    int optChar = 0;
    while ((optChar = getopt_long(argc, argv, "d:Lr:c:m:t:af:vqhV", longOpts, nullptr)) != -1)
    {
        switch (optChar)
        {
            case 'd':
                opts.device = optarg;
                break;
            case 'L':
                opts.listDevices = true;
                break;
            case 'r':
            {
                unsigned long const r = std::strtoul(optarg, nullptr, 10);
                if (r != 48000 && r != 12000)
                {
                    std::fprintf(stderr, "Error: --rate must be 48000 or 12000 (got '%s')\n", optarg);
                    return 2;
                }
                opts.sampleRate = static_cast<unsigned int>(r);
                break;
            }
            case 'c':
            {
                std::string const ch = toLower(optarg);
                if (ch == "mono")       opts.channelMode = js8decode::ChannelMode::Mono;
                else if (ch == "left")  opts.channelMode = js8decode::ChannelMode::Left;
                else if (ch == "right") opts.channelMode = js8decode::ChannelMode::Right;
                else if (ch == "mix")   opts.channelMode = js8decode::ChannelMode::Mix;
                else
                {
                    std::fprintf(stderr, "Error: invalid --channel '%s' (valid: mono, left, right, mix)\n", optarg);
                    return 2;
                }
                break;
            }
            case OPT_WAV:
                opts.wavFile = optarg;
                break;
            case 'm':
                if (!parseSubmodes(optarg, opts.submodes, err))
                {
                    std::fprintf(stderr, "Error: %s\n", err.c_str());
                    return 2;
                }
                break;
            case OPT_FREQ_MIN:
                opts.freqMin = std::clamp(std::atoi(optarg), 0, 5000);
                break;
            case OPT_FREQ_MAX:
                opts.freqMax = std::clamp(std::atoi(optarg), 0, 5000);
                break;
            case OPT_FREQ_FOCUS:
                opts.freqFocus = std::clamp(std::atoi(optarg), 0, 5000);
                break;
            case OPT_DIAL_FREQ:
                opts.dialFreqHz = std::strtoull(optarg, nullptr, 10);
                break;
            case OPT_MIN_SNR:
                opts.hasMinSnr = true;
                opts.minSnr = std::atoi(optarg);
                break;
            case 't':
                if (!parseTimeOffsetMs(optarg, opts.timeOffsetMs, err))
                {
                    std::fprintf(stderr, "Error: %s\n", err.c_str());
                    return 2;
                }
                break;
            case 'a':
                opts.autoSync = true;
                break;
            case OPT_AUTO_SYNC_STOP:
                opts.autoSync = true;
                opts.autoSyncStopAfter = std::max(0, std::atoi(optarg));
                break;
            case OPT_AUTO_SYNC_TIMEOUT:
                opts.autoSync = true;
                opts.autoSyncTimeoutSec = std::max(0, std::atoi(optarg));
                break;
            case OPT_AUTO_SYNC_MAX_DRIFT:
                opts.autoSyncMaxDriftMs = std::max<std::int64_t>(0, std::atoll(optarg));
                break;
            case OPT_TIMING:
            {
                std::string const tm = toLower(optarg);
                if (tm == "standard")     opts.timingMode = js8decode::TimingMode::Standard;
                else if (tm == "sliding") opts.timingMode = js8decode::TimingMode::Sliding;
                else
                {
                    std::fprintf(stderr, "Error: invalid --timing '%s' (valid: standard, sliding)\n", optarg);
                    return 2;
                }
                break;
            }
            case 'f':
            {
                std::string const fmt = toLower(optarg);
                if (fmt == "text")        opts.format = js8decode::OutputFormat::Text;
                else if (fmt == "alltxt") opts.format = js8decode::OutputFormat::AllTxt;
                else if (fmt == "json")   opts.format = js8decode::OutputFormat::Json;
                else if (fmt == "raw")    opts.format = js8decode::OutputFormat::Raw;
                else
                {
                    std::fprintf(stderr, "Error: invalid --format '%s' (valid: text, alltxt, json, raw)\n", optarg);
                    return 2;
                }
                break;
            }
            case OPT_REASSEMBLE:
                opts.reassemble = true;
                break;
            case OPT_REASSEMBLE_ONLY:
                opts.reassemble = true;
                opts.reassembleOnly = true;
                break;
            case OPT_NO_DEDUPE:
                opts.dedupe = false;
                break;
            case OPT_HIDE_LOW_CONF:
                opts.showLowConfidence = false;
                break;
            case OPT_SYNC_STATS:
                opts.syncStats = true;
                break;
            case 'v':
                opts.verbose = true;
                break;
            case 'q':
                opts.quiet = true;
                break;
            case 'h':
                printUsage(argv[0]);
                return 0;
            case 'V':
                std::fprintf(stdout, "js8decode %s (based on JS8Call C++ DSP engine)\n", APP_VERSION);
                return 0;
            default:
                std::fprintf(stderr, "Try '%s --help' for more information.\n", argv[0]);
                return 2;
        }
    }

    if (opts.freqMin >= opts.freqMax)
    {
        std::fprintf(stderr, "Error: --freq-min (%d) must be less than --freq-max (%d)\n",
                     opts.freqMin, opts.freqMax);
        return 2;
    }

    if (opts.listDevices)
    {
        std::string listErr;
        auto const sources = js8decode::listPulseSources(listErr);
        if (!listErr.empty())
        {
            std::fprintf(stderr, "Error listing PulseAudio sources: %s\n", listErr.c_str());
            return 1;
        }
        if (sources.empty())
        {
            std::fprintf(stdout, "No PulseAudio sources found.\n");
            return 0;
        }
        for (auto const & s : sources)
        {
            std::fprintf(stdout, "%s %s\n    Description: %s\n    Format: %u Hz, %u ch%s\n",
                         s.isDefault ? "*" : " ",
                         s.name.c_str(),
                         s.description.c_str(),
                         s.sampleRate,
                         static_cast<unsigned int>(s.channels),
                         s.isMonitor ? " [monitor]" : "");
        }
        return 0;
    }

    js8decode::DecoderSession session(opts);
    g_activeSession.store(&session, std::memory_order_release);

    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    int const rc = opts.wavFile.empty()
        ? session.runPulseAudio()
        : session.runWavFile();

    g_activeSession.store(nullptr, std::memory_order_release);
    return rc;
}
