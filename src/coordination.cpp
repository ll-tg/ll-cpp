#include <llcpp.hpp>

#include <cerrno>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>

namespace llcpp {
namespace {

std::string key_suffix(const std::string& key) {
  static const char hex[] = "0123456789abcdef";
  std::string out;
  out.reserve(key.size() * 2);
  for (unsigned char c : key) {
    out.push_back(hex[c >> 4]);
    out.push_back(hex[c & 0x0f]);
  }
  return out;
}

void append_u32(std::string* out, std::uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) out->push_back(static_cast<char>(value >> shift));
}

void append_u64(std::string* out, std::uint64_t value) {
  for (int shift = 56; shift >= 0; shift -= 8) out->push_back(static_cast<char>(value >> shift));
}

std::uint32_t read_u32(const std::string& data, std::size_t offset) {
  std::uint32_t value = 0;
  for (std::size_t i = 0; i < 4; ++i) value = (value << 8) | static_cast<unsigned char>(data[offset + i]);
  return value;
}

std::uint64_t read_u64(const std::string& data, std::size_t offset) {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < 8; ++i) value = (value << 8) | static_cast<unsigned char>(data[offset + i]);
  return value;
}

std::string lease_path(const std::string& directory, const std::string& key) {
  return (std::filesystem::path(directory) / (key_suffix(key) + ".lease")).string();
}

int lock_lease_path(const std::string& path) {
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
  if (ec) return -1;
  const int fd = ::open((path + ".lock").c_str(), O_CREAT | O_RDWR, 0640);
  if (fd < 0) return -1;
  if (::flock(fd, LOCK_EX) != 0) {
    ::close(fd);
    return -1;
  }
  return fd;
}

void unlock_lease_path(int fd) {
  if (fd >= 0) {
    (void)::flock(fd, LOCK_UN);
    (void)::close(fd);
  }
}

bool read_lease(const std::string& path, LeaseRecord* record, bool* exists) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    std::error_code ec;
    *exists = std::filesystem::exists(path, ec);
    return !ec && !*exists;
  }
  *exists = true;
  const std::string data((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
  if (data.size() < 24 || data.compare(0, 4, "LGL2") != 0) return false;
  const auto owner_size = read_u32(data, 20);
  if (owner_size != data.size() - 24) return false;
  const auto expires_ns = static_cast<std::int64_t>(read_u64(data, 4));
  record->epoch = read_u64(data, 12);
  record->owner = data.substr(24);
  record->expires_at = std::chrono::system_clock::time_point(std::chrono::nanoseconds(expires_ns));
  return record->epoch != 0 && !record->owner.empty();
}

bool write_lease(const std::string& path, const LeaseRecord& record) {
  if (record.owner.empty() || record.owner.size() > std::numeric_limits<std::uint32_t>::max()) return false;
  const auto expires_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(record.expires_at.time_since_epoch()).count();
  std::string data("LGL2", 4);
  append_u64(&data, static_cast<std::uint64_t>(expires_ns));
  append_u64(&data, record.epoch);
  append_u32(&data, static_cast<std::uint32_t>(record.owner.size()));
  data += record.owner;

  const std::string temporary = path + ".tmp";
  const int fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0640);
  if (fd < 0) return false;
  std::size_t written = 0;
  bool ok = true;
  while (written < data.size()) {
    const auto count = ::write(fd, data.data() + written, data.size() - written);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) { ok = false; break; }
    written += static_cast<std::size_t>(count);
  }
  if (ok && ::fsync(fd) != 0) ok = false;
  if (::close(fd) != 0) ok = false;
  if (ok && ::rename(temporary.c_str(), path.c_str()) != 0) ok = false;
  if (!ok) (void)::unlink(temporary.c_str());
  return ok;
}

}  // namespace

FileLeaseBackend::FileLeaseBackend(std::string directory) : path_(std::move(directory)) {}

bool FileLeaseBackend::acquire(const std::string& key, const std::string& owner,
                               std::chrono::system_clock::time_point now,
                               std::chrono::milliseconds ttl, LeaseRecord* record) {
  if (key.empty() || owner.empty() || ttl.count() <= 0 || record == nullptr) return false;
  std::lock_guard<std::mutex> guard(mutex_);
  const auto path = lease_path(path_, key);
  const int lock_fd = lock_lease_path(path);
  if (lock_fd < 0) return false;
  struct Unlock { int fd; ~Unlock() { unlock_lease_path(fd); } } unlock{lock_fd};

  LeaseRecord previous;
  bool exists = false;
  if (!read_lease(path, &previous, &exists)) return false;
  LeaseRecord next;
  if (exists && previous.expires_at > now) {
    if (previous.owner != owner) return false;
    next.epoch = previous.epoch;
  } else {
    if (exists && previous.epoch == std::numeric_limits<std::uint64_t>::max()) return false;
    next.epoch = exists ? previous.epoch + 1 : 1;
  }
  next.owner = owner;
  next.expires_at = now + ttl;
  if (!write_lease(path, next)) return false;
  *record = std::move(next);
  return true;
}

