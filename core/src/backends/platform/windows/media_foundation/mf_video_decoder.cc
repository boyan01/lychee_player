#define LOG_TAG "mf_video"

#include "backends/platform/windows/media_foundation/mf_video_decoder.h"

#include <codecapi.h>
#include <d3d10.h>
#include <wmcodecdsp.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>

#include "backends/platform/windows/media_foundation/mf_codec_private.h"
#include "base/log.h"

namespace lychee {

namespace {

using Microsoft::WRL::ComPtr;

constexpr int kMaxConsecutiveErrors = 10;
constexpr size_t kMaxIdleCpuBuffers = 8;

// Clamping lookup table for YUV->RGB fixed-point output, indexed by
// value + kClampBias. Avoids per-pixel function calls in unoptimized builds.
constexpr int kClampBias = 384;
constexpr int kClampSize = 1024;

const uint8_t* ClampLut() {
  static const std::array<uint8_t, kClampSize> kLut = [] {
    std::array<uint8_t, kClampSize> lut{};
    for (int i = 0; i < kClampSize; ++i) {
      const int v = i - kClampBias;
      lut[static_cast<size_t>(i)] =
          static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
    }
    return lut;
  }();
  return kLut.data() + kClampBias;
}

inline uint8_t FloatToByte(float value) {
  const float clamped = value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
  return static_cast<uint8_t>(clamped * 255.0f + 0.5f);
}

bool IsFullRange(DXGI_COLOR_SPACE_TYPE color_space) {
  return color_space == DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601 ||
         color_space == DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709 ||
         color_space == DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P2020 ||
         color_space == DXGI_COLOR_SPACE_YCBCR_FULL_GHLG_TOPLEFT_P2020;
}

bool IsPqColorSpace(DXGI_COLOR_SPACE_TYPE color_space) {
  return color_space == DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020 ||
         color_space == DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_TOPLEFT_P2020;
}

bool IsHlgColorSpace(DXGI_COLOR_SPACE_TYPE color_space) {
  return color_space == DXGI_COLOR_SPACE_YCBCR_STUDIO_GHLG_TOPLEFT_P2020 ||
         color_space == DXGI_COLOR_SPACE_YCBCR_FULL_GHLG_TOPLEFT_P2020;
}

bool IsBt2020ColorSpace(DXGI_COLOR_SPACE_TYPE color_space) {
  return IsPqColorSpace(color_space) || IsHlgColorSpace(color_space) ||
         color_space == DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P2020 ||
         color_space == DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P2020;
}

bool IsBt709ColorSpace(DXGI_COLOR_SPACE_TYPE color_space) {
  return color_space == DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709 ||
         color_space == DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709;
}

void YuvMatrix(DXGI_COLOR_SPACE_TYPE color_space,
               float* rv,
               float* gu,
               float* gv,
               float* bu) {
  if (IsBt2020ColorSpace(color_space)) {
    *rv = 1.4746f;
    *gu = -0.164553f;
    *gv = -0.571353f;
    *bu = 1.8814f;
  } else if (IsBt709ColorSpace(color_space)) {
    *rv = 1.5748f;
    *gu = -0.187324f;
    *gv = -0.468124f;
    *bu = 1.8556f;
  } else {
    *rv = 1.402f;
    *gu = -0.344136f;
    *gv = -0.714136f;
    *bu = 1.772f;
  }
}

struct Float3 {
  float x;
  float y;
  float z;
};

Float3 PqToNits(Float3 e) {
  constexpr float m1 = 2610.0f / 16384.0f;
  constexpr float m2 = 2523.0f / 4096.0f * 128.0f;
  constexpr float c1 = 3424.0f / 4096.0f;
  constexpr float c2 = 2413.0f / 4096.0f * 32.0f;
  constexpr float c3 = 2392.0f / 4096.0f * 32.0f;
  auto conv = [&](float v) {
    const float p = std::pow(std::clamp(v, 0.0f, 1.0f), 1.0f / m2);
    return 10000.0f *
           std::pow(std::max(p - c1, 0.0f) / (c2 - c3 * p), 1.0f / m1);
  };
  return {conv(e.x), conv(e.y), conv(e.z)};
}

Float3 NitsToPq(Float3 nits) {
  constexpr float m1 = 2610.0f / 16384.0f;
  constexpr float m2 = 2523.0f / 4096.0f * 128.0f;
  constexpr float c1 = 3424.0f / 4096.0f;
  constexpr float c2 = 2413.0f / 4096.0f * 32.0f;
  constexpr float c3 = 2392.0f / 4096.0f * 32.0f;
  auto conv = [&](float n) {
    const float y = std::pow(std::max(n, 0.0f) / 10000.0f, m1);
    return std::pow((c1 + c2 * y) / (1.0f + c3 * y), m2);
  };
  return {conv(nits.x), conv(nits.y), conv(nits.z)};
}

Float3 HlgToNits(Float3 e) {
  constexpr float a = 0.17883277f;
  constexpr float b = 0.28466892f;
  constexpr float c = 0.55991073f;
  auto inv = [&](float v) {
    v = std::clamp(v, 0.0f, 1.0f);
    return v <= 0.5f ? (v * v / 3.0f) : ((std::exp((v - c) / a) + b) / 12.0f);
  };
  const Float3 s = {inv(e.x), inv(e.y), inv(e.z)};
  const float y = 0.2627f * s.x + 0.6780f * s.y + 0.0593f * s.z;
  const float scale = 1000.0f * std::pow(std::max(y, 1e-6f), 0.2f);
  return {scale * s.x, scale * s.y, scale * s.z};
}

Float3 IctcpToSdr(Float3 ictcp) {
  const Float3 lms_pq = {
      ictcp.x + 0.008609f * ictcp.y + 0.111030f * ictcp.z,
      ictcp.x - 0.008609f * ictcp.y - 0.111030f * ictcp.z,
      ictcp.x + 0.560031f * ictcp.y - 0.320627f * ictcp.z,
  };
  const Float3 lms = PqToNits(lms_pq);
  constexpr float inv_white = 1.0f / 203.0f;
  return {
      (6.17336f * lms.x - 5.32033f * lms.y + 0.14707f * lms.z) * inv_white,
      (-1.32448f * lms.x + 2.56035f * lms.y - 0.23586f * lms.z) * inv_white,
      (-0.01197f * lms.x - 0.26459f * lms.y + 1.27646f * lms.z) * inv_white,
  };
}

Float3 NitsToSdr(Float3 nits) {
  constexpr float kWhiteIntensity = 0.580689f;
  constexpr float s = 1.0f / 4096.0f;
  const Float3 lms = {
      (1688.0f * nits.x + 2146.0f * nits.y + 262.0f * nits.z) * s,
      (683.0f * nits.x + 2951.0f * nits.y + 462.0f * nits.z) * s,
      (99.0f * nits.x + 309.0f * nits.y + 3688.0f * nits.z) * s,
  };
  const Float3 lms_pq = NitsToPq(lms);
  const Float3 ictcp = {
      (2048.0f * lms_pq.x + 2048.0f * lms_pq.y) * s,
      (6610.0f * lms_pq.x - 13613.0f * lms_pq.y + 7003.0f * lms_pq.z) * s,
      (17933.0f * lms_pq.x - 17390.0f * lms_pq.y - 543.0f * lms_pq.z) * s,
  };
  auto inside = [](Float3 rgb) {
    return rgb.x >= -1e-4f && rgb.y >= -1e-4f && rgb.z >= -1e-4f &&
           rgb.x <= 1.0001f && rgb.y <= 1.0001f && rgb.z <= 1.0001f;
  };
  Float3 rgb = IctcpToSdr(ictcp);
  if (!inside(rgb)) {
    const float anchor = 0.5f * std::min(ictcp.x, kWhiteIntensity);
    float lo = 0.0f;
    float hi = 1.0f;
    for (int i = 0; i < 12; ++i) {
      const float t = 0.5f * (lo + hi);
      const Float3 probe = {anchor + (ictcp.x - anchor) * t, t * ictcp.y,
                            t * ictcp.z};
      if (inside(IctcpToSdr(probe))) {
        lo = t;
      } else {
        hi = t;
      }
    }
    rgb = IctcpToSdr(
        {anchor + (ictcp.x - anchor) * lo, lo * ictcp.y, lo * ictcp.z});
  }
  constexpr float inv_gamma = 1.0f / 2.4f;
  return {
      std::pow(std::clamp(rgb.x, 0.0f, 1.0f), inv_gamma),
      std::pow(std::clamp(rgb.y, 0.0f, 1.0f), inv_gamma),
      std::pow(std::clamp(rgb.z, 0.0f, 1.0f), inv_gamma),
  };
}

template <bool kRgba>
void ConvertNv12ToRgb(const uint8_t* data,
                      size_t pitch,
                      int coded_height,
                      int width,
                      int height,
                      DXGI_COLOR_SPACE_TYPE color_space,
                      uint8_t* dst) {
  float rv_f = 0.0f, gu_f = 0.0f, gv_f = 0.0f, bu_f = 0.0f;
  YuvMatrix(color_space, &rv_f, &gu_f, &gv_f, &bu_f);
  const bool full = IsFullRange(color_space);
  const int y_off = full ? 0 : 16;
  const float y_scale_f = full ? 1.0f : (255.0f / 219.0f);
  const float uv_scale_f = full ? 1.0f : (255.0f / 224.0f);
  const int y_scale = static_cast<int>(std::lround(y_scale_f * 65536.0f));
  const int rv = static_cast<int>(std::lround(rv_f * uv_scale_f * 65536.0f));
  const int gu = static_cast<int>(std::lround(gu_f * uv_scale_f * 65536.0f));
  const int gv = static_cast<int>(std::lround(gv_f * uv_scale_f * 65536.0f));
  const int bu = static_cast<int>(std::lround(bu_f * uv_scale_f * 65536.0f));

  int y_table[256];
  for (int i = 0; i < 256; ++i) {
    y_table[i] = (i - y_off) * y_scale + 32768;
  }
  const uint8_t* clamp = ClampLut();

  const uint8_t* uv_base = data + pitch * static_cast<size_t>(coded_height);
  const int cw = (width + 1) / 2;
  const int ch = (height + 1) / 2;
  const int pairs = width >> 1;
  const bool odd_width = (width & 1) != 0;
  const size_t dst_stride = static_cast<size_t>(width) * 4;
  constexpr int kR = kRgba ? 0 : 2;
  constexpr int kB = kRgba ? 2 : 0;

  for (int y = 0; y < height; ++y) {
    const uint8_t* y_row = data + static_cast<size_t>(y) * pitch;
    const int cy = y >> 1;
    const int cy_adj =
        (y & 1) ? (cy + 1 < ch ? cy + 1 : ch - 1) : (cy > 0 ? cy - 1 : 0);
    const uint8_t* uv0 = uv_base + static_cast<size_t>(cy) * pitch;
    const uint8_t* uv1 = uv_base + static_cast<size_t>(cy_adj) * pitch;
    uint8_t* out = dst + static_cast<size_t>(y) * dst_stride;

    int u_prev = 3 * uv0[0] + uv1[0];
    int v_prev = 3 * uv0[1] + uv1[1];
    int u_cur = u_prev;
    int v_cur = v_prev;

    for (int cx = 0; cx < pairs; ++cx) {
      int u_next = u_cur;
      int v_next = v_cur;
      if (cx + 1 < cw) {
        const int next_i = (cx + 1) * 2;
        u_next = 3 * uv0[next_i] + uv1[next_i];
        v_next = 3 * uv0[next_i + 1] + uv1[next_i + 1];
      }

      const int du0 = ((3 * u_cur + u_prev + 8) >> 4) - 128;
      const int dv0 = ((3 * v_cur + v_prev + 8) >> 4) - 128;
      const int y0 = y_table[y_row[0]];
      out[kB] = clamp[(y0 + bu * du0) >> 16];
      out[1] = clamp[(y0 + gu * du0 + gv * dv0) >> 16];
      out[kR] = clamp[(y0 + rv * dv0) >> 16];
      out[3] = 255;

      const int du1 = ((3 * u_cur + u_next + 8) >> 4) - 128;
      const int dv1 = ((3 * v_cur + v_next + 8) >> 4) - 128;
      const int y1 = y_table[y_row[1]];
      out[4 + kB] = clamp[(y1 + bu * du1) >> 16];
      out[5] = clamp[(y1 + gu * du1 + gv * dv1) >> 16];
      out[4 + kR] = clamp[(y1 + rv * dv1) >> 16];
      out[7] = 255;

      u_prev = u_cur;
      v_prev = v_cur;
      u_cur = u_next;
      v_cur = v_next;
      y_row += 2;
      out += 8;
    }
    if (odd_width) {
      const int du0 = ((3 * u_cur + u_prev + 8) >> 4) - 128;
      const int dv0 = ((3 * v_cur + v_prev + 8) >> 4) - 128;
      const int y0 = y_table[y_row[0]];
      out[kB] = clamp[(y0 + bu * du0) >> 16];
      out[1] = clamp[(y0 + gu * du0 + gv * dv0) >> 16];
      out[kR] = clamp[(y0 + rv * dv0) >> 16];
      out[3] = 255;
    }
  }
}

template <bool kRgba>
void ConvertP010ToRgb(const uint8_t* data,
                      size_t pitch,
                      int coded_height,
                      int width,
                      int height,
                      DXGI_COLOR_SPACE_TYPE color_space,
                      uint8_t* dst) {
  float rv_f = 0.0f, gu_f = 0.0f, gv_f = 0.0f, bu_f = 0.0f;
  YuvMatrix(color_space, &rv_f, &gu_f, &gv_f, &bu_f);
  const bool full = IsFullRange(color_space);
  const bool pq = IsPqColorSpace(color_space);
  const bool hlg = IsHlgColorSpace(color_space);

  const uint8_t* uv_base = data + pitch * static_cast<size_t>(coded_height);
  const int cw = (width + 1) / 2;
  const int ch = (height + 1) / 2;
  const int pairs = width >> 1;
  const bool odd_width = (width & 1) != 0;
  const size_t dst_stride = static_cast<size_t>(width) * 4;
  constexpr int kR = kRgba ? 0 : 2;
  constexpr int kB = kRgba ? 2 : 0;

  if (!pq && !hlg) {
    // 10-bit SDR: fixed-point conversion avoids float overhead in debug builds.
    const int y_off = full ? 0 : 64;
    const float y_scale_f = full ? (255.0f / 1023.0f) : (255.0f / 876.0f);
    const float uv_scale_f = full ? (255.0f / 1023.0f) : (255.0f / 896.0f);
    const int y_scale = static_cast<int>(std::lround(y_scale_f * 65536.0f));
    const int rv = static_cast<int>(std::lround(rv_f * uv_scale_f * 65536.0f));
    const int gu = static_cast<int>(std::lround(gu_f * uv_scale_f * 65536.0f));
    const int gv = static_cast<int>(std::lround(gv_f * uv_scale_f * 65536.0f));
    const int bu = static_cast<int>(std::lround(bu_f * uv_scale_f * 65536.0f));
    const uint8_t* clamp = ClampLut();

    for (int y = 0; y < height; ++y) {
      const auto* y_row = reinterpret_cast<const uint16_t*>(
          data + static_cast<size_t>(y) * pitch);
      const int cy = y >> 1;
      const int cy_adj =
          (y & 1) ? (cy + 1 < ch ? cy + 1 : ch - 1) : (cy > 0 ? cy - 1 : 0);
      const auto* uv0 = reinterpret_cast<const uint16_t*>(
          uv_base + static_cast<size_t>(cy) * pitch);
      const auto* uv1 = reinterpret_cast<const uint16_t*>(
          uv_base + static_cast<size_t>(cy_adj) * pitch);
      uint8_t* out = dst + static_cast<size_t>(y) * dst_stride;

      int u_prev = 3 * (uv0[0] >> 6) + (uv1[0] >> 6);
      int v_prev = 3 * (uv0[1] >> 6) + (uv1[1] >> 6);
      int u_cur = u_prev;
      int v_cur = v_prev;

      for (int cx = 0; cx < pairs; ++cx) {
        int u_next = u_cur;
        int v_next = v_cur;
        if (cx + 1 < cw) {
          const int next_i = (cx + 1) * 2;
          u_next = 3 * (uv0[next_i] >> 6) + (uv1[next_i] >> 6);
          v_next = 3 * (uv0[next_i + 1] >> 6) + (uv1[next_i + 1] >> 6);
        }

        const int du0 = ((3 * u_cur + u_prev + 8) >> 4) - 512;
        const int dv0 = ((3 * v_cur + v_prev + 8) >> 4) - 512;
        const int y0 =
            (static_cast<int>(y_row[0] >> 6) - y_off) * y_scale + 32768;
        out[kB] = clamp[(y0 + bu * du0) >> 16];
        out[1] = clamp[(y0 + gu * du0 + gv * dv0) >> 16];
        out[kR] = clamp[(y0 + rv * dv0) >> 16];
        out[3] = 255;

        const int du1 = ((3 * u_cur + u_next + 8) >> 4) - 512;
        const int dv1 = ((3 * v_cur + v_next + 8) >> 4) - 512;
        const int y1 =
            (static_cast<int>(y_row[1] >> 6) - y_off) * y_scale + 32768;
        out[4 + kB] = clamp[(y1 + bu * du1) >> 16];
        out[5] = clamp[(y1 + gu * du1 + gv * dv1) >> 16];
        out[4 + kR] = clamp[(y1 + rv * dv1) >> 16];
        out[7] = 255;

        u_prev = u_cur;
        v_prev = v_cur;
        u_cur = u_next;
        v_cur = v_next;
        y_row += 2;
        out += 8;
      }
      if (odd_width) {
        const int du0 = ((3 * u_cur + u_prev + 8) >> 4) - 512;
        const int dv0 = ((3 * v_cur + v_prev + 8) >> 4) - 512;
        const int y0 =
            (static_cast<int>(y_row[0] >> 6) - y_off) * y_scale + 32768;
        out[kB] = clamp[(y0 + bu * du0) >> 16];
        out[1] = clamp[(y0 + gu * du0 + gv * dv0) >> 16];
        out[kR] = clamp[(y0 + rv * dv0) >> 16];
        out[3] = 255;
      }
    }
    return;
  }

  const float y_off = full ? 0.0f : 64.0f;
  const float y_scale = full ? (1.0f / 1023.0f) : (1.0f / 876.0f);
  const float uv_scale = full ? (1.0f / 1023.0f) : (1.0f / 896.0f);

  for (int y = 0; y < height; ++y) {
    const auto* y_row = reinterpret_cast<const uint16_t*>(
        data + static_cast<size_t>(y) * pitch);
    const int cy = y >> 1;
    const int cy_adj =
        (y & 1) ? (cy + 1 < ch ? cy + 1 : ch - 1) : (cy > 0 ? cy - 1 : 0);
    const auto* uv0 = reinterpret_cast<const uint16_t*>(
        uv_base + static_cast<size_t>(cy) * pitch);
    const auto* uv1 = reinterpret_cast<const uint16_t*>(
        uv_base + static_cast<size_t>(cy_adj) * pitch);
    uint8_t* out = dst + static_cast<size_t>(y) * dst_stride;

    for (int x = 0; x < width; ++x) {
      const int cx = x >> 1;
      const int cx_adj =
          (x & 1) ? (cx + 1 < cw ? cx + 1 : cw - 1) : (cx > 0 ? cx - 1 : 0);
      const int i0 = cx * 2;
      const int i1 = cx_adj * 2;
      const float u10 = (9.0f * static_cast<float>(uv0[i0] >> 6) +
                         3.0f * static_cast<float>(uv0[i1] >> 6) +
                         3.0f * static_cast<float>(uv1[i0] >> 6) +
                         static_cast<float>(uv1[i1] >> 6)) *
                        (1.0f / 16.0f);
      const float v10 = (9.0f * static_cast<float>(uv0[i0 + 1] >> 6) +
                         3.0f * static_cast<float>(uv0[i1 + 1] >> 6) +
                         3.0f * static_cast<float>(uv1[i0 + 1] >> 6) +
                         static_cast<float>(uv1[i1 + 1] >> 6)) *
                        (1.0f / 16.0f);
      const float yv = (static_cast<float>(y_row[x] >> 6) - y_off) * y_scale;
      const float du = (u10 - 512.0f) * uv_scale;
      const float dv = (v10 - 512.0f) * uv_scale;
      Float3 rgb = {yv + rv_f * dv, yv + gu_f * du + gv_f * dv, yv + bu_f * du};
      rgb = pq ? NitsToSdr(PqToNits(rgb)) : NitsToSdr(HlgToNits(rgb));
      out[4 * x + kB] = FloatToByte(rgb.z);
      out[4 * x + 1] = FloatToByte(rgb.y);
      out[4 * x + kR] = FloatToByte(rgb.x);
      out[4 * x + 3] = 255;
    }
  }
}

ComPtr<IMFTransform> CreateDecoderMft(const GUID& subtype) {
  ComPtr<IMFTransform> decoder;
  if (subtype == MFVideoFormat_H264) {
    CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER,
                     IID_PPV_ARGS(&decoder));
    return decoder;
  }
  // HEVC, VP9 and AV1 come with their Store extensions, if installed.
  MFT_REGISTER_TYPE_INFO input = {MFMediaType_Video, subtype};
  IMFActivate** activates = nullptr;
  UINT32 count = 0;
  if (FAILED(MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER,
                       MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT |
                           MFT_ENUM_FLAG_SORTANDFILTER,
                       &input, nullptr, &activates, &count))) {
    return nullptr;
  }
  for (UINT32 i = 0; i < count; ++i) {
    if (!decoder) {
      activates[i]->ActivateObject(IID_PPV_ARGS(&decoder));
    }
    activates[i]->Release();
  }
  CoTaskMemFree(activates);
  return decoder;
}

