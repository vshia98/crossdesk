/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-16
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _FILE_TRANSFER_CORE_H_
#define _FILE_TRANSFER_CORE_H_

#include <file_transfer_format.h>
#include "file_resume.h"
#include "file_rename_exclusive.h"
#include <stream_names.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <utility>

namespace crossdesk::file_transfer {

// UI, RTC peers and platform permissions stay in the adapters. Only mobile
// adapters transfer ownership of disposable picker copies to this engine.
struct Options {
  bool remove_source = false;
  bool receive_subdirectory = false;
  size_t max_incoming = 0;
};

enum class Status { Idle, Sending, Completed, Failed, Cancelled };
struct SendState {
  uint32_t id = 0;
  uint64_t total = 0, acknowledged = 0;
  Status status = Status::Idle;
};

enum class ReceiveStatus { Receiving, Completed, Failed, Cancelled };
struct ReceiveState {
  uint32_t id = 0;
  std::string name;
  uint64_t total = 0, received = 0;
  ReceiveStatus status = ReceiveStatus::Receiving;
};

class Session {
 public:
  using Clock = std::chrono::steady_clock;
  using Send = std::function<int(const char*, const char*, size_t)>;
  // Progress callbacks must not reenter the session. Transport callbacks run
  // outside its mutex, allowing immediate/reentrant ACKs and concurrent peers.
  using Progress = std::function<void(const std::string&, double, bool,
                                      const std::string&)>;
  // Exact accepted bytes and terminal state, keyed by this peer's wire ID.
  using ReceiveProgress = std::function<void(const ReceiveState&)>;
  Session(Send send, Progress progress, Options options = {},
          ReceiveProgress receive_progress = {})
      : send_(std::move(send)), progress_(std::move(progress)),
        receive_progress_(std::move(receive_progress)), options_(options) {}
  ~Session() { Clear(); }

