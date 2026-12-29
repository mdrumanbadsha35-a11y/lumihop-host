/**
 * @file src/clipboard.cpp
 * @brief Definitions for clipboard synchronization with Moonlight clients.
 */

// standard includes
#include <algorithm>
#include <utility>

// local includes
#include "clipboard.h"
#include "logging.h"
#include "platform/common.h"

using namespace std::literals;

namespace clipboard {
  static void append32(std::string &out, std::uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
      out.push_back(static_cast<char>(value >> shift));
    }
  }

  static std::uint32_t read32(std::string_view in, std::size_t pos) {
    std::uint32_t value = 0;
    for (int i = 0; i < 4; ++i) {
      value |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(in[pos + i])) << (8 * i);
    }
    return value;
  }

  chunker_t::chunker_t(std::uint32_t transfer_id, std::string text):
      transfer_id {transfer_id},
      text {std::move(text)} {
  }

  bool chunker_t::done() const {
    return offset >= text.size();
  }

  std::string chunker_t::next() {
    if (done()) {
      return {};
    }

    const auto length = std::min(CHUNK_SIZE, text.size() - offset);
    std::string payload;
    payload.reserve(HEADER_SIZE + length);
    payload.push_back(static_cast<char>(VERSION));
    payload.push_back(static_cast<char>(FORMAT_UTF8));
    payload.append(2, '\0');
    append32(payload, transfer_id);
    append32(payload, static_cast<std::uint32_t>(text.size()));
    append32(payload, static_cast<std::uint32_t>(offset));
    payload.append(text, offset, length);
    offset += length;
    return payload;
  }

  std::optional<std::string> assembler_t::add(std::string_view payload) {
    // Formats and versions we don't know are ignored without disturbing a transfer in progress
    if (payload.size() <= HEADER_SIZE || static_cast<std::uint8_t>(payload[0]) != VERSION || static_cast<std::uint8_t>(payload[1]) != FORMAT_UTF8) {
      return std::nullopt;
    }

    const auto id = read32(payload, 4);
    const std::size_t total = read32(payload, 8);
    const std::size_t offset = read32(payload, 12);
    const auto data = payload.substr(HEADER_SIZE);

    if (offset == 0) {
      text.clear();
      transfer_id = id;
      total_length = total <= MAX_TEXT_LENGTH ? total : 0;
    }

    if (total_length == 0) {
      return std::nullopt;
    }

    if (id != transfer_id || total != total_length || offset != text.size() || data.size() > total - offset) {
      total_length = 0;
      text.clear();
      return std::nullopt;
    }

    text.append(data);
    if (text.size() != total_length) {
      return std::nullopt;
    }

    total_length = 0;
    return std::exchange(text, {});
  }

  std::optional<bool> parse_state(std::string_view payload) {
    if (payload.size() != HEADER_SIZE + 1 || static_cast<std::uint8_t>(payload[0]) != VERSION || static_cast<std::uint8_t>(payload[1]) != FORMAT_STATE) {
      return std::nullopt;
    }
    return payload[HEADER_SIZE] != 0;
  }

  sync_t::sync_t(backend_t backend, std::chrono::milliseconds interval, bool active):
      backend {std::move(backend)},
      interval {interval},
      last_sequence {this->backend.sequence()},
      active {active},
      thread {[this](const std::stop_token &stop) {
        run(stop);
      }} {
  }

  void sync_t::set_active(bool new_active) {
    {
      std::lock_guard lock {mutex};
      active = new_active;
      if (!active) {
        remote.reset();
        local.reset();
      }
    }
    wake.notify_one();
  }

  void sync_t::set_remote(std::string text) {
    {
      std::lock_guard lock {mutex};
      if (!active) {
        return;
      }
      remote = std::move(text);
    }
    wake.notify_one();
  }

  std::optional<std::string> sync_t::take_local() {
    std::lock_guard lock {mutex};
    return std::exchange(local, std::nullopt);
  }

  void sync_t::run(const std::stop_token &stop) {
    constexpr int max_busy_reads = 25;
    constexpr auto echo_time = 1s;

    platf::set_thread_name("clipboard");

    bool was_active = true;
    int busy_reads = 0;
    std::string echo;  // Some programs touch the clipboard right after we set it
    std::chrono::steady_clock::time_point echo_until;

    while (true) {
      std::optional<std::string> incoming;
      {
        std::unique_lock lock {mutex};
        wake.wait_for(lock, stop, interval, [&] {
          return remote.has_value() || active != was_active;
        });
        if (stop.stop_requested()) {
          return;
        }
        incoming = std::exchange(remote, std::nullopt);

        // What was copied while it was off stays here
        if (!active || !was_active) {
          last_sequence = backend.sequence();
          busy_reads = 0;
        }
        was_active = active;
        if (!active) {
          continue;
        }
      }

      if (incoming) {
        // Writing the same text again would bounce it around forever when two computers stream each other
        std::string current;
        const bool has_text = backend.read(current) == read_e::text && current == *incoming;
        if (has_text || backend.write(*incoming)) {
          last_sequence = backend.sequence();
          echo = std::move(*incoming);
          echo_until = std::chrono::steady_clock::now() + echo_time;
          busy_reads = 0;
        } else {
          BOOST_LOG(warning) << "Couldn't put the client's text on the clipboard"sv;
        }
        continue;
      }

      const auto sequence = backend.sequence();
      if (sequence == 0 || sequence == last_sequence) {
        continue;
      }

      std::string text;
      const auto result = backend.read(text);
      if (result == read_e::busy && ++busy_reads < max_busy_reads) {
        continue;
      }

      busy_reads = 0;
      last_sequence = sequence;
      if (result != read_e::text || (text == echo && std::chrono::steady_clock::now() < echo_until)) {
        continue;
      }

      std::lock_guard lock {mutex};
      if (active) {
        local = std::move(text);
      }
    }
  }

#ifndef _WIN32
  bool is_supported() {
    return false;
  }

  backend_t system_backend() {
    return {
      [] {
        return 0u;
      },
      [](std::string &) {
        return read_e::skipped;
      },
      [](const std::string &) {
        return false;
      },
    };
  }
#endif
}  // namespace clipboard