// The input subtype for |codec|, or GUID_NULL.
GUID Subtype(VideoCodec codec) {
  switch (codec) {
    case VideoCodec::kH264:
      return MFVideoFormat_H264;
    case VideoCodec::kHEVC:
      return MFVideoFormat_HEVC;
    case VideoCodec::kVP9:
      return MFVideoFormat_VP90;
    case VideoCodec::kAV1:
      return MFVideoFormat_AV1;
    case VideoCodec::kWMV1:
      return MFVideoFormat_WMV1;
    case VideoCodec::kWMV2:
      return MFVideoFormat_WMV2;
    case VideoCodec::kWMV3:
      return MFVideoFormat_WMV3;
    case VideoCodec::kVC1:
      return MFVideoFormat_WVC1;
    case VideoCodec::kMPEG2:
      return MFVideoFormat_MPEG2;
    case VideoCodec::kMPEG4:
      return MFVideoFormat_MP4V;
    default:
      return GUID_NULL;
  }
}

// The H.273 code points of what the decoder read from the stream, over
// what the container said.
ColorInfo OutputColor(IMFMediaType* type, ColorInfo color) {
  UINT32 value = 0;
  if (SUCCEEDED(type->GetUINT32(MF_MT_TRANSFER_FUNCTION, &value))) {
    switch (value) {
      case MFVideoTransFunc_2084:
        color.transfer = 16;
        break;
      case MFVideoTransFunc_HLG:
        color.transfer = 18;
        break;
      case MFVideoTransFunc_709:
        color.transfer = 1;
        break;
      default:
        break;
    }
  }
  if (SUCCEEDED(type->GetUINT32(MF_MT_YUV_MATRIX, &value))) {
    switch (value) {
      case MFVideoTransferMatrix_BT709:
        color.matrix = 1;
        break;
      case MFVideoTransferMatrix_BT601:
        color.matrix = 6;
        break;
      case MFVideoTransferMatrix_BT2020_10:
      case MFVideoTransferMatrix_BT2020_12:
        color.matrix = 9;
        break;
      default:
        break;
    }
  }
  if (SUCCEEDED(type->GetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, &value)) &&
      value != MFNominalRange_Unknown) {
    color.full_range = value == MFNominalRange_0_255;
  }
  return color;
}

}  // namespace

