#include "base/crypto.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "test.h"

namespace lychee {
namespace {

// NOLINTBEGIN(bugprone-throwing-static-initialization)
TEST(Crypto, DecryptAes128CbcPkcs7) {
  const uint8_t key[16] = {0, 1, 2,  3,  4,  5,  6,  7,
                           8, 9, 10, 11, 12, 13, 14, 15};
  const uint8_t iv[16] = {16, 17, 18, 19, 20, 21, 22, 23,
                          24, 25, 26, 27, 28, 29, 30, 31};
  // "hello aes-128-cbc!" encrypted with key and iv above (PKCS7 padded).
  const std::vector<uint8_t> ciphertext = {
      0x5e, 0xcc, 0x18, 0x8e, 0xec, 0xfe, 0x72, 0x08, 0xd1, 0x03, 0x1d,
      0x99, 0xc4, 0xce, 0xa4, 0xae, 0xf1, 0x08, 0xce, 0xb3, 0x2b, 0xbd,
      0x77, 0x1a, 0xac, 0x25, 0xc6, 0x53, 0xe9, 0x79, 0x15, 0x64};
  const std::string expected = "hello aes-128-cbc!";

  std::string error;
  std::vector<uint8_t> out_of_range = ciphertext;
  EXPECT_TRUE(!DecryptAes128CbcPkcs7(key, iv, &out_of_range,
                                     ciphertext.size() + 1, &error));
  EXPECT_TRUE(!error.empty());

  std::vector<uint8_t> data = ciphertext;
#if defined(__APPLE__) || defined(_WIN32)
  EXPECT_TRUE(DecryptAes128CbcPkcs7(key, iv, &data, 0, &error));
  EXPECT_EQ(std::string(data.begin(), data.end()), expected);

  // Prefix before |from| stays untouched (used for fMP4 init map + media).
  const std::vector<uint8_t> prefix = {'M', 'A', 'P', 0x01};
  std::vector<uint8_t> prefixed = prefix;
  prefixed.insert(prefixed.end(), ciphertext.begin(), ciphertext.end());
  EXPECT_TRUE(DecryptAes128CbcPkcs7(key, iv, &prefixed, prefix.size(), &error));
  EXPECT_EQ(prefixed.size(), prefix.size() + expected.size());
  EXPECT_TRUE(std::equal(prefix.begin(), prefix.end(), prefixed.begin()));
  EXPECT_EQ(std::string(prefixed.begin() + prefix.size(), prefixed.end()),
            expected);

  // Empty and non-block-aligned ciphertexts fail cleanly.
  std::vector<uint8_t> empty;
  error.clear();
  EXPECT_TRUE(!DecryptAes128CbcPkcs7(key, iv, &empty, 0, &error));
  EXPECT_TRUE(!error.empty());

  std::vector<uint8_t> truncated = {0x01, 0x02, 0x03};
  error.clear();
  EXPECT_TRUE(!DecryptAes128CbcPkcs7(key, iv, &truncated, 0, &error));
  EXPECT_TRUE(!error.empty());
#else
  EXPECT_TRUE(!DecryptAes128CbcPkcs7(key, iv, &data, 0, &error));
  EXPECT_TRUE(!error.empty());
#endif
}
// NOLINTEND(bugprone-throwing-static-initialization)

}  // namespace
}  // namespace lychee
