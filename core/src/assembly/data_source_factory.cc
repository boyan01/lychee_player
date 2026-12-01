#include "media/data_source.h"

#include <memory>
#include <string>

#include "media/error.h"

#if defined(__APPLE__)
#include "backends/platform/apple/http_data_source.h"
#elif defined(__ANDROID__)
#include "backends/platform/android/content_data_source.h"
#include "backends/platform/android/http_data_source.h"
#elif defined(_WIN32)
#include "backends/platform/windows/http_data_source.h"
#elif defined(__linux__) && defined(LYCHEE_WITH_FFMPEG)
#include "backends/platform/ffmpeg/ffmpeg_data_source.h"
#endif

namespace lychee {

DataSourceOpener CreateSharedOpener(const std::string& headers) {
#if defined(__APPLE__)
  std::shared_ptr<HttpSession> session = CreateHttpSession();
  return
      [session, headers = headers](const std::string& url, std::string* error) {
        if (url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0) {
          return HttpDataSource::Open(url, error, headers, session);
        }
        return OpenDataSource(url, error);
      };
#elif defined(_WIN32)
  std::shared_ptr<WinHttpSession> session = CreateWinHttpSession();
  return
      [session, headers = headers](const std::string& url, std::string* error) {
        if (url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0) {
          return WinHttpDataSource::Open(url, error, headers, session);
        }
        return OpenDataSource(url, error);
      };
#else
  return [headers = headers](const std::string& url, std::string* error) {
    return OpenDataSource(url, error, headers);
  };
#endif
}

#if !defined(__ANDROID__)
bool HttpDataSourceAvailable() {
#if defined(__APPLE__) || defined(_WIN32) || \
    (defined(__linux__) && defined(LYCHEE_WITH_FFMPEG))
  return true;
#else
  return false;
#endif
}
#endif

std::unique_ptr<DataSource> OpenDataSource(const std::string& url,
                                           std::string* error,
                                           const std::string& headers) {
  std::string path = url;
  size_t scheme_end = url.find("://");
  if (scheme_end != std::string::npos) {
    std::string scheme = url.substr(0, scheme_end);
    if (scheme == "http" || scheme == "https") {
#if defined(__APPLE__)
      return HttpDataSource::Open(url, error, headers);
#elif defined(_WIN32)
      return WinHttpDataSource::Open(url, error, headers);
#elif defined(__ANDROID__)
      return OpenHttpDataSource(url, error, headers);
#elif defined(__linux__) && defined(LYCHEE_WITH_FFMPEG)
      return OpenFFmpegHttpDataSource(url, error, headers);
#else
      (void)headers;
      *error = TagError(ErrorKind::kOther, "no HTTP client in this build");
      return nullptr;
#endif
    }
#if defined(__ANDROID__)
    if (scheme == "content") {
      return OpenContentDataSource(url, error);
    }
#endif
    if (scheme != "file") {
      *error = TagError(ErrorKind::kOther, "unsupported URL scheme: " + scheme);
      return nullptr;
    }
    path = url.substr(scheme_end + 3);
#if defined(_WIN32)
    // file:///C:/dir/file
    if (path.size() >= 3 && path[0] == '/' && path[2] == ':') {
      path.erase(0, 1);
    }
#endif
  }
  return OpenFileDataSource(path, error);
}

}  // namespace lychee
