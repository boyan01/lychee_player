#ifndef LYCHEE_BASE_CRYPTO_H_
#define LYCHEE_BASE_CRYPTO_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lychee {

// Decrypts |data| starting at offset |from| using AES-128 CBC with PKCS7
// padding and 16-byte |key| and |iv|, keeping bytes before |from| intact.
// Backed by CommonCrypto on Apple, BCrypt on Windows, and javax.crypto on
// Android (requires a Java VM).
bool DecryptAes128CbcPkcs7(const uint8_t* key,
                           const uint8_t* iv,
                           std::vector<uint8_t>* data,
                           size_t from,
                           std::string* error);

}  // namespace lychee

#endif  // LYCHEE_BASE_CRYPTO_H_
