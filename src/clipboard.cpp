#include "clipboard.hpp"

#include <windows.h>
#include <cstring>

namespace wave {

bool readClipboardTextUtf8(std::string& outText) {
    outText.clear();
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        return false;
    }
    if (!OpenClipboard(nullptr)) {
        return false;
    }

    bool ok = false;
    HANDLE hData = GetClipboardData(CF_UNICODETEXT);
    if (hData) {
        const auto* wStr = static_cast<const wchar_t*>(GlobalLock(hData));
        if (wStr) {
            int len = WideCharToMultiByte(CP_UTF8, 0, wStr, -1, nullptr, 0, nullptr, nullptr);
            if (len > 1) {
                outText.resize(static_cast<size_t>(len - 1));
                WideCharToMultiByte(CP_UTF8, 0, wStr, -1, outText.data(), len, nullptr, nullptr);
                ok = true;
            }
            GlobalUnlock(hData);
        }
    }
    CloseClipboard();
    return ok;
}

bool writeClipboardTextUtf8(const std::string& text) {
    int wLen = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    if (wLen <= 0) return false;

    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, static_cast<size_t>(wLen) * sizeof(wchar_t));
    if (!hMem) return false;

    auto* dst = static_cast<wchar_t*>(GlobalLock(hMem));
    if (!dst) {
        GlobalFree(hMem);
        return false;
    }
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, dst, wLen);
    GlobalUnlock(hMem);

    if (!OpenClipboard(nullptr)) {
        GlobalFree(hMem);
        return false;
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_UNICODETEXT, hMem)) {
        CloseClipboard();
        GlobalFree(hMem);
        return false;
    }
    CloseClipboard();
    return true;
}

} // namespace wave
