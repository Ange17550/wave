#pragma once

#include <string>

namespace wave {

// Reads current CF_UNICODETEXT from Windows clipboard as UTF-8.
// Returns true if text is non-empty and different from empty.
bool readClipboardTextUtf8(std::string& outText);

// Writes UTF-8 text to Windows clipboard as CF_UNICODETEXT.
bool writeClipboardTextUtf8(const std::string& text);

} // namespace wave
