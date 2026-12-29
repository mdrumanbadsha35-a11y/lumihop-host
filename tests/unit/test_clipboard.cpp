/**
 * @file tests/unit/test_clipboard.cpp
 * @brief Test src/clipboard.*
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

// local includes
#include <src/clipboard.h>

using namespace std::literals;

namespace {
  /**
   * @brief Clipboard in memory, so that tests never touch the real one.
   */
  struct fake_clipboard_t {
    std::mutex mutex;
    std::string text = "copied before the stream";
    std::uint32_t sequence = 1;
    clipboard::read_e result = clipboard::read_e::text;
    int writes = 0;

    void copy(std::string value, clipboard::read_e read_result = clipboard::read_e::text) {
      std::lock_guard lock {mutex};
      text = std::move(value);
      result = read_result;
      ++sequence;
    }

    clipboard::backend_t backend() {
      return {
        [this] {
          std::lock_guard lock {mutex};
          return sequence;
        },
        [this](std::string &out) {
          std::lock_guard lock {mutex};
          out = text;
          return result;
        },
        [this](const std::string &value) {
          std::lock_guard lock {mutex};
          text = value;
          result = clipboard::read_e::text;
          ++sequence;
          ++writes;
          return true;
        },
      };
    }

    int write_count() {
      std::lock_guard lock {mutex};
      return writes;
    }
  };

  std::optional<std::string> wait_for_local(clipboard::sync_t &sync, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
      if (auto text = sync.take_local()) {
        return text;
      }
      std::this_thread::sleep_for(1ms);
    }
    return std::nullopt;
  }

  std::vector<std::string> chunks_of(std::uint32_t id, const std::string &text) {
    clipboard::chunker_t chunker {id, text};
    std::vector<std::string> chunks;
    while (!chunker.done()) {
      chunks.push_back(chunker.next());
    }
    return chunks;
  }
}  // namespace

/**
 * @brief The header is a protocol: these bytes must match moonlight-common-c.
 */
TEST(ClipboardProtocolTest, HeaderBytes) {
  const auto chunks = chunks_of(0x01020304, "hi");
  ASSERT_EQ(chunks.size(), 1);
  EXPECT_EQ(chunks[0], "\x01\x01\x00\x00\x04\x03\x02\x01\x02\x00\x00\x00\x00\x00\x00\x00hi"s);
}

TEST(ClipboardProtocolTest, RoundTripsAllSizes) {
  for (const std::size_t size : {std::size_t {1}, clipboard::CHUNK_SIZE - 1, clipboard::CHUNK_SIZE, clipboard::CHUNK_SIZE + 1, clipboard::MAX_TEXT_LENGTH}) {
    SCOPED_TRACE(size);
    std::string text(size, 'x');
    for (std::size_t i = 0; i < size; ++i) {
      text[i] = static_cast<char>('a' + i % 23);
    }

    clipboard::assembler_t assembler;
    const auto chunks = chunks_of(7, text);
    EXPECT_EQ(chunks.size(), (size + clipboard::CHUNK_SIZE - 1) / clipboard::CHUNK_SIZE);
    for (std::size_t i = 0; i + 1 < chunks.size(); ++i) {
      ASSERT_FALSE(assembler.add(chunks[i]));
    }
    EXPECT_EQ(assembler.add(chunks.back()), text);
  }
}

TEST(ClipboardProtocolTest, NewTextReplacesPartialOne) {
  const auto old_chunks = chunks_of(1, std::string(clipboard::CHUNK_SIZE * 2, 'o'));
  const auto new_chunks = chunks_of(2, "new");
  clipboard::assembler_t assembler;
  EXPECT_FALSE(assembler.add(old_chunks[0]));
  EXPECT_EQ(assembler.add(new_chunks[0]), "new");
  EXPECT_FALSE(assembler.add(old_chunks[1]));
}

TEST(ClipboardProtocolTest, RejectsBadMessages) {
  const auto chunks = chunks_of(1, std::string(clipboard::CHUNK_SIZE * 3, 'x'));
  clipboard::assembler_t assembler;

  EXPECT_FALSE(assembler.add(""));
  EXPECT_FALSE(assembler.add(std::string(clipboard::HEADER_SIZE, '\1')));

  // A missing chunk ends the transfer
  EXPECT_FALSE(assembler.add(chunks[0]));
  EXPECT_FALSE(assembler.add(chunks[2]));
  EXPECT_FALSE(assembler.add(chunks[1]));
  EXPECT_FALSE(assembler.add(chunks[2]));

  // More data than announced
  auto oversized = chunks_of(3, "ab")[0] + "c";
  EXPECT_FALSE(assembler.add(oversized));

  // Announces more than the limit
  auto huge = chunks_of(4, "ab")[0];
  huge[11] = '\x7f';
  EXPECT_FALSE(assembler.add(huge));

  // Still works afterwards
  EXPECT_EQ(assembler.add(chunks_of(5, "ok")[0]), "ok");
}

