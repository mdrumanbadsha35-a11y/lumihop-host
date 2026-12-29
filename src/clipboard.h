/**
 * @file src/clipboard.h
 * @brief Declarations for clipboard synchronization with Moonlight clients.
 */
#pragma once

// standard includes
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace clipboard {
  constexpr std::uint16_t PACKET_TYPE = 0x5580;  ///< Control message type, in both directions.
  constexpr std::uint32_t FEATURE_FLAG = 0x01000000;  ///< Feature flag of hosts and clients that synchronize text.
  constexpr std::uint8_t VERSION = 1;  ///< Version of the chunk header.
  constexpr std::uint8_t FORMAT_UTF8 = 1;  ///< Chunk format for UTF-8 text.
  constexpr std::uint8_t FORMAT_STATE = 2;  ///< Format of the client's message that turns synchronization on or off.
  constexpr std::size_t HEADER_SIZE = 16;  ///< Size of the chunk header.
  constexpr std::size_t CHUNK_SIZE = 8192;  ///< Most text bytes in one chunk.
  constexpr std::size_t MAX_TEXT_LENGTH = 1024 * 1024;  ///< Longest text that is synchronized, in UTF-8 bytes.

  /**
   * @brief Splits one text into control message payloads.
   *
   * Every payload starts with a little-endian header: version (1 byte), format (1), reserved (2),
   * transfer ID (4), total length (4) and offset (4). It must match Clipboard.h of moonlight-common-c.
   */
  class chunker_t {
  public:
    /**
     * @brief Prepare a text for sending.
     *
     * @param transfer_id Identifier shared by all chunks of the text.
     * @param text UTF-8 text to send.
     */
    chunker_t(std::uint32_t transfer_id, std::string text);

    /**
     * @brief Check whether every chunk was returned.
     *
     * @return `true` when nothing is left to send.
     */
    bool done() const;

    /**
     * @brief Build the next chunk.
     *
     * @return Payload with header, or an empty string when done.
     */
    std::string next();

  private:
    std::uint32_t transfer_id;
    std::string text;
    std::size_t offset = 0;
  };

  /**
   * @brief Puts received chunks together again.
   */
  class assembler_t {
  public:
    /**
     * @brief Add a received payload.
     *
     * @param payload Payload with header.
     * @return The text when this payload completed it.
     */
    std::optional<std::string> add(std::string_view payload);

  private:
    std::uint32_t transfer_id = 0;
    std::size_t total_length = 0;  // 0 when no transfer is in progress
    std::string text;
  };

  /**
   * @brief Read a message that turns synchronization on or off.
   *
   * @param payload Payload with header.
   * @return The new state, or `std::nullopt` when this is another message.
   */
  std::optional<bool> parse_state(std::string_view payload);

  /**
   * @brief Result of reading the clipboard.
   */
  enum class read_e {
    text,  ///< Text was read.
    skipped,  ///< There is no text, it is too long, or its owner asked not to share it.
    busy,  ///< Another program has the clipboard open.
  };

  /**
   * @brief Access to a clipboard.
   */
  struct backend_t {
    std::function<std::uint32_t()> sequence;  ///< Number that changes with the clipboard, or 0 when it can't be accessed.
    std::function<read_e(std::string &text)> read;  ///< Read UTF-8 text.
    std::function<bool(const std::string &text)> write;  ///< Replace the clipboard with UTF-8 text.
  };

  /**
   * @brief Check whether this platform can synchronize the clipboard.
   *
   * @return `true` when system_backend() works here.
   */
  bool is_supported();

  /**
   * @brief Get access to the clipboard of the operating system.
   *
   * @return Backend for sync_t.
   */
  backend_t system_backend();

  /**
   * @brief Watches the clipboard on its own thread for as long as the object exists.
   *
   * Only what is copied after construction is reported. Text set by set_remote() is not reported back.
   */
  class sync_t {
  public:
    /**
     * @brief Start watching.
     *
     * @param backend Clipboard to use.
     * @param interval Time between checks.
     * @param active Whether to synchronize right away.
     */
    explicit sync_t(backend_t backend, std::chrono::milliseconds interval = std::chrono::milliseconds {200}, bool active = true);

    /**
     * @brief Turn synchronization on or off. What is copied while it is off is never reported.
     *
     * @param active The new state.
     */
    void set_active(bool active);

    /**
     * @brief Put text from the client on the clipboard. Does not wait for it.
     *
     * @param text UTF-8 text.
     */
    void set_remote(std::string text);

    /**
     * @brief Take the newest text copied on this computer.
     *
     * @return Text not returned before, if there is any.
     */
    std::optional<std::string> take_local();

  private:
    void run(const std::stop_token &stop);

    backend_t backend;
    std::chrono::milliseconds interval;
    std::uint32_t last_sequence;
    std::mutex mutex;
    std::condition_variable_any wake;
    bool active;
    std::optional<std::string> remote;
    std::optional<std::string> local;
    std::jthread thread;  // Last, so that it ends before the other members
  };
}  // namespace clipboard
