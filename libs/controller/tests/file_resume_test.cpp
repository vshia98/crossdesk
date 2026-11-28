#include <file_resume_sha256.h>
#include <file_transfer_core.h>

#include <chrono>
#include <deque>
#include <iostream>
#include <random>
#include <stdexcept>
#include <thread>

namespace {
using namespace crossdesk;
using namespace crossdesk::file_transfer;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

void Check(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}
struct Temp {
  fs::path path = fs::temp_directory_path() / ("crossdesk-resume-" + std::to_string(std::random_device{}()));
  Temp() { Check(fs::create_directory(path), "create temporary directory"); }
  ~Temp() { std::error_code ec; fs::remove_all(path, ec); }
};
struct Connection {
  std::shared_ptr<ResumeCache> cache;
  std::deque<std::vector<char>> frames;
  uint64_t wire_bytes = 0;
  std::optional<Session::Clock::time_point> ack_time;
  Session sender, receiver;
  Connection(std::shared_ptr<ResumeCache> cache, const fs::path& dest)
      : cache(std::move(cache)), sender([this](auto, const char* data, size_t size) {
          frames.emplace_back(data, data + size);
          FileChunkView frame;
          Check(DecodeFileChunk(data, size, &frame), "decode sender frame");
          wire_bytes += frame.payload_size;
          return 0;
        }, {}), receiver([this](auto, const char* data, size_t size) {
          sender.Ack(data, size, ack_time.value_or(Session::Clock::now())); return 0;
        }, {}) { receiver.SetDirectory(dest); }
  void Deliver(size_t i = 0) {
    Check(i < frames.size(), "missing data frame");
    auto frame = std::move(frames[i]);
    frames.erase(frames.begin() + i);
    receiver.Receive(frame.data(), frame.size());
  }
  Status Drain() {
    auto deadline = Session::Clock::now() + 5s;
    while (sender.Sending() && Session::Clock::now() < deadline) {
      sender.Pump();
      while (!frames.empty()) Deliver();
      receiver.Pump();
      if (sender.Sending()) std::this_thread::sleep_for(1ms);
    }
    return sender.Snapshot().status;
  }
};
void Write(const fs::path& path, const std::string& bytes) {
  std::ofstream file(path, std::ios::binary);
  file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  file.close();
  Check(!file.fail(), "write fixture");
}
std::string Read(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  return {(std::istreambuf_iterator<char>(file)), {}};
}
constexpr auto peer = "server-a/device-a";
const std::string name = "report.bin";

void Interrupt(const fs::path& source, const fs::path& dest, const ResumeOffer& offer,
               const std::shared_ptr<ResumeCache>& cache, bool timeout = false,
               const std::string& identity = peer) {
  Connection c(cache, dest);
  Check(c.receiver.ReserveResume(10, dest, identity, offer, cache) == 0, "first offer must start at zero");
  Check(c.sender.Start(source, name, Session::Clock::now(), 10), "start baseline");
  for (int i = 0; i < 3; ++i) Check(c.sender.Pump(), "pump baseline");
  c.Deliver(2); // Out-of-order suffix must never become a checkpoint across a hole.
  c.Deliver(0);
  if (timeout) c.receiver.Pump(Session::Clock::now() + 31s);
  else c.receiver.Cancel();
}
void Run() {
  Temp temp;
  const auto src = temp.path / "src", dst = temp.path / "dst", other = temp.path / "other";
  fs::create_directory(dst); fs::create_directory(other);
  const auto publish_candidate = temp.path / "already-there";
  Write(src, "new"); Write(publish_candidate, "existing");
  const auto conflict = RenameExclusive(src, publish_candidate);
  Check(bool(conflict) && Read(src) == "new" && Read(publish_candidate) == "existing",
        "exclusive publication overwrote a destination");
  if (conflict == std::errc::file_exists) {
    fs::remove(publish_candidate);
    Check(!RenameExclusive(src, publish_candidate) && !fs::exists(src) && Read(publish_candidate) == "new",
          "exclusive rename failed to move the verified file");
  }
  Write(src, "abc");
  Check(Sha256File(src) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
        "SHA-256 did not match the known test vector");
  std::string body(4 * kFileChunkSize + 3, 0);
  for (size_t i = 0; i < body.size(); ++i) body[i] = static_cast<char>((i * 7 + i / 301) % 251);
  Write(src, body);
  auto cache = std::make_shared<ResumeCache>(Sha256File);
  const ResumeOffer offer{name, Sha256File(src), body.size()};
  {
    const auto lan = temp.path / "lan";
    fs::create_directory(lan);
    const std::string key(64, 'a');
    const auto controller = LanResumeScope(LanPeerRole::Controller, key);
    const auto host = LanResumeScope(LanPeerRole::Host, key);
    Check(!controller.empty() && !host.empty() && controller != host, "LAN roles not isolated");
    Check(LanResumeScope(LanPeerRole::Controller, "").empty() &&
          LanResumeScope(LanPeerRole::Host, "lan/session-123").empty(), "unverified LAN identity accepted");
    Interrupt(src, lan, offer, cache, false, controller);
    Connection fresh(cache, lan);
    const auto other_controller = LanResumeScope(LanPeerRole::Controller, std::string(64, 'b'));
    Check(fresh.receiver.ReserveResume(201, lan, other_controller, offer, cache) == 0,
          "unrelated LAN controller reused prefix");
    Check(fresh.receiver.ReserveResume(202, lan, host, offer, cache) == 0, "opposite LAN direction reused prefix");
    Check(fresh.receiver.ReserveResume(203, lan, LanResumeScope(LanPeerRole::Controller, key), offer, cache) ==
          kFileChunkSize, "LAN upload did not resume on new connection with the same verified key");
  }
  Interrupt(src, dst, offer, cache);
  {
    Connection c(cache, dst);
    Check(c.receiver.ReserveResume(20, other, peer, offer, cache) == 0, "cross-directory reuse");
    Check(c.receiver.ReserveResume(21, dst, "server-b/device-a", offer, cache) == 0, "cross-peer reuse");
    auto renamed = offer;
    renamed.name = "other.bin";
    Check(c.receiver.ReserveResume(22, dst, peer, renamed, cache) == 0, "cross-name reuse");
    auto changed = body; changed.front() ^= 1; Write(src, changed);
    const ResumeOffer changed_offer{name, Sha256File(src), changed.size()};
    Check(c.receiver.ReserveResume(23, dst, peer, changed_offer, cache) == 0, "same-size changed source reused");
    Write(src, body);
    const auto offset = c.receiver.ReserveResume(24, dst, peer, offer, cache);
    Check(offset && *offset == kFileChunkSize, "expected only contiguous prefix");
    Check(c.sender.Start(src, name, Session::Clock::now(), 24, *offset), "start resumed file");
    Check(c.sender.Pump(), "first resumed frame");
    FileChunkView chunk;
    Check(DecodeFileChunk(c.frames[0].data(), c.frames[0].size(), &chunk) &&
        chunk.header.offset == *offset && !(chunk.header.flags & 1), "resumed wire offset");
    Check(c.sender.Pump(), "second resumed frame");
    c.Deliver(1); c.Deliver(0);
    Write(dst / name, "existing");
    Check(c.Drain() == Status::Completed, "resumed transfer did not complete");
    Check(c.wire_bytes == body.size() - *offset, "wire retransmitted the prefix");
    Check(Read(dst / name) == "existing", "overwrote existing destination");
    size_t copies = 0;
    for (const auto& entry : fs::directory_iterator(dst)) {
      if (entry.path() != dst / name && fs::is_regular_file(entry) && Read(entry.path()) == body) ++copies;
    }
    Check(copies == 1, "verified output missing or duplicated");
  }
  Interrupt(src, other, offer, cache, true);
  {
    Connection c(cache, other);
    auto offset = c.receiver.ReserveResume(30, other, peer, offer, cache);
    Check(offset && *offset == kFileChunkSize, "timeout lost the prefix");
    auto changed = body; changed.back() ^= 1; Write(src, changed);
    Check(c.sender.Start(src, name, Session::Clock::now(), 30, *offset), "start changed source");
    Check(c.Drain() == Status::Failed && fs::is_empty(other), "changed suffix was published");
    Write(src, body);
  }
  Interrupt(src, other, offer, cache);
  {
    // Disk corruption in the old checkpoint must also be detected.
    auto partial = fs::directory_iterator(other)->path() / ".partial";
    { std::fstream file(partial, std::ios::binary | std::ios::in | std::ios::out);
      file.put(static_cast<char>(body.front() ^ 1)); }
    Connection c(cache, other);
    auto offset = c.receiver.ReserveResume(31, other, peer, offer, cache);
    Check(offset && *offset == kFileChunkSize, "corruption scenario has no checkpoint");
    Check(c.sender.Start(src, name, Session::Clock::now(), 31, *offset), "start corruption check");
    Check(c.Drain() == Status::Failed && fs::is_empty(other), "corrupted checkpoint was published");
  }
  Interrupt(src, other, offer, cache);
  {
    Connection c(cache, other);
    auto offset = c.receiver.ReserveResume(40, other, peer, offer, cache);
    Check(offset && *offset > 0, "missing cancellable reservation");
    c.receiver.CancelReceive(40);
    Check(fs::is_empty(other), "cancelled reservation retained a partial");
    Check(c.receiver.ReserveResume(41, other, peer, offer, cache) == 0, "explicit cancel was resumable");
    Check(c.sender.Start(src, name, Session::Clock::now(), 41), "start explicit cancel");
    c.sender.Pump(); c.Deliver();
    c.sender.CancelSend(); c.Deliver();
    Check(fs::is_empty(other), "cancelled running transfer retained a partial");
  }
  {
    std::atomic<bool> verifying{false}, allow_finish{false};
    auto slow = std::make_shared<ResumeCache>([&](const fs::path& path, const std::function<bool()>& cancelled) {
      verifying = true;
      const auto deadline = Session::Clock::now() + 3s;
      while (!cancelled() && !allow_finish && Session::Clock::now() < deadline)
        std::this_thread::sleep_for(1ms);
      return Sha256File(path, cancelled);
    });
    Connection c(slow, other);
    Check(c.receiver.ReserveResume(45, other, peer, offer, slow) == 0, "first validated file reservation");
    Check(c.sender.Start(src, name, Session::Clock::now(), 45), "start validation wait");
    while (c.sender.Pump()) c.Deliver();
    const auto deadline = Session::Clock::now() + 2s;
    while (!verifying && Session::Clock::now() < deadline) std::this_thread::sleep_for(1ms);
    Check(verifying && c.sender.Sending() && c.sender.Snapshot().acknowledged == offer.size &&
        !fs::exists(other / name), "premature completion or publication before checksum");
    // Advance both clocks for a minute while the real disk worker is paused.
    // A repeated all-bytes ACK must refresh the sender's 30-second deadline.
    const auto now = Session::Clock::now();
    for (int step = 1; step <= 10; ++step) {
      c.ack_time = now + step * 6s;
      c.receiver.Pump(*c.ack_time);
      c.sender.Pump(*c.ack_time);
      Check(c.sender.Sending(), "checksum wait lost its sender heartbeat");
    }
    c.ack_time.reset();
    allow_finish = true;
    Check(c.Drain() == Status::Completed, "checksum did not release final ACK");
    fs::remove(other / name);
  }
  {
    // Dropping the connection after the last data byte but before the commit
    // ACK must be recoverable without resending contents or publishing twice.
    auto finishing = std::make_shared<ResumeCache>(Sha256File);
    Connection before(finishing, other);
    Check(before.receiver.ReserveResume(50, other, peer, offer, finishing) == 0, "start checksum disconnect");
    Check(before.sender.Start(src, name, Session::Clock::now(), 50), "start final-byte sender");
    while (before.sender.Pump()) before.Deliver();
    before.receiver.Cancel();  // Publication happens only when the next poll consumes the verified digest.
    Connection after(finishing, other);
    const auto offset = after.receiver.ReserveResume(51, other, peer, offer, finishing);
    Check(offset && *offset == offer.size, "lost full-size checkpoint");
    Check(after.sender.Start(src, name, Session::Clock::now(), 51, *offset), "start final handshake");
    Check(after.Drain() == Status::Completed && after.wire_bytes == 0 && Read(other / name) == body,
          "complete checkpoint was not reverified and published exactly once");
    fs::remove(other / name);
  }
  {
    Connection c(cache, other);
    Check(c.receiver.ReserveDirectory(42, other), "legacy reservation");
    Check(c.sender.Start(src, name, Session::Clock::now(), 42), "legacy start");
    Check(c.Drain() == Status::Completed && Read(other / name) == body, "legacy transfer failed");
  }
}
}  // namespace

int main() {
  try { Run(); return 0; }
  catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