TEST(ClipboardSyncTest, ReportsOnlyNewCopies) {
  fake_clipboard_t fake;
  clipboard::sync_t sync {fake.backend(), 1ms};
  EXPECT_FALSE(wait_for_local(sync, 50ms));

  fake.copy("first");
  EXPECT_EQ(wait_for_local(sync, 2s), "first");
  EXPECT_FALSE(wait_for_local(sync, 50ms));

  // Copying the same text again counts, because the other side may have changed meanwhile
  fake.copy("first");
  EXPECT_EQ(wait_for_local(sync, 2s), "first");
}

TEST(ClipboardSyncTest, DoesNotSendTextBack) {
  fake_clipboard_t fake;
  clipboard::sync_t sync {fake.backend(), 1ms};

  sync.set_remote("from the client");
  EXPECT_FALSE(wait_for_local(sync, 50ms));
  EXPECT_EQ(fake.write_count(), 1);

  // A clipboard manager that writes the same text again must not cause a loop
  fake.copy("from the client");
  EXPECT_FALSE(wait_for_local(sync, 50ms));

  fake.copy("from the host");
  EXPECT_EQ(wait_for_local(sync, 2s), "from the host");
}

TEST(ClipboardSyncTest, DoesNotLoopThroughAnotherWatcher) {
  // Two computers that stream each other have two watchers on each clipboard
  fake_clipboard_t fake;
  clipboard::sync_t first {fake.backend(), 1ms};
  clipboard::sync_t second {fake.backend(), 1ms};

  first.set_remote("same");
  EXPECT_EQ(wait_for_local(second, 2s), "same");

  second.set_remote("same");
  EXPECT_FALSE(wait_for_local(first, 50ms));
  EXPECT_EQ(fake.write_count(), 1);
}

TEST(ClipboardSyncTest, SkipsPrivateText) {
  fake_clipboard_t fake;
  clipboard::sync_t sync {fake.backend(), 1ms};
  fake.copy("password", clipboard::read_e::skipped);
  EXPECT_FALSE(wait_for_local(sync, 50ms));
  fake.copy("public");
  EXPECT_EQ(wait_for_local(sync, 2s), "public");
}

TEST(ClipboardSyncTest, KeepsCopiesWhileOff) {
  fake_clipboard_t fake;
  clipboard::sync_t sync {fake.backend(), 1ms, false};

  fake.copy("before");
  EXPECT_FALSE(wait_for_local(sync, 50ms));
  sync.set_remote("ignored");
  EXPECT_FALSE(wait_for_local(sync, 50ms));
  EXPECT_EQ(fake.write_count(), 0);

  // Turning it on must not send what was copied before
  sync.set_active(true);
  EXPECT_FALSE(wait_for_local(sync, 50ms));
  fake.copy("on");
  EXPECT_EQ(wait_for_local(sync, 2s), "on");

  sync.set_active(false);
  fake.copy("off again");
  EXPECT_FALSE(wait_for_local(sync, 50ms));
}

TEST(ClipboardProtocolTest, ParsesState) {
  const auto header = "\x01\x02\x00\x00\x01\x00\x00\x00\x01\x00\x00\x00\x00\x00\x00\x00"s;
  EXPECT_EQ(clipboard::parse_state(header + "\x01"s), true);
  EXPECT_EQ(clipboard::parse_state(header + "\x00"s), false);
  EXPECT_FALSE(clipboard::parse_state(header));
  EXPECT_FALSE(clipboard::parse_state(chunks_of(1, "x")[0]));

  // It doesn't disturb a text in progress
  const auto chunks = chunks_of(1, std::string(clipboard::CHUNK_SIZE + 1, 'x'));
  clipboard::assembler_t assembler;
  EXPECT_FALSE(assembler.add(chunks[0]));
  EXPECT_FALSE(assembler.add(header + "\x01"s));
  EXPECT_TRUE(assembler.add(chunks[1]));
}

TEST(ClipboardSyncTest, RetriesWhileBusy) {
  fake_clipboard_t fake;
  clipboard::sync_t sync {fake.backend(), 10ms};
  fake.copy("later", clipboard::read_e::busy);
  EXPECT_FALSE(wait_for_local(sync, 50ms));
  {
    std::lock_guard lock {fake.mutex};
    fake.result = clipboard::read_e::text;
  }
  EXPECT_EQ(wait_for_local(sync, 2s), "later");
}

TEST(ClipboardSyncTest, StopsQuickly) {
  fake_clipboard_t fake;
  const auto start = std::chrono::steady_clock::now();
  {
    clipboard::sync_t sync {fake.backend(), 1h};
  }
  EXPECT_LT(std::chrono::steady_clock::now() - start, 1s);
}
