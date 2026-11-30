#include "base/url.h"

#include <cctype>
#include <cstddef>
#include <vector>

namespace lychee {
namespace {

bool HasScheme(const std::string& url) {
  size_t colon = url.find(':');
  // One letter is a Windows drive, not a scheme.
  if (colon == std::string::npos || colon < 2 ||
      !std::isalpha(static_cast<unsigned char>(url[0]))) {
    return false;
  }
  for (size_t i = 1; i < colon; ++i) {
    const char c = url[i];
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '+' && c != '-' &&
        c != '.') {
      return false;
    }
  }
  return true;
}

// RFC 3986 5.2.4.
std::string RemoveDotSegments(const std::string& path) {
  const bool absolute = !path.empty() && path[0] == '/';
  std::vector<std::string> out;
  bool trailing = false;
  size_t i = absolute ? 1 : 0;
  while (i <= path.size()) {
    size_t slash = path.find('/', i);
    if (slash == std::string::npos) {
      slash = path.size();
    }
    std::string segment = path.substr(i, slash - i);
    const bool last = slash == path.size();
    trailing = false;
    if (segment == ".") {
      trailing = last;
    } else if (segment == "..") {
      if (!out.empty()) {
        out.pop_back();
      }
      trailing = last;
    } else {
      out.push_back(segment);
    }
    i = slash + 1;
  }
  std::string result = absolute ? "/" : "";
  for (size_t k = 0; k < out.size(); ++k) {
    if (k > 0) {
      result += '/';
    }
    result += out[k];
  }
  if (trailing && !out.empty()) {
    result += '/';
  }
  return result;
}

}  // namespace

std::string ResolveUrl(const std::string& base, const std::string& reference) {
  if (reference.empty()) {
    return base;
  }
  if (HasScheme(reference)) {
    return reference;
  }
  // The reference's path and its query or fragment.
  const size_t reference_tail = reference.find_first_of("?#");
  const std::string reference_path = reference.substr(0, reference_tail);
  const std::string reference_query = reference_tail == std::string::npos
                                          ? ""
                                          : reference.substr(reference_tail);

  std::string prefix;  // scheme://authority
  std::string base_path = base.substr(0, base.find_first_of("?#"));
  if (HasScheme(base)) {
    const size_t colon = base.find(':');
    const std::string scheme = base.substr(0, colon + 1);
    if (reference.compare(0, 2, "//") == 0) {
      return scheme + reference;
    }
    size_t path_start = colon + 1;
    if (base.compare(path_start, 2, "//") == 0) {
      path_start = base_path.find('/', path_start + 2);
      if (path_start == std::string::npos) {
        path_start = base_path.size();
      }
    }
    prefix = base_path.substr(0, path_start);
    base_path = base_path.substr(path_start);
  }
  if (reference_path.empty()) {
    return prefix + base_path + reference_query;
  }
  std::string path;
  if (reference_path[0] == '/') {
    path = reference_path;
  } else {
    const size_t slash = base_path.rfind('/');
    if (slash != std::string::npos) {
      path = base_path.substr(0, slash + 1) + reference_path;
    } else {
      path = (prefix.empty() ? "" : "/") + reference_path;
    }
  }
  return prefix + RemoveDotSegments(path) + reference_query;
}

}  // namespace lychee