bool FileLeaseBackend::renew(const std::string& key, const std::string& owner,
                             std::uint64_t epoch, std::chrono::system_clock::time_point now,
                             std::chrono::milliseconds ttl, LeaseRecord* record) {
  if (key.empty() || owner.empty() || epoch == 0 || ttl.count() <= 0 || record == nullptr) return false;
  std::lock_guard<std::mutex> guard(mutex_);
  const auto path = lease_path(path_, key);
  const int lock_fd = lock_lease_path(path);
  if (lock_fd < 0) return false;
  struct Unlock { int fd; ~Unlock() { unlock_lease_path(fd); } } unlock{lock_fd};

  LeaseRecord current;
  bool exists = false;
  if (!read_lease(path, &current, &exists) || !exists || current.owner != owner ||
      current.epoch != epoch || current.expires_at <= now) return false;
  current.expires_at = now + ttl;
  if (!write_lease(path, current)) return false;
  *record = std::move(current);
  return true;
}

bool FileLeaseBackend::release(const std::string& key, const std::string& owner, std::uint64_t epoch) {
  if (key.empty() || owner.empty() || epoch == 0) return false;
  std::lock_guard<std::mutex> guard(mutex_);
  const auto path = lease_path(path_, key);
  const int lock_fd = lock_lease_path(path);
  if (lock_fd < 0) return false;
  struct Unlock { int fd; ~Unlock() { unlock_lease_path(fd); } } unlock{lock_fd};

  LeaseRecord current;
  bool exists = false;
  if (!read_lease(path, &current, &exists)) return false;
  if (!exists) return true;
  if (current.owner != owner || current.epoch != epoch) return false;
  return ::unlink(path.c_str()) == 0 || errno == ENOENT;
}

LeaseCoordinator::LeaseCoordinator(std::shared_ptr<LeaseBackend> backend, std::string key,
                                   std::string owner, std::chrono::milliseconds ttl)
    : backend_(std::move(backend)), key_(std::move(key)), owner_(std::move(owner)), ttl_(ttl) {}

bool LeaseCoordinator::acquire(std::chrono::system_clock::time_point now) {
  std::lock_guard<std::mutex> guard(mutex_);
  if (!backend_ || key_.empty() || owner_.empty() || ttl_.count() <= 0) return false;
  LeaseRecord record;
  try {
    if (!backend_->acquire(key_, owner_, now, ttl_, &record)) { held_ = false; return false; }
  } catch (...) { held_ = false; return false; }
  epoch_ = record.epoch;
  expires_at_ = record.expires_at;
  held_ = true;
  return true;
}

bool LeaseCoordinator::renew(std::chrono::system_clock::time_point now) {
  std::lock_guard<std::mutex> guard(mutex_);
  if (!backend_ || !held_ || epoch_ == 0) return false;
  LeaseRecord record;
  try {
    if (!backend_->renew(key_, owner_, epoch_, now, ttl_, &record)) { held_ = false; return false; }
  } catch (...) { held_ = false; return false; }
  epoch_ = record.epoch;
  expires_at_ = record.expires_at;
  return true;
}

bool LeaseCoordinator::release() {
  std::lock_guard<std::mutex> guard(mutex_);
  if (!held_) return true;
  bool released = false;
  try { released = backend_ && backend_->release(key_, owner_, epoch_); }
  catch (...) { released = false; }
  held_ = false;
  expires_at_ = {};
  return released;
}

bool LeaseCoordinator::held() const {
  std::lock_guard<std::mutex> guard(mutex_);
  return held_;
}

bool LeaseCoordinator::valid(std::chrono::system_clock::time_point now) const {
  std::lock_guard<std::mutex> guard(mutex_);
  return held_ && expires_at_ > now;
}

std::uint64_t LeaseCoordinator::epoch() const {
  std::lock_guard<std::mutex> guard(mutex_);
  return epoch_;
}

}  // namespace llcpp
