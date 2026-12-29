/**
 * @file src/platform/windows/clipboard.cpp
 * @brief Clipboard access on Windows.
 */

// standard includes
#include <cstring>
#include <memory>
#include <string>

// platform includes
#include <Windows.h>

// local includes
#include "src/clipboard.h"

namespace clipboard {
  namespace {
    /**
     * @brief Closes the clipboard at the end of a scope.
     */
    struct closer_t {
      ~closer_t() {
        CloseClipboard();
      }
    };

    /**
     * @brief Check a DWORD format by which programs allow or forbid copies elsewhere.
     *
     * @param name Name of the registered format.
     * @return `true` when the format is there and says 0.
     */
    bool is_denied_by(const wchar_t *name) {
      const auto format = RegisterClipboardFormatW(name);
      if (!format || !IsClipboardFormatAvailable(format)) {
        return false;
      }

      // Anything we can't read counts as a no
      const auto data = GetClipboardData(format);
      if (!data || GlobalSize(data) < sizeof(DWORD)) {
        return true;
      }
      const auto value = GlobalLock(data);
      if (!value) {
        return true;
      }
      DWORD allowed;
      std::memcpy(&allowed, value, sizeof(allowed));
      GlobalUnlock(data);
      return allowed == 0;
    }

    /**
     * @brief Check whether the owner marked the clipboard as private, as password managers do.
     *
     * The clipboard must be open.
     *
     * @return `true` when it must not leave this computer.
     */
    bool is_private() {
      for (const auto name : {L"ExcludeClipboardContentFromMonitorProcessing", L"Clipboard Viewer Ignore"}) {
        const auto format = RegisterClipboardFormatW(name);
        if (format && IsClipboardFormatAvailable(format)) {
          return true;
        }
      }
      return is_denied_by(L"CanIncludeInClipboardHistory") || is_denied_by(L"CanUploadToCloudClipboard");
    }

    read_e read(std::string &text) {
      if (!OpenClipboard(nullptr)) {
        return read_e::busy;
      }
      const closer_t closer;

      if (is_private() || !IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        return read_e::skipped;
      }
      const auto data = GetClipboardData(CF_UNICODETEXT);
      if (!data) {
        return read_e::skipped;
      }
      const auto wide = static_cast<const wchar_t *>(GlobalLock(data));
      if (!wide) {
        return read_e::skipped;
      }

      // UTF-8 never has fewer bytes than UTF-16 has units, so longer texts can't fit
      const auto length = wcsnlen(wide, GlobalSize(data) / sizeof(wchar_t));
      int bytes = 0;
      if (length > 0 && length <= MAX_TEXT_LENGTH) {
        bytes = WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(length), nullptr, 0, nullptr, nullptr);
      }
      const bool fits = bytes > 0 && static_cast<std::size_t>(bytes) <= MAX_TEXT_LENGTH;
      if (fits) {
        text.resize(bytes);
        WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(length), text.data(), bytes, nullptr, nullptr);
      }
      GlobalUnlock(data);
      return fits ? read_e::text : read_e::skipped;
    }

    bool write(const std::string &text) {
      const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
      if (length <= 0) {
        return false;
      }

      std::unique_ptr<void, decltype(&GlobalFree)> memory {GlobalAlloc(GMEM_MOVEABLE, (length + 1) * sizeof(wchar_t)), GlobalFree};
      if (!memory) {
        return false;
      }
      const auto wide = static_cast<wchar_t *>(GlobalLock(memory.get()));
      if (!wide) {
        return false;
      }
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), wide, length);
      wide[length] = L'\0';
      GlobalUnlock(memory.get());

      // The clipboard needs an owner window to be written. It only exists during the write, because
      // this thread doesn't process the messages that Windows sends to a clipboard owner.
      const auto window = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
      if (!window) {
        return false;
      }

      bool written = false;
      for (int attempt = 0; attempt < 20; ++attempt) {
        if (OpenClipboard(window)) {
          const closer_t closer;
          written = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory.get());
          break;
        }
        Sleep(10);
      }
      if (written) {
        memory.release();  // It belongs to the clipboard now
      }
      DestroyWindow(window);
      return written;
    }
  }  // namespace

  bool is_supported() {
    return true;
  }

  backend_t system_backend() {
    return {
      [] {
        return static_cast<std::uint32_t>(GetClipboardSequenceNumber());
      },
      read,
      write,
    };
  }
}  // namespace clipboard
