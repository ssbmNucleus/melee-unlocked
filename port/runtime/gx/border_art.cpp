// Border art drawn behind the game picture.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_optional_work.h"
#include "border_art.h"
#include "../host/host_log.h"
#include <string>
#include <vector>
#include "../host/test_env.h"
#include "../host/user_data.h"
#include <windows.h>
#ifdef _WIN32
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propvarutil.h>
#include <shlobj.h>
#include <wincodec.h>
#include <wrl/client.h>
#else
#include <shellapi.h>
#include "full/linux_media.h"
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <thread>

#ifdef _WIN32
using Microsoft::WRL::ComPtr;
#pragma comment(lib, "windowscodecs.lib")
#endif

namespace gx::border_art {
namespace {

std::filesystem::path exe_directory() {
#ifdef __APPLE__
  return std::filesystem::current_path();  // writable media folders belong to the selected profile
#endif
  wchar_t path[32768]{};
  DWORD n = GetModuleFileNameW(nullptr, path, (DWORD)std::size(path));
  if (!n || n >= std::size(path)) return std::filesystem::current_path();
  return std::filesystem::path(path).parent_path();
}

std::filesystem::path media_root(const char* name) {
  if (host::test_env::agent_copy()) return host::user_data::agent_dir() / name;
  return exe_directory() / name;
}

class Decoder {
 public:
  explicit Decoder(const char* label = "border art") : label_(label) {}
  ~Decoder() {
    stop();
#ifdef _WIN32
    if (media_foundation_) MFShutdown();
#endif
  }

  void start(const std::filesystem::path& path) {
#ifdef _WIN32
    if (!media_foundation_) {
      const HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
      if (FAILED(hr)) { set_error(hr_text("Media Foundation startup failed", hr)); return; }
      media_foundation_ = true;
    }
#endif
    if (path_ == path && worker_.joinable()) return;
    stop();
    path_ = path;
    stopping_ = false;
    worker_ = std::thread([this] { host::optional_work(label_, [this] { run(); }); });
  }

  void stop() {
    stopping_ = true;
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
    std::lock_guard<std::mutex> lock(mutex_);
    frame_.reset();
    path_.clear();
  }

  std::shared_ptr<const Frame> frame() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return frame_;
  }

 private:
#ifdef _WIN32
  bool media_foundation_ = false;
  static std::string hr_text(const char* what, HRESULT hr) {
    char out[160];
    std::snprintf(out, sizeof out, "%s (HRESULT %08lX)", what, (unsigned long)hr);
    return out;
  }
#endif

  bool wait_until(std::chrono::steady_clock::time_point deadline) {
    std::unique_lock<std::mutex> lock(wait_mutex_);
    cv_.wait_until(lock, deadline, [&] { return stopping_.load(); });
    return !stopping_;
  }