struct MFVideoDecoder::CpuPixelPool {
  std::mutex mutex;
  size_t size = 0;
  std::vector<std::unique_ptr<uint8_t[]>> idle;
};

MFVideoDecoder::MFVideoDecoder(uint32_t accepted_storage,
                               VideoDevice device,
                               bool hardware)
    : device_(std::move(device)),
      hardware_(hardware),
      output_textures_(
          device_.type == VideoDevice::Type::kD3D11Adapter &&
          (accepted_storage &
           (static_cast<uint32_t>(VideoFrameStorage::kD3D11Texture) |
            static_cast<uint32_t>(VideoFrameStorage::kD3D11TextureHdr)))),
      output_hdr_(output_textures_ &&
                  (accepted_storage &
                   static_cast<uint32_t>(VideoFrameStorage::kD3D11TextureHdr))),
      output_rgba_(!output_textures_ &&
                   (accepted_storage &
                    static_cast<uint32_t>(VideoFrameStorage::kCpuRgba)) &&
                   !(accepted_storage &
                     static_cast<uint32_t>(VideoFrameStorage::kCpuBgra))),
      cpu_pixels_(std::make_shared<CpuPixelPool>()) {}

// static
bool MFVideoDecoder::CanDecode(VideoCodec codec) {
  const GUID subtype = Subtype(codec);
  return subtype != GUID_NULL && StartMediaFoundation() &&
         CreateDecoderMft(subtype) != nullptr;
}

