#include "Formatter.hpp"

#include <cstdio>
#include <iomanip>
#include <sstream>

#include "Clock.hpp"
#include "js8/commons.h"

namespace js8decode
{

std::string escapeJson(std::string const & s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s)
    {
        switch (c)
        {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20)
                {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out += buf;
                }
                else
                {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

std::string formatRecord(DecodedRecord const & rec, OutputFormat format)
{
    auto const hms = decode_time(rec.utc);

    switch (format)
    {
        case OutputFormat::AllTxt:
        {
            std::ostringstream oss;
            oss << rec.utcDate << ' ' << rec.allTxtLine << ' '
                << (rec.isReassembled ? rec.assembledText : rec.text);
            return oss.str();
        }

        case OutputFormat::Raw:
        {
            char buf[256];
            std::snprintf(buf, sizeof(buf),
                          "%s %02d:%02d:%02d %+3d %+5.1f %4d %c  %-12s %d",
                          rec.utcDate.c_str(),
                          hms.hour, hms.minute, hms.second,
                          rec.snr,
                          static_cast<double>(rec.dt),
                          static_cast<int>(rec.freq + 0.5f),
                          rec.submodeChar,
                          rec.rawFrame.c_str(),
                          rec.bits);
            return std::string(buf);
        }

        case OutputFormat::Json:
        {
            std::ostringstream oss;
            oss << '{'
                << "\"timestamp\":\"" << DriftingClock::formatUtcIso(rec.epochMs) << "\","
                << "\"utc\":\"";
            oss << std::setfill('0')
                << std::setw(2) << hms.hour << ':'
                << std::setw(2) << hms.minute << ':'
                << std::setw(2) << hms.second << "\","
                << "\"snr\":" << rec.snr << ','
                << "\"dt\":" << std::fixed << std::setprecision(2) << rec.dt << ','
                << "\"drift_ms\":" << rec.driftMs << ','
                << "\"freq\":" << std::fixed << std::setprecision(1) << rec.freq << ',';
            if (rec.dialFreqHz > 0)
            {
                oss << "\"dial_freq\":" << rec.dialFreqHz << ','
                    << "\"rf_freq\":" << (rec.dialFreqHz + static_cast<std::uint64_t>(rec.freq + 0.5f)) << ',';
            }
            oss << "\"submode\":\"" << escapeJson(rec.submodeName) << "\","
                << "\"submode_char\":\"" << rec.submodeChar << "\","
                << "\"frame\":\"" << escapeJson(rec.rawFrame) << "\","
                << "\"bits\":" << rec.bits << ','
                << "\"frame_type\":\"" << escapeJson(rec.frameTypeName) << "\","
                << "\"quality\":" << std::fixed << std::setprecision(3) << rec.quality << ','
                << "\"low_confidence\":" << (rec.lowConfidence ? "true" : "false") << ','
                << "\"is_heartbeat\":" << (rec.isHeartbeat ? "true" : "false") << ','
                << "\"is_directed\":" << (rec.isDirected ? "true" : "false") << ','
                << "\"is_compound\":" << (rec.isCompound ? "true" : "false") << ',';
            if (!rec.fromCall.empty())
            {
                oss << "\"from\":\"" << escapeJson(rec.fromCall) << "\",";
            }
            if (!rec.toCall.empty())
            {
                oss << "\"to\":\"" << escapeJson(rec.toCall) << "\",";
            }
            if (!rec.cmd.empty())
            {
                oss << "\"cmd\":\"" << escapeJson(rec.cmd) << "\",";
            }
            if (!rec.extra.empty())
            {
                oss << "\"extra\":\"" << escapeJson(rec.extra) << "\",";
            }
            oss << "\"reassembled\":" << (rec.isReassembled ? "true" : "false") << ','
                << "\"text\":\"" << escapeJson(rec.isReassembled ? rec.assembledText : rec.text) << '"'
                << '}';
            return oss.str();
        }

        case OutputFormat::Text:
        default:
        {
            char prefix[160];
            if (rec.dialFreqHz > 0)
            {
                double const rfMhz = (static_cast<double>(rec.dialFreqHz) + rec.freq) / 1e6;
                std::snprintf(prefix, sizeof(prefix),
                              "%s %02d:%02d:%02d  %+3d dB  %+5.1fs  %4d Hz (%.6f MHz)  %c",
                              rec.utcDate.c_str(),
                              hms.hour, hms.minute, hms.second,
                              rec.snr,
                              static_cast<double>(rec.dt),
                              static_cast<int>(rec.freq + 0.5f),
                              rfMhz,
                              rec.submodeChar);
            }
            else
            {
                std::snprintf(prefix, sizeof(prefix),
                              "%s %02d:%02d:%02d  %+3d dB  %+5.1fs  %4d Hz  %c",
                              rec.utcDate.c_str(),
                              hms.hour, hms.minute, hms.second,
                              rec.snr,
                              static_cast<double>(rec.dt),
                              static_cast<int>(rec.freq + 0.5f),
                              rec.submodeChar);
            }

            std::string out(prefix);
            if (rec.isReassembled)
            {
                out += " [MSG] ";
                out += rec.assembledText;
            }
            else
            {
                out += rec.lowConfidence ? " [?] " : "     ";
                out += rec.text;
            }
            return out;
        }
    }
}

} // namespace js8decode
