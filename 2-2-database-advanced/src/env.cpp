#include "env.hpp"

#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace kvdb {

namespace {

[[noreturn]] void fail(const char* what, const std::string& path) {
  throw DbError(std::string(what) + " failed for " + path + ": " + std::strerror(errno));
}

std::string parent_dir(const std::string& path) {
  size_t slash = path.find_last_of('/');
  if (slash == std::string::npos) return ".";
  if (slash == 0) return "/";
  return path.substr(0, slash);
}

class PosixFile : public File {
 public:
  PosixFile(int fd, std::string path) : fd_(fd), path_(std::move(path)) {}
  ~PosixFile() override { ::close(fd_); }

  size_t read_at(uint64_t off, void* buf, size_t n) override {
    auto* p = static_cast<char*>(buf);
    size_t done = 0;
    while (done < n) {
      ssize_t r = ::pread(fd_, p + done, n - done, static_cast<off_t>(off + done));
      if (r < 0) {
        if (errno == EINTR) continue;
        fail("pread", path_);
      }
      if (r == 0) break;
      done += static_cast<size_t>(r);
    }
    return done;
  }

  void write_at(uint64_t off, const void* buf, size_t n) override {
    const auto* p = static_cast<const char*>(buf);
    size_t done = 0;
    while (done < n) {
      ssize_t r = ::pwrite(fd_, p + done, n - done, static_cast<off_t>(off + done));
      if (r < 0) {
        if (errno == EINTR) continue;
        fail("pwrite", path_);
      }
      done += static_cast<size_t>(r);
    }
  }

  // fsync on macOS hands the data to the drive but does not flush the drive's cache;
  // F_FULLFSYNC would. The README lists this as a limitation.
  void sync() override {
    if (::fsync(fd_) != 0) fail("fsync", path_);
  }

  uint64_t size() override {
    struct stat st;
    if (::fstat(fd_, &st) != 0) fail("fstat", path_);
    return static_cast<uint64_t>(st.st_size);
  }

 private:
  int fd_;
  std::string path_;
};

class PosixEnv : public Env {
 public:
  std::unique_ptr<File> open(const std::string& path) override {
    int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) fail("open", path);
    return std::make_unique<PosixFile>(fd, path);
  }

  bool exists(const std::string& path) override { return ::access(path.c_str(), F_OK) == 0; }

  void rename(const std::string& from, const std::string& to) override {
    if (::rename(from.c_str(), to.c_str()) != 0) fail("rename", from);
    sync_dir(to);
  }

  void sync_dir(const std::string& path) override {
    std::string dir = parent_dir(path);
    int fd = ::open(dir.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) fail("open dir", dir);
    int rc = ::fsync(fd);
    ::close(fd);
    if (rc != 0) fail("fsync dir", dir);
  }

  void remove(const std::string& path) override {
    if (::unlink(path.c_str()) != 0 && errno != ENOENT) fail("unlink", path);
  }
};

}  // namespace

Env& posix_env() {
  static PosixEnv env;
  return env;
}

}  // namespace kvdb