MFVideoDecoder::~MFVideoDecoder() {
  if (decoder_) {
    decoder_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
  }
}

bool MFVideoDecoder::Initialize(const VideoConfig& config, std::string* error) {
  const GUID subtype = Subtype(config.codec);
  if (subtype == GUID_NULL) {
    *error = "mediafoundation: unsupported video codec";
    return false;
  }
  const bool nal_units =
      config.codec == VideoCodec::kH264 || config.codec == VideoCodec::kHEVC;
  if (nal_units && !converter_.Initialize(config)) {
    *error = "mediafoundation: invalid codec configuration";
    return false;
  }
  config_ = config;
  if (!StartMediaFoundation()) {
    *error = "mediafoundation: cannot start Media Foundation";
    return false;
  }
  decoder_ = CreateDecoderMft(subtype);
  if (!decoder_) {
    const char* extension =
        config.codec == VideoCodec::kHEVC  ? "HEVC Video Extensions"
        : config.codec == VideoCodec::kVP9 ? "VP9 Video Extensions"
        : config.codec == VideoCodec::kAV1 ? "AV1 Video Extension"
                                           : "Media Feature Pack";
    *error = std::string("mediafoundation: no ") +
             VideoCodecName(config.codec) + " decoder (" + extension + ")";
    return false;
  }
  ComPtr<IMFAttributes> attributes;
  if (FAILED(decoder_->GetAttributes(&attributes)) ||
      (hardware_ &&
       !MFGetAttributeUINT32(attributes.Get(), MF_SA_D3D11_AWARE, FALSE))) {
    *error = "mediafoundation: the decoder cannot decode on D3D11";
    return false;
  }
  if (config.low_delay) {
    attributes->SetUINT32(CODECAPI_AVLowLatencyMode, TRUE);
  }
  if ((hardware_ || output_textures_) && !CreateDevice(error)) {
    return false;
  }
  HRESULT hr = S_OK;
  // Without a device manager the decoder decodes on the CPU.
  if (hardware_ &&
      FAILED(hr = decoder_->ProcessMessage(
                 MFT_MESSAGE_SET_D3D_MANAGER,
                 reinterpret_cast<ULONG_PTR>(device_manager_.Get())))) {
    *error =
        "mediafoundation: MFT_MESSAGE_SET_D3D_MANAGER: " + HResultString(hr);
    return false;
  }

  ComPtr<IMFMediaType> input;
  if (FAILED(MFCreateMediaType(&input))) {
    *error = "mediafoundation: MFCreateMediaType failed";
    return false;
  }
  // ASF supplies the exact media type parsed by Windows, including
  // sequence headers required by WMV/VC-1. Keep it independent of the
  // demuxer so a decoder never mutates shared stream information.
  if (const auto native = std::dynamic_pointer_cast<const MFCodecPrivate>(
          config.codec_private)) {
    if (FAILED(native->type->CopyAllItems(input.Get()))) {
      *error = "mediafoundation: cannot copy ASF video configuration";
      return false;
    }
  } else if (!nal_units && !config.extradata.empty()) {
    input->SetBlob(
        config.codec == VideoCodec::kMPEG2 ? MF_MT_MPEG_SEQUENCE_HEADER
                                           : MF_MT_USER_DATA,
        config.extradata.data(), static_cast<UINT32>(config.extradata.size()));
  }
  input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  input->SetGUID(MF_MT_SUBTYPE, subtype);
  // VPx uses progressive input (as in Chromium's
  // media/gpu/windows/dxva_video_decode_accelerator_win.cc). AV1 is
  // progressive too; H.264 and HEVC may interlace.
  input->SetUINT32(MF_MT_INTERLACE_MODE,
                   nal_units ? MFVideoInterlace_MixedInterlaceOrProgressive
                             : MFVideoInterlace_Progressive);
  if (config.low_delay && config.codec == VideoCodec::kHEVC && !hardware_) {
    // A live packet is one complete picture. Without explicit NAL
    // lengths the software HEVC MFT waits for the next sample to find
    // the picture's end, retaining the last frame indefinitely. A drain
    // releases it but discards the reference pictures needed on resume.
    // MF_NALU_LENGTH_SET / MF_NALU_LENGTH_INFORMATION let it finish each
    // picture while keeping those references (Microsoft's HEVC decoder
    // and NALU length attribute documentation).
    input->SetUINT32(MF_NALU_LENGTH_SET, TRUE);
  }
  if (config.width > 0 && config.height > 0) {
    MFSetAttributeSize(input.Get(), MF_MT_FRAME_SIZE, config.width,
                       config.height);
  }
  hr = decoder_->SetInputType(0, input.Get(), 0);
  if (FAILED(hr)) {
    *error = "mediafoundation: the decoder rejects this stream: " +
             HResultString(hr);
    return false;
  }
  // Without the stream's parameter sets the decoder may offer no output
  // type yet; it asks for one with MF_E_TRANSFORM_STREAM_CHANGE.
  SetOutputType();
  decoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
  decoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
  LOGI("%s decoder opened for %s %dx%d%s", name(), VideoCodecName(config.codec),
       config.width, config.height, hardware_ ? "" : " (software)");
  return true;
}

