#pragma once

#include <string>

#include "DecoderSession.hpp"
#include "Options.hpp"

namespace js8decode
{

std::string formatRecord(DecodedRecord const & rec, OutputFormat format);
std::string escapeJson(std::string const & s);

} // namespace js8decode
