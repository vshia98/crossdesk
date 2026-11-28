#ifndef CROSSDESK_FILE_RESUME_SHA256_H
#define CROSSDESK_FILE_RESUME_SHA256_H

#include <openssl/evp.h>
#include <array>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>

namespace crossdesk::file_transfer {

inline std::string Sha256File(const std::filesystem::path& path,
    const std::function<bool()>& cancelled = {}) {
  std::ifstream input(path, std::ios::binary);
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
  if (!input || !ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1) return {};
  std::array<char, 64 * 1024> buffer;
  while (input) {
    if (cancelled && cancelled()) return {};
    input.read(buffer.data(), buffer.size());
    const auto read = input.gcount();
    if (read && EVP_DigestUpdate(ctx.get(), buffer.data(), static_cast<size_t>(read)) != 1) return {};
  }
  std::array<unsigned char, EVP_MAX_MD_SIZE> out{};
  unsigned length = 0;
  if (!input.eof() || input.bad() || EVP_DigestFinal_ex(ctx.get(), out.data(), &length) != 1 || length != 32)
    return {};
  constexpr char hex[] = "0123456789abcdef";
  std::string result;
  result.reserve(64);
  for (unsigned i = 0; i < length; ++i) {
    result += hex[out[i] >> 4];
    result += hex[out[i] & 15];
  }
  return result;
}

}  // namespace crossdesk::file_transfer
#endif