bool MFVideoDecoder::CreateDevice(std::string* error) {
  auto* adapter = device_.type == VideoDevice::Type::kD3D11Adapter
                      ? static_cast<IDXGIAdapter*>(device_.handle.get())
                      : nullptr;
  HRESULT hr = D3D11CreateDevice(
      adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
      nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
      &d3d11_device_, nullptr, nullptr);
  if (FAILED(hr) && !hardware_) {
    // No GPU or adapter without D3D11 video support (e.g. WARP): retry
    // without D3D11_CREATE_DEVICE_VIDEO_SUPPORT.
    hr = D3D11CreateDevice(
        adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_WARP,
        nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d3d11_device_, nullptr,
        nullptr);
  }
  if (FAILED(hr)) {
    *error = "mediafoundation: D3D11CreateDevice: " + HResultString(hr);
    return false;
  }
  // The decoder uses the device from its own threads too.
  ComPtr<ID3D10Multithread> multithread;
  if (SUCCEEDED(d3d11_device_.As(&multithread))) {
    multithread->SetMultithreadProtected(TRUE);
  }
  UINT token = 0;
  if (FAILED(hr = MFCreateDXGIDeviceManager(&token, &device_manager_)) ||
      FAILED(hr = device_manager_->ResetDevice(d3d11_device_.Get(), token))) {
    *error = "mediafoundation: no DXGI device manager: " + HResultString(hr);
    return false;
  }
  return true;
}

