#include "base/crypto.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>

#if defined(__APPLE__)
#include <CommonCrypto/CommonCryptor.h>
#elif defined(_WIN32)
#include <windows.h>

#include <bcrypt.h>
#endif

namespace lychee {

bool DecryptAes128CbcPkcs7(const uint8_t* key,
                           const uint8_t* iv,
                           std::vector<uint8_t>* data,
                           size_t from,
                           std::string* error) {
  if (!key || !iv || !data || !error || from > data->size()) {
    if (error) {
      *error = "invalid AES-128 decryption input";
    }
    return false;
  }
#if defined(__APPLE__) || defined(_WIN32)
  const uint8_t* cipher = data->data() + from;
  const size_t size = data->size() - from;
  if (size == 0 || size % 16 != 0) {
    *error = "AES-128 ciphertext is not block-aligned";
    return false;
  }
  // Into a buffer of its own (CBC in place is not documented to work
  // everywhere), after a copy of the bytes before |from|.
  std::vector<uint8_t> plain(data->size());
  std::copy(data->begin(), data->begin() + static_cast<ptrdiff_t>(from),
            plain.begin());
#endif
#if defined(__APPLE__)
  size_t moved = 0;
  const CCCryptorStatus status =
      CCCrypt(kCCDecrypt, kCCAlgorithmAES, kCCOptionPKCS7Padding, key, 16, iv,
              cipher, size, plain.data() + from, size, &moved);
  if (status != kCCSuccess) {
    *error = "AES-128 decryption failed (" + std::to_string(status) + ")";
    return false;
  }
  plain.resize(from + moved);
  *data = std::move(plain);
  return true;
#elif defined(_WIN32)
  if (size > std::numeric_limits<ULONG>::max()) {
    *error = "AES-128 input too large";
    return false;
  }
  BCRYPT_ALG_HANDLE algorithm = nullptr;
  BCRYPT_KEY_HANDLE handle = nullptr;
  NTSTATUS status =
      BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_AES_ALGORITHM, nullptr, 0);
  ULONG moved = 0;
  if (BCRYPT_SUCCESS(status)) {
    status = BCryptSetProperty(
        algorithm, BCRYPT_CHAINING_MODE,
        reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_CBC)),
        sizeof(BCRYPT_CHAIN_MODE_CBC), 0);
  }
  if (BCRYPT_SUCCESS(status)) {
    status = BCryptGenerateSymmetricKey(algorithm, &handle, nullptr, 0,
                                        const_cast<PUCHAR>(key), 16, 0);
  }
  uint8_t local_iv[16];
  std::memcpy(local_iv, iv, sizeof(local_iv));
  if (BCRYPT_SUCCESS(status)) {
    status = BCryptDecrypt(
        handle, const_cast<PUCHAR>(cipher), static_cast<ULONG>(size), nullptr,
        local_iv, sizeof(local_iv), plain.data() + from,
        static_cast<ULONG>(size), &moved, BCRYPT_BLOCK_PADDING);
  }
  if (handle) {
    BCryptDestroyKey(handle);
  }
  if (algorithm) {
    BCryptCloseAlgorithmProvider(algorithm, 0);
  }
  if (!BCRYPT_SUCCESS(status)) {
    char code[16];
    snprintf(code, sizeof(code), "0x%08lx", static_cast<unsigned long>(status));
    *error = std::string("AES-128 decryption failed (") + code + ")";
    return false;
  }
  plain.resize(from + moved);
  *data = std::move(plain);
  return true;
#else
  *error = "AES-128 HLS needs FFmpeg here";
  return false;
#endif
}

}  // namespace lychee