  static uint32_t NextFileId() {
    static std::atomic<uint32_t> next{1};
    uint32_t id;
    do { id = next.fetch_add(1); } while (id == 0);
    return id;
  }
  void SetDirectory(std::filesystem::path directory) {
    std::lock_guard<std::mutex> lock(mutex_);
    directory_ = std::move(directory);
  }
  // A browser destination belongs to one wire ID, never to the whole peer.
  // Keep reservations until consumed: other queued files may take hours.
  bool ReserveDirectory(uint32_t id, const std::filesystem::path& directory) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!CanReserve(id))
      return false;
    return destinations_.emplace(id, directory).second;
  }
  std::optional<uint64_t> ReserveResume(uint32_t id, const std::filesystem::path& directory,
      const std::string& peer, const ResumeOffer& offer, std::shared_ptr<ResumeCache> cache) {
    std::lock_guard lock(mutex_);
    if (!CanReserve(id) || options_.receive_subdirectory || !cache || peer.empty() || !offer.Valid())
      return {};
    std::error_code ec;
    const auto canonical = std::filesystem::canonical(directory, ec);
    if (ec || !std::filesystem::is_directory(canonical, ec)) return {};
    ResumeCache::Key key{peer, canonical, offer};
    auto checkpoint = cache->Take(key);
    const auto offset = checkpoint ? checkpoint->bytes : uint64_t{0};
    reservations_.emplace(id, Resume{std::move(cache), std::move(key), std::move(checkpoint)});
    return offset;
  }
  bool Start(const std::filesystem::path& path, const std::string& name,
             Clock::time_point now = Clock::now(), uint32_t id = 0, uint64_t offset = 0) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (closed_ || outgoing_ || !send_ || name.empty() || name.size() > UINT16_MAX) return false;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return false;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || size > INT64_MAX || offset > size) return false;
    Outgoing file;
    file.input.open(path, std::ios::binary);
    if (offset) file.input.seekg(static_cast<std::streamoff>(offset));
    if (!file.input) return false;
    file.sent = file.acked = offset;
    file.id = id ? id : NextFileId();
    file.name = name; file.path = path; file.total = size; file.updated = now;
    state_ = {file.id, size, offset, Status::Sending};
    outgoing_ = std::move(file);
    Notify(name, 0, true, "");
    return true;
  }

  // At most one chunk per pump; bound queued but unacknowledged bytes to 1 MiB.
  bool Pump(Clock::time_point now = Clock::now()) {
    std::vector<FileTransferAck> feedback;
    std::vector<char> chunk;
    uint32_t id = 0;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (closed_) return false;
      for (auto it = cancelled_incoming_.begin(); it != cancelled_incoming_.end();) {
        if (now - it->second >= timeout_) it = cancelled_incoming_.erase(it);
        else ++it;
      }
      for (auto it = incoming_.begin(); it != incoming_.end();) {
        auto& file = it->second;
        if (file.verification) {
          const auto state = file.verification->state.load();
          if (state == ResumeCache::Verification::Pending) {
            if (now - file.updated >= std::chrono::seconds(5)) {
              feedback.push_back({kFileAckMagic, it->first, file.received, file.total, 0});
              file.updated = now;
            }
            ++it;
            continue;
          }
          const bool success = state == ResumeCache::Verification::Matched && Publish(file);
          feedback.push_back({kFileAckMagic, it->first, file.received, file.total, success ? 1u : 2u});
          if (success) Completed(it->first, file);
          else {
            NotifyReceive(it->first, file, ReceiveStatus::Failed);
            Notify(file.name, -1, false, "");
            Remove(file);
          }
          cancelled_incoming_[it->first] = now;
          it = incoming_.erase(it);
          continue;
        }
        if (now - it->second.updated < timeout_) { ++it; continue; }
        feedback.push_back({kFileAckMagic, it->first, it->second.received, it->second.total, 2});
        NotifyReceive(it->first, it->second, ReceiveStatus::Failed);
        Notify(it->second.name, -1, false, "");
        Suspend(it->second);
        cancelled_incoming_[it->first] = now;
        it = incoming_.erase(it);
      }
      if (outgoing_) {
        auto& file = *outgoing_;
        if (now - file.updated >= timeout_) FinishSend(false);
        else if (!file.last && file.sent - file.acked < 1024 * 1024) {
          std::array<char, kFileChunkSize> payload{};
          const auto size = static_cast<uint32_t>((std::min<uint64_t>)(payload.size(), file.total - file.sent));
          if (size) file.input.read(payload.data(), size);
          if (size && file.input.gcount() != size) FinishSend(false);
          else {
            const bool first = file.sent == 0;
            const bool last = file.sent + size == file.total;
            chunk = EncodeFileChunk(file.id, file.sent, file.total, payload.data(), size,
                                    first ? &file.name : nullptr, first, last);
            if (chunk.empty()) FinishSend(false);
            else {
              id = file.id;
              // Reserve before calling transport: an ACK can arrive before Send returns.
              file.sent += size; file.last = last;
            }
          }
        }
      }
    }
    for (const auto& ack : feedback) SendAck(ack);
    if (!chunk.empty() && send_(kFileStream, chunk.data(), chunk.size()) != 0) {
      std::lock_guard<std::mutex> lock(mutex_);
      if (outgoing_ && outgoing_->id == id) FinishSend(false);
    }
    return !chunk.empty();
  }

  void Ack(const char* data, size_t size, Clock::time_point now = Clock::now()) {
    FileTransferAck ack{};
    if (!DecodeFileTransferAck(data, size, &ack)) return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!outgoing_ || ack.file_id != outgoing_->id) return;
    auto& file = *outgoing_;
    if (ack.total_size != file.total || ack.acked_offset > file.sent || (ack.flags & ~3u)) return;
    if (ack.flags & 2) { FinishSend(false); return; }
    if (ack.flags & 1) {
      if (file.last && ack.acked_offset == file.total) {
        state_.acknowledged = file.total;
        FinishSend(true);
      }
      return;
    }
    // An upgraded receiver periodically acknowledges all bytes while its disk
    // checksum is running. Only the commit ACK marks a transfer as complete.
    if (file.last && ack.acked_offset == file.total) file.updated = now;
    if (ack.acked_offset <= file.acked) return;
    file.acked = ack.acked_offset; file.updated = now;
    state_.acknowledged = file.acked;
    Report(file.name, file.acked, file.total, true, file.percent);
  }

  bool Receive(const char* data, size_t size, Clock::time_point now = Clock::now()) {
    FileChunkView chunk;
    if (!DecodeFileChunk(data, size, &chunk)) return false;
    FileTransferAck ack;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (closed_) return false;
      ack = ReceiveLocked(chunk, size, now);
    }
    SendAck(ack);
    return (ack.flags & 2) == 0;
  }
  bool Sending() const { return Snapshot().status == Status::Sending; }
  SendState Snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_;
  }
  // Stop only the outgoing file. Keep the peer usable for subsequent sends.
  // The adapter calls this between pumps; late/reordered chunks are discarded
  // by the receiver's cancellation tombstone.
  bool CancelSend() {
    std::vector<char> packet;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (!outgoing_) return false;
      packet = EncodeFileCancel(outgoing_->id, outgoing_->total);
      FinishSend(false, true);
    }
    if (send_) send_(kFileStream, packet.data(), packet.size());
    return true;
  }
  void CancelReceive(uint32_t id) {
    uint64_t total = 0;
    {
      std::lock_guard lock(mutex_);
      const auto found = incoming_.find(id);
      if (found != incoming_.end()) total = found->second.total;
    }
    const auto packet = EncodeFileCancel(id, total);
    Receive(packet.data(), packet.size());
  }
  // A cancelled connection cannot be restarted by a late data callback.
  void Cancel() {
    std::lock_guard<std::mutex> lock(mutex_);
    closed_ = true;
    if (outgoing_) FinishSend(false);
    for (const auto& [id, file] : incoming_)
      NotifyReceive(id, file, ReceiveStatus::Failed);
    Clear();
  }

 private:
  struct Outgoing {
    uint32_t id = 0;
    std::string name;
    std::filesystem::path path;
    std::ifstream input;
    uint64_t total = 0, sent = 0, acked = 0;
    bool last = false;
    int percent = -1;
    Clock::time_point updated;
  };
  struct Resume {
    std::shared_ptr<ResumeCache> cache;
    ResumeCache::Key key;
    std::optional<ResumeCache::Partial> checkpoint;
  };
  bool CanReserve(uint32_t id) const {
    return !closed_ && id && !incoming_.count(id) && !cancelled_incoming_.count(id) &&
        !destinations_.count(id) && !reservations_.count(id) &&
        destinations_.size() + reservations_.size() < 8192;
  }
  struct Incoming {
    std::string name;
    std::filesystem::path path, partial, folder, directory;
    std::ofstream output;
    std::optional<Resume> resume;
    std::shared_ptr<ResumeCache::Ticket> verification;
    uint64_t total = 0, received = 0;
    bool first = false, last = false;
    std::map<uint64_t, uint64_t> ranges;
    int percent = -1;
    Clock::time_point updated;
  };
  void NotifyReceive(uint32_t id, const Incoming& file, ReceiveStatus status) {
    if (receive_progress_)
      receive_progress_({id, file.name, file.total, file.received, status});
  }
  FileTransferAck ReceiveLocked(const FileChunkView& chunk, size_t size, Clock::time_point now) {
    const auto& h = chunk.header;
    auto it = incoming_.find(h.file_id);
    if (h.flags == kFileCancelFlag) {
      const FileTransferAck ack{kFileAckMagic, h.file_id, 0, h.total_size, 2};
      if (size != sizeof(FileChunkHeader) || h.offset || h.name_len ||
          h.chunk_size || h.total_size > INT64_MAX ||
          (it != incoming_.end() && h.total_size != it->second.total))
        return ack;
      cancelled_incoming_[h.file_id] = now;
      DiscardReservation(h.file_id);
      if (it != incoming_.end()) {
        NotifyReceive(h.file_id, it->second, ReceiveStatus::Cancelled);
        Notify(it->second.name, -1, false, "");
        Remove(it->second);
        incoming_.erase(it);
      }
      return ack;
    }
    // KCP receive callbacks can be reordered. Do not recreate a cancelled
    // staging file or a second notification when an in-flight chunk arrives.
    if (cancelled_incoming_.count(h.file_id))
      return {kFileAckMagic, h.file_id, 0, h.total_size, 2};
    auto reject = [&]() {
      if (it != incoming_.end() || reservations_.count(h.file_id)) cancelled_incoming_[h.file_id] = now;
      DiscardReservation(h.file_id);
      if (it != incoming_.end()) {
        NotifyReceive(h.file_id, it->second, ReceiveStatus::Failed);
        Notify(it->second.name, -1, false, ""); Remove(it->second); incoming_.erase(it);
      } else {
        if (receive_progress_)
          receive_progress_({h.file_id, SafeName(chunk.file_name), h.total_size,
                             0, ReceiveStatus::Failed});
        Notify(SafeName(chunk.file_name), -1, false, "");
      }
      return FileTransferAck{kFileAckMagic, h.file_id, h.offset, h.total_size, 2};
    };
    const bool first = h.flags & 1, last = h.flags & 2;
    if ((h.flags & ~3u) || h.total_size > INT64_MAX || (first && h.offset != 0) ||
        chunk.payload_size > kFileChunkSize || size != sizeof(FileChunkHeader) + h.name_len + chunk.payload_size ||
        (!first && h.name_len) || (!chunk.payload_size && !last) ||
        last != (h.offset + chunk.payload_size == h.total_size) ||
        (it == incoming_.end() && options_.max_incoming && incoming_.size() >= options_.max_incoming))
      return reject();
    if (it == incoming_.end()) {
      Incoming file;
      file.name = SafeName(chunk.file_name); file.total = h.total_size;
      file.directory = directory_.empty() ? std::filesystem::path(".") : directory_;
      if (const auto destination = destinations_.find(h.file_id); destination != destinations_.end()) {
        file.directory = destination->second;
        destinations_.erase(destination);
      }
      if (const auto reserved = reservations_.find(h.file_id); reserved != reservations_.end()) {
        file.resume.emplace(std::move(reserved->second));
        reservations_.erase(reserved);
        file.directory = file.resume->key.directory;
        file.name = SafeName(file.resume->key.offer.name);
        if (h.total_size != file.resume->key.offer.size ||
            (first && chunk.file_name != file.resume->key.offer.name)) {
          if (file.resume->checkpoint) file.resume->checkpoint->Remove();
          return reject();
        }
      }
      std::error_code ec;
      std::filesystem::create_directories(file.directory, ec);
      if (ec || (directory_.empty() && options_.receive_subdirectory)) {
        if (file.resume && file.resume->checkpoint) file.resume->checkpoint->Remove();
        return reject();
      }
      // Reserve a unique staging directory even when two peers use the same ID.
      static std::atomic<uint64_t> serial{0};
      if (file.resume && file.resume->checkpoint) {
        auto& saved = *file.resume->checkpoint;
        if (!saved.Valid()) { saved.Remove(); return reject(); }
        file.folder = saved.folder;
        file.received = saved.bytes;
        file.first = true;
        file.ranges.emplace(0, saved.bytes);
        file.resume->checkpoint.reset();
      } else {
        for (int attempt = 0; attempt < 100; ++attempt) {
          const auto token = std::to_string(h.file_id) + "-" +
              std::to_string(Clock::now().time_since_epoch().count()) + "-" + std::to_string(++serial);
          file.folder = file.directory / (options_.receive_subdirectory ? token : ".crossdesk-" + token);
          if (std::filesystem::create_directory(file.folder, ec)) break;
          if (ec || attempt == 99) return reject();
        }
      }
      file.partial = file.folder / ".partial";
      file.output.open(file.partial, std::ios::binary | (file.received ? std::ios::in : std::ios::trunc));
      if (!file.output) { Remove(file); return reject(); }
      it = incoming_.emplace(h.file_id, std::move(file)).first;
    }
    auto& file = it->second;
    if (file.verification || h.total_size != file.total || (first && file.first) ||
        (first && file.resume && chunk.file_name != file.resume->key.offer.name) ||
        !AddRange(file, h.offset, h.offset + chunk.payload_size)) return reject();
    if (first) {
      file.first = true; file.name = SafeName(chunk.file_name);
    }
    file.last |= last;
    // KCP's RTP and timer callbacks can race: ACK only contiguous coverage.
    file.received = !file.ranges.empty() && file.ranges.begin()->first == 0 ? file.ranges.begin()->second : 0;
    const bool complete = file.first && file.last && file.received == file.total;
    file.output.seekp(static_cast<std::streamoff>(h.offset));
    file.output.write(chunk.payload, chunk.payload_size);
    if (complete) { file.output.flush(); file.output.close(); }
    if (file.output.fail()) return reject();
    file.updated = now;
    if (complete && file.resume) {
      file.verification = file.resume->cache->Verify(file.partial, file.resume->key.offer.sha256);
      NotifyReceive(h.file_id, file, ReceiveStatus::Receiving);
      return {kFileAckMagic, h.file_id, file.received, file.total, 0};
    }
    if (complete && !Publish(file)) return reject();
    const FileTransferAck ack{kFileAckMagic, h.file_id, file.received, file.total, complete ? 1u : 0u};
    if (complete) {
      Completed(h.file_id, file);
      incoming_.erase(it);
    } else {
      NotifyReceive(h.file_id, file, ReceiveStatus::Receiving);
      Report(file.name, file.received, file.total, false, file.percent);
    }
    return ack;
  }
  void Completed(uint32_t id, const Incoming& file) {
    NotifyReceive(id, file, ReceiveStatus::Completed);
    const auto path = file.path.u8string();
    Notify(file.name, 1, false, std::string(path.begin(), path.end()));
  }
  void DiscardReservation(uint32_t id) {
    destinations_.erase(id);
    const auto reserved = reservations_.find(id);
    if (reserved != reservations_.end()) {
      if (reserved->second.checkpoint) reserved->second.checkpoint->Remove();
      reservations_.erase(reserved);
    }
  }
  static void Suspend(Incoming& file) {
    if (file.verification &&
        file.verification->state.exchange(ResumeCache::Verification::Cancelled) == ResumeCache::Verification::Failed) {
      Remove(file);
      return;
    }
    if (file.output.is_open()) file.output.close();
    if (!file.resume || !file.first || !file.received || file.output.fail()) { Remove(file); return; }
    // Out-of-order writes may extend beyond the contiguous prefix. Only the
    // bytes we can acknowledge survive a reconnect.
    std::error_code ec;
    if (std::filesystem::file_size(file.partial, ec) != file.received && !ec)
      std::filesystem::resize_file(file.partial, file.received, ec);
    if (ec) { Remove(file); return; }
    file.resume->cache->Save(file.resume->key, {file.folder, file.received});
  }
  bool Publish(Incoming& file) {
    std::error_code ec;
    if (options_.receive_subdirectory) {
      file.name = DestinationName(file.folder, file.name, "");
      file.path = file.folder / NamePath(file.name);
      std::filesystem::rename(file.partial, file.path, ec);
      return !ec;
    }
    // Preserve the desktop's flat destination and timestamp suffix on conflict.
    // Hard-link publication is atomic and never overwrites another peer's file.
    const auto stamp = std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    for (unsigned attempt = 0; attempt < 1000; ++attempt) {
      std::string suffix;
      if (attempt) {
        suffix = "_" + stamp;
        if (attempt > 1) suffix += "_" + std::to_string(attempt);
      }
      const auto name = DestinationName(file.directory, file.name, suffix);
      file.path = file.directory / NamePath(name);
      if (file.resume) {
        ec = RenameExclusive(file.partial, file.path);
        if (!ec) { file.name = name; Remove(file); return true; }
        if (ec == std::errc::file_exists) continue;
      }
      std::filesystem::create_hard_link(file.partial, file.path, ec);
      if (!ec) { file.name = name; Remove(file); return true; }
      if (ec == std::errc::file_exists) continue;
      // A verified large transfer is committed from the polling thread. On
      // providers lacking both atomic operations, fail without exposing a
      // partial destination or synchronously copying gigabytes on that thread.
      if (file.resume) return false;
      // Some public folder providers disallow links. Exclusively create the
      // destination so a failed copy can remove only the file we just created.
#if defined(_WIN32)
      std::FILE* output = _wfopen(file.path.c_str(), L"wbx");
#else
      std::FILE* output = std::fopen(file.path.c_str(), "wbx");
#endif
      if (!output) {
        if (errno == EEXIST) continue;
        return false;
      }
      std::ifstream input(file.partial, std::ios::binary);
      bool ok = input.is_open();
      std::array<char, kFileChunkSize> buffer{};
      while (ok && input) {
        input.read(buffer.data(), buffer.size());
        const auto count = static_cast<size_t>(input.gcount());
        if (count && std::fwrite(buffer.data(), 1, count, output) != count) ok = false;
      }
      ok = ok && input.eof() && !input.bad();
      input.close();
      if (std::fclose(output) != 0) ok = false;
      if (!ok) { std::filesystem::remove(file.path, ec); return false; }
      file.name = name;
      Remove(file); return true;
    }
    return false;
  }
  static bool AddRange(Incoming& file, uint64_t start, uint64_t end) {
    if (start == end) return true;
    auto next = file.ranges.lower_bound(start);
    if (next != file.ranges.end() && next->first < end) return false;
    if (next != file.ranges.begin()) {
      auto previous = std::prev(next);
      if (previous->second > start) return false;
      if (previous->second == start) { start = previous->first; file.ranges.erase(previous); }
    }
    if (next != file.ranges.end() && next->first == end) { end = next->second; file.ranges.erase(next); }
    file.ranges.emplace(start, end);
    return file.ranges.size() <= 1024;
  }
  static std::filesystem::path NamePath(const std::string& name) {
#if defined(__cpp_char8_t)
    return std::filesystem::path(std::u8string(name.begin(), name.end()));
#else
    return std::filesystem::u8path(name);
#endif
  }
  static std::string SafeName(std::string name) {
    const auto slash = name.find_last_of("/\\");
    if (slash != std::string::npos) name.erase(0, slash + 1);
    for (auto& ch : name)
      if (static_cast<unsigned char>(ch) < 32 || std::string(":*?\"<>|").find(ch) != std::string::npos) ch = '_';
    while (!name.empty() && (name.back() == '.' || name.back() == ' ')) name.pop_back();
    if (name.empty() || name == ".partial") return "received_file";
    return name;
  }

  // Mounts differ even on the same platform: ext4 counts UTF-8 bytes, while
  // APFS accepts hundreds of bytes in a single Unicode component. Test the
  // actual directory without creating anything. Publication stays exclusive.
  static std::string DestinationName(const std::filesystem::path& directory,
                                     const std::string& name, const std::string& suffix) {
    auto dot = name.rfind('.');
    if (dot == 0 || dot == std::string::npos) dot = name.size();
    std::string stem = name.substr(0, dot), extension = name.substr(dot);
    const auto fits = [&](const std::string& candidate) {
      const auto component = NamePath(candidate);
#if defined(_WIN32)
      if (component.native().size() > 255) return false;
#endif
      std::error_code ec;
      (void)std::filesystem::symlink_status(directory / component, ec);
      return ec != std::errc::filename_too_long;
    };
    auto candidate = stem + suffix + extension;
    if (fits(candidate)) return candidate;

    // Find the longest prefix accepted on this mount, cutting only between
    // complete UTF-8 characters. Reserve the suffix and extension first.
    const auto prefix = [](const std::string& value, const auto& accept) {
      const auto boundary = [&](size_t n) {
        while (n && n < value.size() && (static_cast<unsigned char>(value[n]) & 0xc0) == 0x80) --n;
        return n;
      };
      size_t low = 0, high = value.size();
      while (low < high) {
        const auto mid = low + (high - low + 1) / 2;
        if (accept(value.substr(0, boundary(mid)))) low = mid;
        else high = mid - 1;
      }
      return value.substr(0, boundary(low));
    };
    size_t first = 1;
    while (first < stem.size() && (static_cast<unsigned char>(stem[first]) & 0xc0) == 0x80) ++first;
    const auto first_character = stem.substr(0, first);
    if (!fits(first_character + suffix + extension))
      extension = prefix(extension, [&](const std::string& ext) { return fits(first_character + suffix + ext); });
    stem = prefix(stem, [&](const std::string& part) { return fits(part + suffix + extension); });
    return stem + suffix + extension;
  }
  static void Remove(Incoming& file) {
    if (file.verification &&
        file.verification->state.exchange(ResumeCache::Verification::Cancelled) == ResumeCache::Verification::Pending) {
      // Windows may keep a file locked until an in-flight digest releases its
      // read handle. The worker also drops its ticket after closing that handle.
      file.verification->discard = true;
    }
    if (file.output.is_open()) file.output.close();
    std::error_code ec;
    std::filesystem::remove(file.partial, ec);
    std::filesystem::remove(file.folder, ec);
  }
  void SendAck(const FileTransferAck& ack) {
    if (!send_) return;
    const auto packet = EncodeFileTransferAck(ack);
    send_(kFileFeedbackStream, packet.data(), packet.size());
  }
  void Notify(const std::string& name, double value, bool sending, const std::string& path) {
    if (progress_) progress_(name, value, sending, path);
  }
  void Report(const std::string& name, uint64_t offset, uint64_t total, bool sending, int& previous) {
    const double progress = total ? static_cast<double>(offset) / total : 0;
    const int percent = static_cast<int>(progress * 100);
    if (percent != previous) { previous = percent; Notify(name, (std::min)(progress, .99), sending, ""); }
  }
  void RemoveSource() {
    outgoing_->input.close();
    if (options_.remove_source) {
      std::error_code ec;
      std::filesystem::remove(outgoing_->path, ec);
    }
    outgoing_.reset();
  }
  void FinishSend(bool success, bool cancelled = false) {
    state_.status = success ? Status::Completed
        : cancelled ? Status::Cancelled : Status::Failed;
    Notify(outgoing_->name, success ? 1 : -1, true, "");
    RemoveSource();
  }
  void Clear() {
    if (outgoing_) RemoveSource();
    for (auto& entry : incoming_) Suspend(entry.second);
    for (auto& entry : reservations_) {
      auto& resume = entry.second;
      if (resume.checkpoint) resume.cache->Save(std::move(resume.key), std::move(*resume.checkpoint));
    }
    reservations_.clear();
    incoming_.clear();
    cancelled_incoming_.clear();
    destinations_.clear();
  }
  const std::chrono::seconds timeout_{30};
  mutable std::mutex mutex_;
  Send send_;
  Progress progress_;
  ReceiveProgress receive_progress_;
  Options options_;
  bool closed_ = false;
  SendState state_;
  std::filesystem::path directory_;
  std::optional<Outgoing> outgoing_;
  std::map<uint32_t, Incoming> incoming_;
  std::map<uint32_t, std::filesystem::path> destinations_;
  std::map<uint32_t, Resume> reservations_;
  std::map<uint32_t, Clock::time_point> cancelled_incoming_;
};

}  // namespace crossdesk::file_transfer

#endif
