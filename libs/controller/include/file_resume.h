#ifndef CROSSDESK_FILE_RESUME_H
#define CROSSDESK_FILE_RESUME_H

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <tuple>

namespace crossdesk::file_transfer {

enum class LanPeerRole { Host, Controller };
// Only callers holding an authenticated transport fingerprint or a verified
// challenge result may supply the key. Wire-provided labels never identify a peer.
inline std::string LanResumeScope(LanPeerRole role, const std::string& key) {
  if (key.size() != 64 || key.find_first_not_of("0123456789abcdef") != key.npos) return {};
  return (role == LanPeerRole::Host ? "lan/host/" : "lan/controller/") + key;
}

struct ResumeOffer {
  std::string name, sha256;
  uint64_t size = 0;

  bool Valid() const {
    return !name.empty() && name.size() <= UINT16_MAX && name.find('\0') == name.npos &&
        size > 0 && size <= INT64_MAX && sha256.size() == 64 &&
        std::all_of(sha256.begin(), sha256.end(), [](char c) {
          return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        });
  }
};

// One cache is shared by a desktop's authorized receiver sessions. Only paths
// created by those sessions are tracked; no incoming name is ever a cache path.
class ResumeCache {
 public:
  using Clock = std::chrono::steady_clock;
  using Digest = std::function<std::string(const std::filesystem::path&, const std::function<bool()>&)>;
  struct Key {
    std::string peer;
    std::filesystem::path directory;
    ResumeOffer offer;

    bool operator==(const Key& other) const {
      return std::tie(peer, directory, offer.name, offer.size, offer.sha256) ==
          std::tie(other.peer, other.directory, other.offer.name, other.offer.size, other.offer.sha256);
    }
  };
  struct Partial {
    std::filesystem::path folder;
    uint64_t bytes = 0;

    bool Valid() const {
      std::error_code ec;
      if (!std::filesystem::is_directory(std::filesystem::symlink_status(folder, ec))) return false;
      const auto path = folder / ".partial";
      return std::filesystem::is_regular_file(std::filesystem::symlink_status(path, ec)) &&
          std::filesystem::hard_link_count(path, ec) == 1 && !ec &&
          std::filesystem::file_size(path, ec) == bytes && !ec;
    }
    void Remove() const {
      std::error_code ec;
      if (std::filesystem::is_directory(std::filesystem::symlink_status(folder, ec))) {
        std::filesystem::remove(folder / ".partial", ec);
        std::filesystem::remove(folder, ec);
      }
    }
  };
  enum class Verification { Pending, Matched, Failed, Cancelled };
  struct Ticket {
    explicit Ticket(std::filesystem::path path) : folder(std::move(path)) {}
    ~Ticket() { if (discard) Partial{folder, 0}.Remove(); }
    const std::filesystem::path folder;
    std::atomic<Verification> state{Verification::Pending};
    std::atomic<bool> discard{false};
  };

  explicit ResumeCache(Digest digest) : digest_(std::move(digest)), worker_([this] { Run(); }) {}
  ~ResumeCache() {
    stopping_ = true;
    { std::lock_guard lock(mutex_); wake_.notify_one(); }
    worker_.join();
    for (const auto& entry : saved_) entry.partial.Remove();
  }

  std::optional<Partial> Take(const Key& key) {
    std::lock_guard lock(mutex_);
    Prune(Clock::now());
    const auto it = std::find_if(saved_.begin(), saved_.end(),
        [&](const Entry& entry) { return entry.key == key; });
    if (it == saved_.end()) return {};
    auto partial = std::move(it->partial);
    saved_bytes_ -= partial.bytes;
    saved_.erase(it);
    if (partial.Valid()) return partial;
    partial.Remove();
    return {};
  }

  void Save(Key key, Partial partial) {
    std::lock_guard lock(mutex_);
    Prune(Clock::now());
    if (partial.bytes == 0 || partial.bytes > kMaxBytes || !partial.Valid()) {
      partial.Remove();
      return;
    }
    for (auto it = saved_.begin(); it != saved_.end(); ++it) {
      if (!(it->key == key)) continue;
      if (it->partial.bytes >= partial.bytes && it->partial.Valid()) {
        partial.Remove();
        return;
      }
      saved_bytes_ -= it->partial.bytes;
      it->partial.Remove();
      saved_.erase(it);
      break;
    }
    while (!saved_.empty() && (saved_.size() >= kMaxEntries || saved_bytes_ > kMaxBytes - partial.bytes))
      EvictFront();
    saved_bytes_ += partial.bytes;
    saved_.push_back({std::move(key), std::move(partial), Clock::now()});
    wake_.notify_one();
  }

  std::shared_ptr<Ticket> Verify(const std::filesystem::path& path, const std::string& expected) {
    std::lock_guard lock(mutex_);
    auto ticket = std::make_shared<Ticket>(path.parent_path());
    if (queue_.size() >= 64 || !digest_) {
      ticket->state = Verification::Failed;
      return ticket;
    }
    queue_.push_back({path, expected, ticket});
    wake_.notify_one();
    return ticket;
  }

 private:
  struct Entry { Key key; Partial partial; Clock::time_point saved; };
  struct Work { std::filesystem::path path; std::string expected; std::shared_ptr<Ticket> ticket; };
  static constexpr uint64_t kMaxBytes = uint64_t{64} << 30;
  static constexpr size_t kMaxEntries = 32;
  void EvictFront() {
    saved_bytes_ -= saved_.front().partial.bytes;
    saved_.front().partial.Remove();
    saved_.pop_front();
  }
  void Prune(Clock::time_point now) {
    while (!saved_.empty() && now - saved_.front().saved >= std::chrono::hours(24)) EvictFront();
  }
  void Run() {
    std::unique_lock lock(mutex_);
    while (!stopping_) {
      Prune(Clock::now());
      if (queue_.empty()) {
        if (saved_.empty()) wake_.wait(lock);
        else wake_.wait_until(lock, saved_.front().saved + std::chrono::hours(24));
        continue;
      }
      auto work = std::move(queue_.front());
      queue_.pop_front();
      lock.unlock();
      const auto cancelled = [&] { return stopping_ || work.ticket->state != Verification::Pending; };
      bool matched = false;
      if (!cancelled()) {
        try { matched = digest_(work.path, cancelled) == work.expected; }
        catch (...) { /* A failed read cannot publish an unverified file. */ }
      }
      auto pending = Verification::Pending;
      work.ticket->state.compare_exchange_strong(pending,
          matched ? Verification::Matched : Verification::Failed);
      lock.lock();
    }
  }

  Digest digest_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<Entry> saved_;
  uint64_t saved_bytes_ = 0;
  std::deque<Work> queue_;
  std::atomic<bool> stopping_{false};
  std::thread worker_;
};

}  // namespace crossdesk::file_transfer
#endif
