#ifndef CROSSDESK_FILE_RENAME_EXCLUSIVE_H
#define CROSSDESK_FILE_RENAME_EXCLUSIVE_H

#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <system_error>
#if defined(__linux__)
#include <fcntl.h>
#if __has_include(<linux/fs.h>)
#include <linux/fs.h>
#endif
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace crossdesk::file_transfer {

// Staging and destination are on the same volume. A rename commits the
// verified file without copying and can never replace an existing name.
inline std::error_code RenameExclusive(const std::filesystem::path& source,
                                      const std::filesystem::path& destination) {
#if defined(_WIN32)
  // The Windows CRT's wide rename fails when the destination exists.
  if (::_wrename(source.c_str(), destination.c_str()) == 0) return {};
  const int reason = errno;
  if (reason == EACCES) {
    // The CRT also reports EACCES for a name collision.
    std::error_code ec;
    if (std::filesystem::exists(std::filesystem::symlink_status(destination, ec)))
      return std::make_error_code(std::errc::file_exists);
  }
  return {reason, std::generic_category()};
#elif defined(__APPLE__) && defined(RENAME_EXCL)
  if (::renamex_np(source.c_str(), destination.c_str(), RENAME_EXCL) == 0) return {};
  return {errno, std::generic_category()};
#elif defined(__linux__) && defined(SYS_renameat2) && defined(RENAME_NOREPLACE)
  if (::syscall(SYS_renameat2, AT_FDCWD, source.c_str(), AT_FDCWD, destination.c_str(), RENAME_NOREPLACE) == 0)
    return {};
  return {errno, std::generic_category()};
#else
  return std::make_error_code(std::errc::operation_not_supported);
#endif
}

}  // namespace crossdesk::file_transfer
#endif