bool MFVideoDecoder::SetOutputType() {
  for (DWORD i = 0;; ++i) {
    ComPtr<IMFMediaType> type;
    if (FAILED(decoder_->GetOutputAvailableType(0, i, &type))) {
      return false;
    }
    GUID subtype = {};
    if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype)) ||
        (subtype != MFVideoFormat_NV12 && subtype != MFVideoFormat_P010) ||
        FAILED(decoder_->SetOutputType(0, type.Get(), 0))) {
      continue;
    }
    UINT32 width = 0;
    UINT32 height = 0;
    MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height);
    format_ =
        subtype == MFVideoFormat_P010 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
    coded_width_ = static_cast<int>(width);
    coded_height_ = static_cast<int>(height);
    // Coded sizes are whole macroblocks (1088 lines for 1080p); the
    // aperture is the picture.
    MFVideoArea area = {};
    if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE,
                                reinterpret_cast<UINT8*>(&area), sizeof(area),
                                nullptr)) &&
        area.Area.cx > 0 && area.Area.cy > 0 &&
        static_cast<UINT32>(area.Area.cx) <= width &&
        static_cast<UINT32>(area.Area.cy) <= height) {
      width = static_cast<UINT32>(area.Area.cx);
      height = static_cast<UINT32>(area.Area.cy);
    }
    width_ = static_cast<int>(width);
    height_ = static_cast<int>(height);
    const ColorInfo color = OutputColor(type.Get(), config_.color);
    color_space_ = DxgiColorSpace(color, height_);
    MFT_OUTPUT_STREAM_INFO info = {};
    provides_samples_ = SUCCEEDED(decoder_->GetOutputStreamInfo(0, &info)) &&
                        (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES);
    LOGI("%s output %s %dx%d transfer=%d matrix=%d%s", name(),
         subtype == MFVideoFormat_P010 ? "P010" : "NV12", width_, height_,
         color.transfer, color.matrix, provides_samples_ ? "" : " (memory)");
    return width_ > 0 && height_ > 0;
  }
}

bool MFVideoDecoder::Decode(const EncodedPacket& packet,
                            const OutputCallback& output) {
  if (packet.end_of_stream) {
    decoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    decoder_->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
    const bool ok = Drain(output);
    decoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    needs_parameter_sets_ = true;
    return ok && !DeviceLost();
  }
  if (!packet.buffer) {
    return true;
  }
  const uint8_t* data = packet.buffer->data();
  size_t size = packet.size();
  if (config_.codec == VideoCodec::kH264 ||
      config_.codec == VideoCodec::kHEVC) {
    // Annex B, with parameter sets again at every keyframe: a flush
    // forgets them. Also before the first sample after a start or flush,
    // keyframe or not: some MP4s' sync sample tables (stss) leave out the
    // first keyframes, and without parameter sets the decoder decodes
    // nothing up to the first sample they list. VP9 frames and AV1 OBUs
    // already have their wire format.
    annexb_.clear();
    if (!converter_.Convert(
            data, size, packet.keyframe || needs_parameter_sets_, &annexb_)) {
      LOGW("%s: malformed sample", name());
      return ++consecutive_errors_ < kMaxConsecutiveErrors;
    }
    needs_parameter_sets_ = false;
    data = annexb_.data();
    size = annexb_.size();
  }
  ComPtr<IMFSample> sample =
      CreateMFSample(data, size, packet.pts, packet.duration);
  if (!sample) {
    LOGE("%s: cannot make a sample", name());
    return false;
  }
  if (config_.low_delay && config_.codec == VideoCodec::kHEVC && !hardware_) {
    // Each length includes its Annex B start code, so the spans cover
    // the entire input sample, including in-band parameter sets.
    std::vector<DWORD> lengths;
    size_t previous = 0;
    for (size_t i = 0; i + 3 <= annexb_.size(); ++i) {
      size_t prefix = 0;
      if (annexb_[i] == 0 && annexb_[i + 1] == 0) {
        if (annexb_[i + 2] == 1) {
          prefix = 3;
        } else if (i + 4 <= annexb_.size() && annexb_[i + 2] == 0 &&
                   annexb_[i + 3] == 1) {
          prefix = 4;
        }
      }
      if (prefix != 0) {
        if (i > previous) {
          lengths.push_back(static_cast<DWORD>(i - previous));
        }
        previous = i;
        i += prefix - 1;
      }
    }
    lengths.push_back(static_cast<DWORD>(annexb_.size() - previous));
    if (lengths.size() > MAXDWORD / sizeof(DWORD) ||
        FAILED(sample->SetBlob(
            MF_NALU_LENGTH_INFORMATION,
            reinterpret_cast<const uint8_t*>(lengths.data()),
            static_cast<UINT32>(lengths.size() * sizeof(DWORD))))) {
      LOGE("%s: cannot describe the input NAL lengths", name());
      return false;
    }
  }
  HRESULT hr = decoder_->ProcessInput(0, sample.Get(), 0);
  if (hr == MF_E_NOTACCEPTING) {
    if (!Drain(output)) {
      return false;
    }
    hr = decoder_->ProcessInput(0, sample.Get(), 0);
  }
  if (FAILED(hr)) {
    LOGW("%s: ProcessInput: %s", name(), HResultString(hr).c_str());
    consecutive_errors_++;
  }
  if (!Drain(output) || DeviceLost()) {
    return false;
  }
  return consecutive_errors_ < kMaxConsecutiveErrors;
}