  void set_error(std::string text) {
    host::log("%s: %s", label_, text.c_str());
  }

#ifndef _WIN32
  // Linux: the same loop as the Media Foundation one below, on FFmpeg. Frames come out with the
  // bottom row first, as the Windows decoder's do, so the renderers display them alike.
  void run() {
    linux_media::VideoReader reader;
    std::string error;
    if (!reader.open(path_, &error)) { set_error("cannot open MP4: " + error); return; }
    const uint32_t width = reader.width(), height = reader.height();
    if (!width || !height || width > 3840 || height > 2160) { set_error("video dimensions are missing or exceed 3840x2160"); return; }
    bool rewind = false;
    bool failed = false;
    while (!stopping_) {
      if (rewind) reader.rewind();
      rewind = true;
      const auto wall_start = std::chrono::steady_clock::now();
      int64_t first_time = -1;
      failed = false;
      while (!stopping_) {
        auto next = std::make_shared<Frame>();
        int64_t sample_time = 0;
        const int got = reader.read(next->bgra, &sample_time, &error);
        if (got < 0) { set_error(error); failed = true; break; }
        if (got == 0) break;
        if (first_time < 0) first_time = sample_time;
        const auto deadline = wall_start + std::chrono::nanoseconds((sample_time - first_time) * 100);
        if (!wait_until(deadline)) break;
        next->width = width; next->height = height; next->serial = ++serial_;
        for (size_t p = 3; p < next->bgra.size(); p += 4) next->bgra[p] = 255;
        std::lock_guard<std::mutex> lock(mutex_);
        frame_ = std::move(next);
      }
      if (failed) {
        std::unique_lock<std::mutex> lock(wait_mutex_);
        cv_.wait_for(lock, std::chrono::milliseconds(500), [&] { return stopping_.load(); });
      }
    }
  }
#else
  void run() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IMFAttributes> attrs;
    HRESULT hr = MFCreateAttributes(&attrs, 3);
    if (SUCCEEDED(hr)) hr = attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    if (SUCCEEDED(hr)) hr = attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    ComPtr<IMFSourceReader> reader;
    if (SUCCEEDED(hr)) hr = MFCreateSourceReaderFromURL(path_.c_str(), attrs.Get(), &reader);
    if (FAILED(hr)) {
      set_error(hr_text("cannot open MP4", hr));
      CoUninitialize();
      return;
    }

    reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
    reader->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
    ComPtr<IMFMediaType> type;
    hr = MFCreateMediaType(&type);
    if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    if (SUCCEEDED(hr)) hr = reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,
                                                        nullptr, type.Get());
    if (FAILED(hr)) {
      set_error(hr_text("unsupported video format", hr));
      CoUninitialize();
      return;
    }

    ComPtr<IMFMediaType> actual;
    UINT32 width = 0, height = 0;
    hr = reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &actual);
    if (SUCCEEDED(hr)) hr = MFGetAttributeSize(actual.Get(), MF_MT_FRAME_SIZE, &width, &height);
    if (FAILED(hr) || !width || !height || width > 3840 || height > 2160) {
      set_error("video dimensions are missing or exceed 3840x2160");
      CoUninitialize();
      return;
    }
    LONG stride = (LONG)width * 4;
    actual->GetUINT32(MF_MT_DEFAULT_STRIDE, reinterpret_cast<UINT32*>(&stride));

    while (!stopping_) {
      PROPVARIANT pos;
      PropVariantInit(&pos);
      pos.vt = VT_I8;
      pos.hVal.QuadPart = 0;
      reader->SetCurrentPosition(GUID_NULL, pos);
      PropVariantClear(&pos);
      const auto wall_start = std::chrono::steady_clock::now();
      LONGLONG first_time = -1;

      while (!stopping_) {
        DWORD flags = 0;
        LONGLONG sample_time = 0;
        ComPtr<IMFSample> sample;
        hr = reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags,
                                &sample_time, &sample);
        if (FAILED(hr)) { set_error(hr_text("video decode failed", hr)); break; }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (!sample) continue;
        if (first_time < 0) first_time = sample_time;
        const auto deadline = wall_start + std::chrono::nanoseconds((sample_time - first_time) * 100);
        if (!wait_until(deadline)) break;

        ComPtr<IMFMediaBuffer> buffer;
        hr = sample->ConvertToContiguousBuffer(&buffer);
        BYTE* bytes = nullptr;
        DWORD length = 0;
        if (SUCCEEDED(hr)) hr = buffer->Lock(&bytes, nullptr, &length);
        if (FAILED(hr)) { set_error(hr_text("cannot read decoded frame", hr)); break; }

        auto next = std::make_shared<Frame>();
        next->width = width;
        next->height = height;
        next->serial = ++serial_;
        next->bgra.resize((size_t)width * height * 4);
        const size_t row_bytes = (size_t)width * 4;
        const size_t source_stride = (size_t)(stride < 0 ? -stride : stride);
        if (source_stride >= row_bytes && source_stride * height <= length) {
          for (UINT32 y = 0; y < height; ++y) {
            const UINT32 source_y = stride < 0 ? y : height - 1 - y;
            std::memcpy(next->bgra.data() + (size_t)y * row_bytes,
                        bytes + (size_t)source_y * source_stride, row_bytes);
          }
          // RGB32's unused high byte is not guaranteed to be opaque.
          for (size_t p = 3; p < next->bgra.size(); p += 4) next->bgra[p] = 255;
        } else {
          next.reset();
          set_error("decoded frame has an invalid stride");
        }
        buffer->Unlock();
        if (next) {
          std::lock_guard<std::mutex> lock(mutex_);
          frame_ = std::move(next);
        }
      }
      // EOS loops immediately until the border changes. A decode error pauses briefly so a bad
      // file cannot spin a CPU core and flood the log.
      if (FAILED(hr)) {
        std::unique_lock<std::mutex> lock(wait_mutex_);
        cv_.wait_for(lock, std::chrono::milliseconds(500), [&] { return stopping_.load(); });
      }
    }
    CoUninitialize();
  }
