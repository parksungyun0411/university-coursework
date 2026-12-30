// File system interface. The engine only talks to files through this layer, so tests can
// swap in an in-memory file system that simulates power loss.
#pragma once

#include <memory>
#include <string>

#include "common.hpp"

namespace kvdb {

class File {
 public:
  virtual ~File() = default;
  // Reads up to n bytes at off and returns how many were read (fewer only at end of file).
  virtual size_t read_at(uint64_t off, void* buf, size_t n) = 0;
  virtual void write_at(uint64_t off, const void* buf, size_t n) = 0;
  // Returns once every earlier write to this file is durable.
  virtual void sync() = 0;
  virtual uint64_t size() = 0;
};

class Env {
 public:
  virtual ~Env() = default;
  // Opens the file for reading and writing, creating it when missing.
  virtual std::unique_ptr<File> open(const std::string& path) = 0;
  virtual bool exists(const std::string& path) = 0;
  // Atomically replaces `to` with `from` and makes the new name durable.
  virtual void rename(const std::string& from, const std::string& to) = 0;
  virtual void remove(const std::string& path) = 0;
  // Makes the names in path's directory durable.
  virtual void sync_dir(const std::string& path) = 0;
};

// Real files through pread/pwrite/fsync.
Env& posix_env();

}  // namespace kvdb