bool MFVideoDecoder::Drain(const OutputCallback& output) {
  for (;;) {
    MFT_OUTPUT_DATA_BUFFER buffer = {};
    ComPtr<IMFSample> sample;
    if (!hardware_ && !provides_samples_) {
      // A software decoder writes into a sample of ours.
      // Upload() copies each picture out, so one sample serves them all.
      MFT_OUTPUT_STREAM_INFO info = {};
      decoder_->GetOutputStreamInfo(0, &info);
      const DWORD size = std::max<DWORD>(info.cbSize, 1);
      if (!output_sample_ || output_size_ < size) {
        output_sample_ = CreateMFOutputSample(size);
        output_size_ = output_sample_ ? size : 0;
        if (!output_sample_) {
          return false;
        }
      }
      ComPtr<IMFMediaBuffer> memory;
      if (SUCCEEDED(output_sample_->GetBufferByIndex(0, &memory))) {
        memory->SetCurrentLength(0);
      }
      sample = output_sample_;
      buffer.pSample = sample.Get();
    }
    DWORD status = 0;
    HRESULT hr = decoder_->ProcessOutput(0, 1, &buffer, &status);
    if (buffer.pSample != sample.Get()) {
      sample.Attach(buffer.pSample);
    }
    if (buffer.pEvents) {
      buffer.pEvents->Release();
    }
    if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
      return true;
    }
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
      if (!SetOutputType()) {
        LOGW("%s: no NV12 or P010 output for this stream", name());
        return false;
      }
      continue;
    }
    if (FAILED(hr)) {
      LOGW("%s: ProcessOutput: %s", name(), HResultString(hr).c_str());
      return false;
    }
    if (hardware_ && !provides_samples_) {
      // Decoding to system memory: the GPU is not decoding.
      LOGW("%s: the decoder does not decode on the GPU", name());
      return false;
    }
    if (!sample) {
      continue;
    }
    consecutive_errors_ = 0;
    std::shared_ptr<VideoFrame> frame = CreateFrame(sample.Get());
    // Released before the frame goes out, so the decoder's pool never
    // waits on frames the renderer queues.
    sample.Reset();
    if (!frame) {
      return false;
    }
    output(std::move(frame));
  }
}

bool MFVideoDecoder::Upload(IMFSample* sample) {
  if (coded_width_ <= 0 || coded_height_ <= 0) {
    return false;
  }
  D3D11_TEXTURE2D_DESC desc = {};
  if (upload_) {
    upload_->GetDesc(&desc);
  }
  if (!upload_ || desc.Format != format_ ||
      desc.Width != static_cast<UINT>(coded_width_) ||
      desc.Height != static_cast<UINT>(coded_height_)) {
    upload_.Reset();
    desc = {};
    desc.Width = static_cast<UINT>(coded_width_);
    desc.Height = static_cast<UINT>(coded_height_);
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = format_;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    if (FAILED(d3d11_device_->CreateTexture2D(&desc, nullptr, &upload_))) {
      LOGW("%s: cannot make a %dx%d upload texture", name(), coded_width_,
           coded_height_);
      return false;
    }
  }
  ComPtr<IMFMediaBuffer> buffer;
  if (FAILED(sample->ConvertToContiguousBuffer(&buffer))) {
    return false;
  }
  // Both planes, the chroma right after the coded height of luma rows,
  // which is how UpdateSubresource() takes planar formats.
  const LONG row_bytes = coded_width_ * (format_ == DXGI_FORMAT_P010 ? 2 : 1);
  ComPtr<IMF2DBuffer> buffer_2d;
  BYTE* data = nullptr;
  LONG pitch = 0;
  DWORD length = 0;
  bool ok = false;
  if (SUCCEEDED(buffer.As(&buffer_2d)) &&
      SUCCEEDED(buffer_2d->Lock2D(&data, &pitch))) {
    ok = pitch >= row_bytes;
    if (ok) {
      ComPtr<ID3D11DeviceContext> context;
      d3d11_device_->GetImmediateContext(&context);
      context->UpdateSubresource(upload_.Get(), 0, nullptr, data,
                                 static_cast<UINT>(pitch), 0);
    }
    buffer_2d->Unlock2D();
  } else if (SUCCEEDED(buffer->Lock(&data, nullptr, &length))) {
    ok = length >= static_cast<DWORD>(row_bytes) * coded_height_ * 3 / 2;
    if (ok) {
      ComPtr<ID3D11DeviceContext> context;
      d3d11_device_->GetImmediateContext(&context);
      context->UpdateSubresource(upload_.Get(), 0, nullptr, data,
                                 static_cast<UINT>(row_bytes), 0);
    }
    buffer->Unlock();
  }
  return ok;
}