#endif

  std::filesystem::path path_;
  mutable std::mutex mutex_;
  std::mutex wait_mutex_;
  std::condition_variable cv_;
  std::thread worker_;
  const char* label_;
  uint64_t serial_ = 0;  // Do not reuse the last uploaded serial on reentry.
  std::atomic<bool> stopping_{false};
  std::shared_ptr<const Frame> frame_;
};

// ---- border art: a picture or looping video behind the game picture, in the bars beside it ----
// Files come from the Borders folder beside the program:
// PNG, JPG and BMP through the Windows imaging codecs, plus MP4. Presentation only.
class Border {
 public:
  Border() {
    root_ = media_root("Borders");
    std::error_code ec;
    std::filesystem::create_directories(root_, ec);
  }
  void select(const std::string& name) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (name == name_) return;
    name_ = name;
    decoder_.stop();
    still_.reset();
    video_ = false;
    if (name.empty()) return;
    const std::filesystem::path file = std::filesystem::u8path(name).filename();   // a name inside the folder, never a path
    const std::filesystem::path path = root_ / file;
    const int what = kind(path);
    std::error_code ec;
    if (what == 0 || !std::filesystem::is_regular_file(path, ec)) {
      host::log("border art: %s is not in the Borders folder (PNG, JPG, BMP or MP4); the bars stay black", name.c_str());
      return;
    }
    if (what == 2) {
      decoder_.start(path);
      video_ = true;
      host::log("border art: playing %s", name.c_str());
      return;
    }
    still_ = load(path);
    if (still_) host::log("border art: %s, %ux%u", name.c_str(), still_->width, still_->height);
    else host::log("border art: %s could not be read as a picture; the bars stay black", name.c_str());
  }
  std::shared_ptr<const Frame> frame(bool* rows_reversed) {
    std::lock_guard<std::mutex> lock(mutex_);
    *rows_reversed = video_;
    return video_ ? decoder_.frame() : still_;
  }
  void open() {
    std::error_code ec;
    std::filesystem::create_directories(root_, ec);
    ShellExecuteW(nullptr, L"open", root_.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  }

 private:
  static int kind(const std::filesystem::path& path) {   // 0 not usable, 1 picture, 2 video
    std::wstring ext = path.extension().wstring();
    for (wchar_t& c : ext) c = (wchar_t)towlower(c);
    if (ext == L".png" || ext == L".jpg" || ext == L".jpeg" || ext == L".bmp") return 1;
    return ext == L".mp4" ? 2 : 0;
  }
  // Decoded once, at most 2560x1440: larger pictures are scaled down, since each frame slot of the
  // renderer keeps its own copy and uploads it through the shared upload buffer.
  static std::shared_ptr<const Frame> load(const std::filesystem::path& path) {
#ifndef _WIN32
    auto picture = std::make_shared<Frame>();
    if (!linux_media::load_picture(path, 2560, 1440, &picture->width, &picture->height, picture->bgra)) return nullptr;
    static std::atomic<uint64_t> loads{0};
    picture->serial = 0x8000000000000000ull + ++loads;   // never a video frame's serial
    return picture;
#else
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::shared_ptr<Frame> out = std::make_shared<Frame>();
    {
      ComPtr<IWICImagingFactory> factory;
      ComPtr<IWICBitmapDecoder> decoder;
      ComPtr<IWICBitmapFrameDecode> first;
      ComPtr<IWICFormatConverter> converter;
      HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
      if (SUCCEEDED(hr)) hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder);
      if (SUCCEEDED(hr)) hr = decoder->GetFrame(0, &first);
      UINT w = 0, h = 0;
      if (SUCCEEDED(hr)) hr = first->GetSize(&w, &h);
      if (SUCCEEDED(hr) && (!w || !h)) hr = E_FAIL;
      ComPtr<IWICBitmapSource> source = first;
      if (SUCCEEDED(hr) && (w > 2560 || h > 1440)) {
        const double fit = std::min(2560.0 / w, 1440.0 / h);
        const UINT nw = std::max<UINT>(1, (UINT)(w * fit)), nh = std::max<UINT>(1, (UINT)(h * fit));
        ComPtr<IWICBitmapScaler> scaler;
        hr = factory->CreateBitmapScaler(&scaler);
        if (SUCCEEDED(hr)) hr = scaler->Initialize(first.Get(), nw, nh, WICBitmapInterpolationModeFant);
        if (SUCCEEDED(hr)) { source = scaler; w = nw; h = nh; }
      }
      if (SUCCEEDED(hr)) hr = factory->CreateFormatConverter(&converter);
      if (SUCCEEDED(hr)) hr = converter->Initialize(source.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
      if (SUCCEEDED(hr)) {
        out->bgra.resize((size_t)w * h * 4);
        hr = converter->CopyPixels(nullptr, w * 4, (UINT)out->bgra.size(), out->bgra.data());
      }
      if (SUCCEEDED(hr)) {
        static std::atomic<uint64_t> loads{0};
        out->width = w; out->height = h;
        out->serial = 0x8000000000000000ull + ++loads;   // never a video frame's serial
      } else out.reset();
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return out;
#endif
  }

  std::filesystem::path root_;
  std::mutex mutex_;
  std::string name_;
  std::shared_ptr<const Frame> still_;
  Decoder decoder_;
  bool video_ = false;
};
Border& border() {
  static Border value;
  return value;
}

}  // namespace

void report_backend_failure(const std::string& message) {
  host::log("border art: %s; the bars stay black", message.c_str());
}

void set_border(const std::string& file) { border().select(file); }
std::shared_ptr<const Frame> border_frame(bool* rows_reversed) { return border().frame(rows_reversed); }
void open_border_folder() { border().open(); }
void open_video_folder() {
  const auto folder = media_root("VideoBackgrounds");
  std::error_code ec;
  std::filesystem::create_directories(folder, ec);
  ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

CssLayer css_layer(const gx::Frame& frame, bool enabled) {
  static Decoder decoder("character select video");
  static bool active = false;
  const bool play = enabled && css_scene(frame);
  if (active != play) {
    active = play;
    if (!play) decoder.stop();
    else {
      const auto path = media_root("VideoBackgrounds") / "css.mp4";
      std::error_code ec;
      if (std::filesystem::is_regular_file(path, ec)) decoder.start(path);
    }
  }
  if (!play) return {};
  const auto image = decoder.frame();
  if (!image) return {};
  for (const auto& copy : frame.copies)
    if (copy.to_xfb && copy.src_w && copy.src_h) return {css_foreground(frame), &copy, image};
  return {};
}

}  // namespace gx::border_art
