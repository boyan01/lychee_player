#ifndef LYCHEE_BASE_URL_H_
#define LYCHEE_BASE_URL_H_

#include <string>

namespace lychee {

// |reference| resolved against |base| (RFC 3986 5.2), for URLs and for
// plain file paths.
std::string ResolveUrl(const std::string& base, const std::string& reference);

}  // namespace lychee

#endif  // LYCHEE_BASE_URL_H_