std::shared_ptr<VideoFrame> MFVideoDecoder::ConvertCpu(IMFSample* sample) {
  if (width_ <= 0 || height_ <= 0 || coded_width_ < width_ ||
      coded_height_ < height_ ||
      (format_ != DXGI_FORMAT_NV12 && format_ != DXGI_FORMAT_P010)) {
    return nullptr;
  }
  ComPtr<IMFMediaBuffer> buffer;
  if (FAILED(sample->ConvertToContiguousBuffer(&buffer))) {
    return nullptr;
  }
  const LONG row_bytes = coded_width_ * (format_ == DXGI_FORMAT_P010 ? 2 : 1);
  const int stride = width_ * 4;
  const size_t size =
      static_cast<size_t>(stride) * static_cast<size_t>(height_);

  std::unique_ptr<uint8_t[]> pixels;
  std::vector<std::unique_ptr<uint8_t[]>> unused;
  {
    std::lock_guard<std::mutex> lock(cpu_pixels_->mutex);
    if (cpu_pixels_->size != size) {
      unused.swap(cpu_pixels_->idle);
      cpu_pixels_->size = size;
    } else if (!cpu_pixels_->idle.empty()) {
      pixels = std::move(cpu_pixels_->idle.back());
      cpu_pixels_->idle.pop_back();
    }
  }
  if (!pixels) {
    pixels = std::make_unique_for_overwrite<uint8_t[]>(size);
  }

  ComPtr<IMF2DBuffer> buffer_2d;
  BYTE* data = nullptr;
  LONG pitch = 0;
  DWORD length = 0;
  bool ok = false;
  auto convert = [&](const uint8_t* src, size_t src_pitch) {
    if (format_ == DXGI_FORMAT_P010) {
      if (output_rgba_) {
        ConvertP010ToRgb<true>(src, src_pitch, coded_height_, width_, height_,
                               color_space_, pixels.get());
      } else {
        ConvertP010ToRgb<false>(src, src_pitch, coded_height_, width_, height_,
                                color_space_, pixels.get());
      }
    } else if (output_rgba_) {
      ConvertNv12ToRgb<true>(src, src_pitch, coded_height_, width_, height_,
                             color_space_, pixels.get());
    } else {
      ConvertNv12ToRgb<false>(src, src_pitch, coded_height_, width_, height_,
                              color_space_, pixels.get());
    }
  };
  if (SUCCEEDED(buffer.As(&buffer_2d)) &&
      SUCCEEDED(buffer_2d->Lock2D(&data, &pitch))) {
    ok = pitch >= row_bytes;
    if (ok) {
      convert(data, static_cast<size_t>(pitch));
    }
    buffer_2d->Unlock2D();
  } else if (SUCCEEDED(buffer->Lock(&data, nullptr, &length))) {
    ok = length >= static_cast<DWORD>(row_bytes) * coded_height_ * 3 / 2;
    if (ok) {
      convert(data, static_cast<size_t>(row_bytes));
    }
    buffer->Unlock();
  }
  if (!ok) {
    return nullptr;
  }

  auto frame = std::make_shared<VideoFrame>();
  frame->storage =
      output_rgba_ ? VideoFrameStorage::kCpuRgba : VideoFrameStorage::kCpuBgra;
  frame->width = width_;
  frame->height = height_;
  frame->data = pixels.get();
  frame->stride = stride;
  frame->owner = std::shared_ptr<void>(
      pixels.release(), [pool = cpu_pixels_, size](void* ptr) {
        std::unique_ptr<uint8_t[]> buf(static_cast<uint8_t*>(ptr));
        std::lock_guard<std::mutex> lock(pool->mutex);
        if (pool->size == size && pool->idle.size() < kMaxIdleCpuBuffers) {
          pool->idle.push_back(std::move(buf));
        }
      });
  return frame;
}

std::shared_ptr<VideoFrame> MFVideoDecoder::CreateFrame(IMFSample* sample) {
  std::shared_ptr<VideoFrame> frame;
  if (!hardware_ && !output_textures_) {
    frame = ConvertCpu(sample);
  } else {
    ComPtr<ID3D11Texture2D> texture;
    UINT slice = 0;
    if (!hardware_) {
      if (!Upload(sample)) {
        LOGW("%s: cannot upload a frame", name());
        return nullptr;
      }
      texture = upload_;
    } else {
      ComPtr<IMFMediaBuffer> buffer;
      ComPtr<IMFDXGIBuffer> dxgi;
      if (FAILED(sample->GetBufferByIndex(0, &buffer)) ||
          FAILED(buffer.As(&dxgi)) ||
          FAILED(dxgi->GetResource(IID_PPV_ARGS(&texture))) ||
          FAILED(dxgi->GetSubresourceIndex(&slice))) {
        LOGW("%s: output is not a D3D11 texture", name());
        return nullptr;
      }
    }
    frame = processor_.Convert(texture.Get(), slice, width_, height_,
                               color_space_, output_hdr_, output_textures_);
    if (frame && !output_textures_) {
      frame = processor_.Download(*frame);
    }
  }
  if (!frame) {
    LOGW("%s: cannot convert a frame", name());
    return nullptr;
  }
  if (!logged_output_) {
    logged_output_ = true;
    LOGI("%s frames go out as %s", name(),
         output_textures_
             ? "D3D11 textures"
             : (output_rgba_ && !hardware_ ? "CPU RGBA" : "CPU BGRA"));
  }
  LONGLONG time = 0;
  frame->pts =
      SUCCEEDED(sample->GetSampleTime(&time)) ? time / 10 : kNoTimestamp;
  frame->duration =
      SUCCEEDED(sample->GetSampleDuration(&time)) && time > 0 ? time / 10 : 0;
  return frame;
}

bool MFVideoDecoder::DeviceLost() {
  if (!d3d11_device_) {
    return false;
  }
  // After a GPU reset every call fails, or frames silently fail to convert;
  // report it at once so the renderer can rebuild on a new device.
  HRESULT reason = d3d11_device_->GetDeviceRemovedReason();
  if (FAILED(reason)) {
    LOGW("D3D11 device removed: %s", HResultString(reason).c_str());
    return true;
  }
  return false;
}

void MFVideoDecoder::Flush() {
  decoder_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
  consecutive_errors_ = 0;
  needs_parameter_sets_ = true;
}

}  // namespace lychee
