#include <windows.h>
#include <wincodec.h>

#include <dml_provider_factory.h>
#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "feeds.h"
#include "lenscord_plugin.h"

namespace {

enum ParamIndex { kMode, kImage, kVideo, kMonitor, kBlur, kPersonSize, kPosition, kQuality, kEdge, kGpu, kShowMask, kParamCount };

const char* const kModes[] = {"Eigenes Bild", "Weichzeichnen", "Video (Endlosschleife)", "Bildschirm (Präsentation)"};
const char* const kPositions[] = {"Unten rechts", "Unten links", "Unten Mitte"};
const char* const kQualities[] = {"Schnell", "Hoch (feine Haare)"};

const LcParam kParams[kParamCount] = {
    {"mode", "Hintergrund", "Bild, Video oder dein Bildschirm als Hintergrund, oder den echten Hintergrund weichzeichnen. Tipp für Präsentationen: In Lenscord \"Horizontal spiegeln\" ausschalten, sonst ist die Schrift spiegelverkehrt.",
     LC_PARAM_CHOICE, 0, 3, 0, nullptr, kModes, 4},
    {"image", "Hintergrundbild", "Wird passend zugeschnitten, wie bei Zoom.", LC_PARAM_FILE, 0, 0, 0,
     "Bilder|*.jpg;*.jpeg;*.png;*.bmp;*.webp;*.heic", nullptr, 0},
    {"video", "Hintergrundvideo", "Läuft ohne Ton in Endlosschleife und wird passend zugeschnitten.", LC_PARAM_FILE, 0, 0, 0,
     "Videos|*.mp4;*.mov;*.m4v;*.wmv;*.avi;*.mkv", nullptr, 0},
    {"monitor", "Bildschirm Nr.", "Welcher Monitor als Hintergrund gezeigt wird (1 = Hauptbildschirm).", LC_PARAM_INT, 1, 6, 1, "Bildschirm %d",
     nullptr, 0},
    {"blur", "Unschärfe", "Stärke des Weichzeichners.", LC_PARAM_FLOAT, 0, 100, 60, "%.0f %%", nullptr, 0},
    {"person_size", "Personengröße", "Verkleinert dich, z. B. damit Folien sichtbar bleiben. 100 % = normale Größe.", LC_PARAM_FLOAT, 20, 100,
     100, "%.0f %%", nullptr, 0},
    {"position", "Position", "Wo du erscheinst, wenn die Personengröße unter 100 % liegt.", LC_PARAM_CHOICE, 0, 2, 0, nullptr, kPositions, 3},
    {"quality", "Qualität", "Hoch trennt auch Haare sauber, braucht aber deutlich mehr Rechenleistung (Grafikkarte empfohlen).",
     LC_PARAM_CHOICE, 0, 1, 1, nullptr, kQualities, 2},
    {"edge", "Kantenschärfe", "Wie hart der Übergang zwischen dir und dem Hintergrund ist.", LC_PARAM_FLOAT, 0, 100, 50,
     "%.0f %%", nullptr, 0},
    {"gpu", "Grafikkarte nutzen", "Rechnet die KI in Qualität Hoch auf der Grafikkarte (DirectML). Ohne passende Grafikkarte wird automatisch der Prozessor verwendet.",
     LC_PARAM_BOOL, 0, 1, 1, nullptr, nullptr, 0},
    {"show_mask", "Maske anzeigen", "Zeigt, was als Person (weiß) und als Hintergrund (schwarz) erkannt wird.", LC_PARAM_BOOL, 0,
     1, 0, nullptr, nullptr, 0},
};

template <class F>
void ParallelRows(int begin, int end, const F& fn) {
    const int threads = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 1, 1, 6);
    if (end - begin < 64 || threads == 1) {
        for (int i = begin; i < end; ++i) fn(i);
        return;
    }
    std::atomic<int> next{begin};
    auto work = [&] {
        for (int i; (i = next.fetch_add(16)) < end;)
            for (int j = i; j < std::min(i + 16, end); ++j) fn(j);
    };
    std::vector<std::thread> pool;
    for (int t = 1; t < threads; ++t) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();
}

inline float Smooth(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

inline float BilinearF(const float* p, int w, int h, float x, float y) {
    x = std::clamp(x, 0.0f, static_cast<float>(w - 1));
    y = std::clamp(y, 0.0f, static_cast<float>(h - 1));
    const int x0 = static_cast<int>(x), y0 = static_cast<int>(y);
    const int x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
    const float fx = x - x0, fy = y - y0;
    const float a = p[y0 * w + x0] + (p[y0 * w + x1] - p[y0 * w + x0]) * fx;
    const float b = p[y1 * w + x0] + (p[y1 * w + x1] - p[y1 * w + x0]) * fx;
    return a + (b - a) * fy;
}

void FrameRgb(const LcFrame& f, int x, int y, float& r, float& g, float& b) {
    x = std::clamp(x, 0, f.width - 1);
    y = std::clamp(y, 0, f.height - 1);
    const float yy = (f.y[static_cast<size_t>(y) * f.y_stride + x] - 16.0f) * (1.0f / 219.0f);
    const uint8_t* uv = f.uv + static_cast<size_t>(y / 2) * f.uv_stride + (x / 2) * 2;
    const float cb = (uv[0] - 128.0f) * (1.0f / 224.0f), cr = (uv[1] - 128.0f) * (1.0f / 224.0f);
    r = std::clamp(yy + 1.5748f * cr, 0.0f, 1.0f);
    g = std::clamp(yy - 0.1873f * cb - 0.4681f * cr, 0.0f, 1.0f);
    b = std::clamp(yy + 1.8556f * cb, 0.0f, 1.0f);
}

std::wstring Widen(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

uint8_t C8(float v) { return static_cast<uint8_t>(std::clamp(v + 0.5f, 0.0f, 255.0f)); }

bool LoadImageNv12(const std::wstring& path, int w, int h, std::vector<uint8_t>& y, std::vector<uint8_t>& uv) {
    IWICImagingFactory* wic = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    IWICBitmapClipper* clip = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    std::vector<uint8_t> bgra(static_cast<size_t>(w) * h * 4);
    bool ok = false;
    UINT sw = 0, sh = 0;
    if (SUCCEEDED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) &&
        SUCCEEDED(dec->GetFrame(0, &frame)) && SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                   WICBitmapPaletteTypeCustom)) &&
        SUCCEEDED(conv->GetSize(&sw, &sh)) && sw > 0 && sh > 0) {
        WICRect rc{0, 0, static_cast<INT>(sw), static_cast<INT>(sh)};
        if (static_cast<double>(sw) / sh > static_cast<double>(w) / h) {
            rc.Width = static_cast<INT>(static_cast<double>(sh) * w / h);
            rc.X = (static_cast<INT>(sw) - rc.Width) / 2;
        } else {
            rc.Height = static_cast<INT>(static_cast<double>(sw) * h / w);
            rc.Y = (static_cast<INT>(sh) - rc.Height) / 2;
        }
        if (SUCCEEDED(wic->CreateBitmapClipper(&clip)) && SUCCEEDED(clip->Initialize(conv, &rc)) &&
            SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
            SUCCEEDED(scaler->Initialize(clip, w, h, WICBitmapInterpolationModeHighQualityCubic)) &&
            SUCCEEDED(scaler->CopyPixels(nullptr, w * 4, static_cast<UINT>(bgra.size()), bgra.data())))
            ok = true;
    }
    if (scaler) scaler->Release();
    if (clip) clip->Release();
    if (conv) conv->Release();
    if (frame) frame->Release();
    if (dec) dec->Release();
    wic->Release();
    if (!ok) return false;

    y.assign(static_cast<size_t>(w) * h, 16);
    uv.assign(static_cast<size_t>(w) * (h / 2), 128);
    ParallelRows(0, h, [&](int row) {
        for (int x = 0; x < w; ++x) {
            const uint8_t* p = &bgra[(static_cast<size_t>(row) * w + x) * 4];
            const float r = p[2] / 255.0f, g = p[1] / 255.0f, b = p[0] / 255.0f;
            const float yy = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            y[static_cast<size_t>(row) * w + x] = C8(16 + 219 * yy);
            if (!(x & 1) && !(row & 1)) {
                uint8_t* c = &uv[static_cast<size_t>(row / 2) * w + x];
                c[0] = C8(128 + 224 * (b - yy) / 1.8556f);
                c[1] = C8(128 + 224 * (r - yy) / 1.5748f);
            }
        }
    });
    return true;
}

class Background {
public:
    explicit Background(const LcHost* host) : host_(*host), env_(ORT_LOGGING_LEVEL_ERROR, "lenscord-background") {
        for (int i = 0; i < kParamCount; ++i) params_[i] = kParams[i].default_value;
        dir_ = Widen(host->plugin_dir ? host->plugin_dir : "");
        status_ = "Wartet auf Videobild";
    }

    void SetParam(const char* id, float value) {
        for (int i = 0; i < kParamCount; ++i)
            if (std::strcmp(kParams[i].id, id) == 0) params_[i] = value;
    }

    void SetText(const char* id, const char* value) {
        if (std::strcmp(id, "image") == 0) {
            imagePath_ = value ? value : "";
            imageKey_.clear();
        } else if (std::strcmp(id, "video") == 0) {
            videoPath_ = value ? value : "";
        }
    }

    const char* Status() const { return status_.c_str(); }

    int32_t Process(LcFrame* f) {
        if (f->width < 64 || f->height < 64) return 0;
        try {
            const int quality = params_[kQuality] >= 0.5f ? 1 : 0;
            const bool gpu = params_[kGpu] >= 0.5f && quality == 1;
            if (!coarse_ || quality != sessionQuality_ || gpu != sessionGpu_) CreateSession(quality, gpu);
            const int64_t dt = f->timestamp_us - lastTimestamp_;
            lastTimestamp_ = f->timestamp_us;
            const bool highRate = dt > 0 && dt < 25000;
            const bool sizeChanged = f->width / 2 != hw_ || f->height / 2 != hh_;
            bool segmented = false;
            if (!highRate || sizeChanged || alpha_.empty() || (frameIndex_++ & 1) == 0) {
                Segment(*f);
                BuildAlphaMap(*f);
                segmented = true;
            }
            if (params_[kShowMask] >= 0.5f) {
                ShowMask(*f);
                return 0;
            }
            const int mode = static_cast<int>(params_[kMode] + 0.5f);
            std::string note, label = "Weichgezeichnet";
            const uint8_t* bgY = nullptr;
            const uint8_t* bgUV = nullptr;
            feeds::Feed* feed = nullptr;
            if (mode != 2) videoFeed_.reset();
            if (mode != 3) screenFeed_.reset();
            if (mode == 0) {
                if (imagePath_.empty()) {
                    note = "Kein Bild gewählt, zeichne weich";
                } else if (EnsureImage(f->width, f->height)) {
                    bgY = bgY_.data();
                    bgUV = bgUV_.data();
                    label = "Eigenes Bild";
                } else {
                    note = "Bild konnte nicht geladen werden, zeichne weich";
                }
            } else if (mode == 2) {
                if (videoPath_.empty()) {
                    note = "Kein Video gewählt, zeichne weich";
                } else {
                    const std::string key = videoPath_ + "|" + std::to_string(f->width) + "x" + std::to_string(f->height);
                    if (!videoFeed_ || key != videoKey_) {
                        videoKey_ = key;
                        videoFeed_ = std::make_unique<feeds::VideoFeed>(Widen(videoPath_));
                        videoFeed_->Start(f->width, f->height);
                    }
                    feed = videoFeed_.get();
                    label = "Video";
                }
            } else if (mode == 3) {
                const int monitor = static_cast<int>(params_[kMonitor] + 0.5f);
                const std::string key = std::to_string(monitor) + "|" + std::to_string(f->width) + "x" + std::to_string(f->height);
                if (!screenFeed_ || key != screenKey_) {
                    screenKey_ = key;
                    screenFeed_ = std::make_unique<feeds::ScreenFeed>(monitor);
                    screenFeed_->Start(f->width, f->height);
                }
                feed = screenFeed_.get();
                label = "Bildschirm";
            }
            bool composited = false;
            if (feed) {
                composited = feed->With([&](const uint8_t* y, const uint8_t* uv) { Composite(*f, y, uv); });
                if (!composited) {
                    const std::string err = feed->Error();
                    note = err.empty() ? std::string(mode == 2 ? "Video wird geladen ..." : "Bildschirm wird aufgenommen ...") : err + ", zeichne weich";
                }
            }
            if (!composited) {
                if (!bgY && (segmented || blurHalf_.size() != static_cast<size_t>(hw_) * hh_ * 3 || blurParam_ != params_[kBlur])) {
                    BuildBlur(*f);
                    blurParam_ = params_[kBlur];
                }
                Composite(*f, bgY, bgUV);
            }
            status_ = !note.empty() ? note : label + (usingGpu_ ? " (Grafikkarte)" : " (Prozessor)");
        } catch (const Ort::Exception& e) {
            status_ = std::string("Fehler: ") + e.what();
            if (host_.log) host_.log(host_.host_context, LC_LOG_ERROR, status_.c_str());
            return 1;
        }
        return 0;
    }

private:
    std::unique_ptr<Ort::Session> MakeSession(const wchar_t* name, bool useGpu) {
        Ort::SessionOptions so;
        so.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        so.SetInterOpNumThreads(1);
        if (useGpu) {
            so.DisableMemPattern();
            so.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
            Ort::ThrowOnError(OrtSessionOptionsAppendExecutionProvider_DML(so, 0));
        } else {
            so.SetIntraOpNumThreads(std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 2, 1, 4));
            so.AddConfigEntry("session.intra_op.allow_spinning", "0");
        }
        return std::make_unique<Ort::Session>(env_, (dir_ + L"\\models\\" + name).c_str(), so);
    }

    void CreateSession(int quality, bool gpu) {
        session_.reset();
        coarse_.reset();
        sessionQuality_ = quality;
        sessionGpu_ = gpu;
        usingGpu_ = false;
        alpha_.clear();
        coarse_ = MakeSession(L"selfie_segmentation.onnx", false);
        if (quality == 0) return;
        if (gpu) {
            try {
                session_ = MakeSession(L"modnet.onnx", true);
                usingGpu_ = true;
                return;
            } catch (const Ort::Exception& e) {
                if (host_.log)
                    host_.log(host_.host_context, LC_LOG_WARNING,
                              (std::string("Grafikkarte nicht nutzbar, verwende Prozessor: ") + e.what()).c_str());
            }
        }
        session_ = MakeSession(L"modnet.onnx", false);
    }

    std::vector<float> Infer(Ort::Session& session, const LcFrame& f, int inW, int inH, bool normalize, const char* inName,
                             const char* outName) {
        const size_t plane = static_cast<size_t>(inW) * inH;
        input_.resize(plane * 3);
        const float sx = static_cast<float>(f.width) / inW, sy = static_cast<float>(f.height) / inH;
        ParallelRows(0, inH, [&](int y) {
            for (int x = 0; x < inW; ++x) {
                float r = 0, g = 0, b = 0;
                for (int k = 0; k < 4; ++k) {
                    float cr, cg, cb;
                    FrameRgb(f, static_cast<int>((x + 0.25f + 0.5f * (k & 1)) * sx), static_cast<int>((y + 0.25f + 0.5f * (k >> 1)) * sy),
                             cr, cg, cb);
                    r += cr;
                    g += cg;
                    b += cb;
                }
                r *= 0.25f;
                g *= 0.25f;
                b *= 0.25f;
                if (normalize) {
                    r = r * 2 - 1;
                    g = g * 2 - 1;
                    b = b * 2 - 1;
                }
                const size_t i = static_cast<size_t>(y) * inW + x;
                input_[i] = r;
                input_[plane + i] = g;
                input_[2 * plane + i] = b;
            }
        });
        const std::array<int64_t, 4> shape{1, 3, inH, inW};
        Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        Ort::Value input = Ort::Value::CreateTensor<float>(mem, input_.data(), input_.size(), shape.data(), shape.size());
        auto out = session.Run(Ort::RunOptions{nullptr}, &inName, &input, 1, &outName, 1);
        const float* a = out[0].GetTensorData<float>();
        std::vector<float> result(a, a + plane);
        for (float& v : result) v = std::clamp(v, 0.0f, 1.0f);
        return result;
    }

    static void BoxBlur(std::vector<float>& img, int w, int h, int radius) {
        if (radius <= 0) return;
        std::vector<float> tmp(img.size());
        const float norm = 1.0f / (2 * radius + 1);
        ParallelRows(0, h, [&](int y) {
            const float* row = &img[static_cast<size_t>(y) * w];
            float* out = &tmp[static_cast<size_t>(y) * w];
            float acc = 0;
            for (int x = -radius; x <= radius; ++x) acc += row[std::clamp(x, 0, w - 1)];
            for (int x = 0; x < w; ++x) {
                out[x] = acc * norm;
                acc += row[std::min(x + radius + 1, w - 1)] - row[std::max(x - radius, 0)];
            }
        });
        ParallelRows(0, w, [&](int x) {
            float acc = 0;
            for (int y = -radius; y <= radius; ++y) acc += tmp[static_cast<size_t>(std::clamp(y, 0, h - 1)) * w + x];
            for (int y = 0; y < h; ++y) {
                img[static_cast<size_t>(y) * w + x] = acc * norm;
                acc += tmp[static_cast<size_t>(std::min(y + radius + 1, h - 1)) * w + x] - tmp[static_cast<size_t>(std::max(y - radius, 0)) * w + x];
            }
        });
    }

    void RemoveIslands(std::vector<float>& a, int w, int h) {
        labels_.assign(a.size(), 0);
        std::vector<int> sizes{0};
        std::vector<int> stack;
        int next = 1;
        for (int start = 0; start < w * h; ++start) {
            if (labels_[start] || a[start] < 0.5f) continue;
            int count = 0;
            stack.push_back(start);
            labels_[start] = next;
            while (!stack.empty()) {
                const int i = stack.back();
                stack.pop_back();
                ++count;
                const int x = i % w, y = i / w;
                const int nb[4] = {x > 0 ? i - 1 : -1, x < w - 1 ? i + 1 : -1, y > 0 ? i - w : -1, y < h - 1 ? i + w : -1};
                for (int j : nb)
                    if (j >= 0 && !labels_[j] && a[j] >= 0.5f) {
                        labels_[j] = next;
                        stack.push_back(j);
                    }
            }
            sizes.push_back(count);
            ++next;
        }
        if (sizes.size() <= 2) return;
        const int largest = *std::max_element(sizes.begin(), sizes.end());
        const int minKeep = std::max(largest / 12, w * h / 400);
        std::vector<float> keep(a.size(), 0.0f);
        bool removed = false;
        for (size_t i = 0; i < a.size(); ++i) {
            const int l = labels_[i];
            if (l && sizes[l] >= minKeep) keep[i] = 1.0f;
            if (l && sizes[l] < minKeep) removed = true;
        }
        if (!removed) return;
        const int r = std::max(2, w / 120);
        BoxBlur(keep, w, h, r);
        for (size_t i = 0; i < a.size(); ++i) a[i] *= Smooth(keep[i] * 3.0f);
    }

    void Segment(const LcFrame& f) {
        const std::vector<float> coarse = Infer(*coarse_, f, 256, 256, false, "pixel_values", "alphas");
        int inW = 256, inH = 256;
        std::vector<float> a;
        if (sessionQuality_ && session_) {
            const float scale = 384.0f / std::min(f.width, f.height);
            inW = std::max(32, static_cast<int>(std::lround(f.width * scale / 32.0f)) * 32);
            inH = std::max(32, static_cast<int>(std::lround(f.height * scale / 32.0f)) * 32);
            a = Infer(*session_, f, inW, inH, true, "input", "output");

            std::vector<float> c(a.size());
            ParallelRows(0, inH, [&](int y) {
                for (int x = 0; x < inW; ++x)
                    c[static_cast<size_t>(y) * inW + x] =
                        BilinearF(coarse.data(), 256, 256, (x + 0.5f) * 256.0f / inW - 0.5f, (y + 0.5f) * 256.0f / inH - 0.5f);
            });
            std::vector<float> core = c, region = c;
            const int r = std::max(2, inW / 64);
            BoxBlur(core, inW, inH, r);
            BoxBlur(region, inW, inH, r * 3);
            for (size_t i = 0; i < a.size(); ++i) {
                const float inside = Smooth((core[i] - 0.82f) / 0.15f);
                const float nearPerson = Smooth((region[i] - 0.03f) / 0.12f);
                a[i] = std::max(a[i], inside) * nearPerson;
            }
        } else {
            a = coarse;
        }
        RemoveIslands(a, inW, inH);

        const size_t plane = static_cast<size_t>(inW) * inH;
        if (alpha_.size() != plane || alphaW_ != inW || alphaH_ != inH) {
            alpha_ = std::move(a);
            alphaW_ = inW;
            alphaH_ = inH;
            return;
        }
        for (size_t i = 0; i < plane; ++i) {
            const float diff = std::fabs(a[i] - alpha_[i]);
            const float k = 0.35f + 0.5f * Smooth((diff - 0.25f) / 0.5f);
            alpha_[i] += (a[i] - alpha_[i]) * k;
        }
    }

    void EdgeRange(float& lo, float& hi) const {
        const float sharp = params_[kEdge] / 100.0f;
        const float width = 0.6f - 0.55f * sharp;
        lo = 0.5f - width * 0.5f;
        hi = 0.5f + width * 0.5f;
    }

    void BuildAlphaMap(const LcFrame& f) {
        hw_ = f.width / 2;
        hh_ = f.height / 2;
        alphaMap_.resize(static_cast<size_t>(hw_) * hh_);
        float lo, hi;
        EdgeRange(lo, hi);
        const float inv = 1.0f / std::max(0.01f, hi - lo);
        tapX_.resize(hw_);
        tapF_.resize(hw_);
        for (int x = 0; x < hw_; ++x) {
            const float sx = std::clamp((x + 0.5f) * alphaW_ / hw_ - 0.5f, 0.0f, static_cast<float>(alphaW_ - 1));
            tapX_[x] = static_cast<int>(sx);
            tapF_[x] = sx - tapX_[x];
        }
        ParallelRows(0, hh_, [&](int y) {
            const float sy = std::clamp((y + 0.5f) * alphaH_ / hh_ - 0.5f, 0.0f, static_cast<float>(alphaH_ - 1));
            const int y0 = static_cast<int>(sy), y1 = std::min(y0 + 1, alphaH_ - 1);
            const float fy = sy - y0;
            const float* r0 = &alpha_[static_cast<size_t>(y0) * alphaW_];
            const float* r1 = &alpha_[static_cast<size_t>(y1) * alphaW_];
            uint8_t* out = &alphaMap_[static_cast<size_t>(y) * hw_];
            for (int x = 0; x < hw_; ++x) {
                const int a = tapX_[x], b = std::min(a + 1, alphaW_ - 1);
                const float top = r0[a] + (r0[b] - r0[a]) * tapF_[x];
                const float bot = r1[a] + (r1[b] - r1[a]) * tapF_[x];
                const float v = top + (bot - top) * fy;
                out[x] = static_cast<uint8_t>(Smooth((v - lo) * inv) * 255.0f + 0.5f);
            }
        });
    }

    bool EnsureImage(int w, int h) {
        const std::string key = imagePath_ + "|" + std::to_string(w) + "x" + std::to_string(h);
        if (key == imageKey_) return imageOk_;
        imageKey_ = key;
        HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        imageOk_ = LoadImageNv12(Widen(imagePath_), w, h, bgY_, bgUV_);
        if (SUCCEEDED(co)) CoUninitialize();
        return imageOk_;
    }

    void BuildBlur(const LcFrame& f) {
        const float blur = params_[kBlur] / 100.0f;
        const int factor = 4 + static_cast<int>(blur * 12.0f);
        smallW_ = std::max(4, f.width / factor);
        smallH_ = std::max(4, f.height / factor);
        const size_t n = static_cast<size_t>(smallW_) * smallH_;
        small_.assign(n * 4, 0.0f);
        ParallelRows(0, smallH_, [&](int sy) {
            for (int sx = 0; sx < smallW_; ++sx) {
                float acc[4] = {};
                const int x0 = sx * factor, y0 = sy * factor;
                for (int dy = 0; dy < factor; dy += 2)
                    for (int dx = 0; dx < factor; dx += 2) {
                        const int x = std::min(x0 + dx, f.width - 2), y = std::min(y0 + dy, f.height - 2);
                        const float w = (255 - alphaMap_[static_cast<size_t>(y / 2) * hw_ + x / 2]) * (1.0f / 255.0f);
                        const uint8_t* uv = f.uv + static_cast<size_t>(y / 2) * f.uv_stride + (x / 2) * 2;
                        acc[0] += f.y[static_cast<size_t>(y) * f.y_stride + x] * w;
                        acc[1] += uv[0] * w;
                        acc[2] += uv[1] * w;
                        acc[3] += w;
                    }
                float* o = &small_[(static_cast<size_t>(sy) * smallW_ + sx) * 4];
                for (int k = 0; k < 4; ++k) o[k] = acc[k];
            }
        });
        const int radius = 1 + static_cast<int>(blur * 3.0f);
        std::vector<float> tmp(small_.size());
        for (int pass = 0; pass < 2; ++pass) {
            ParallelRows(0, smallH_, [&](int y) {
                for (int x = 0; x < smallW_; ++x) {
                    float acc[4] = {};
                    for (int d = -radius; d <= radius; ++d) {
                        const int xx = std::clamp(x + d, 0, smallW_ - 1);
                        for (int k = 0; k < 4; ++k) acc[k] += small_[(static_cast<size_t>(y) * smallW_ + xx) * 4 + k];
                    }
                    for (int k = 0; k < 4; ++k) tmp[(static_cast<size_t>(y) * smallW_ + x) * 4 + k] = acc[k];
                }
            });
            ParallelRows(0, smallH_, [&](int y) {
                for (int x = 0; x < smallW_; ++x) {
                    float acc[4] = {};
                    for (int d = -radius; d <= radius; ++d) {
                        const int yy = std::clamp(y + d, 0, smallH_ - 1);
                        for (int k = 0; k < 4; ++k) acc[k] += tmp[(static_cast<size_t>(yy) * smallW_ + x) * 4 + k];
                    }
                    for (int k = 0; k < 4; ++k) small_[(static_cast<size_t>(y) * smallW_ + x) * 4 + k] = acc[k];
                }
            });
        }
        blurred_.resize(n * 3);
        for (size_t i = 0; i < n; ++i) {
            const float w = small_[i * 4 + 3];
            if (w > 1e-3f) {
                for (int k = 0; k < 3; ++k) blurred_[i * 3 + k] = small_[i * 4 + k] / w;
            } else {
                blurred_[i * 3] = blurred_[i * 3 + 1] = blurred_[i * 3 + 2] = 128;
            }
        }
        for (int iter = 0; iter < 6; ++iter)
            for (int y = 0; y < smallH_; ++y)
                for (int x = 0; x < smallW_; ++x) {
                    const size_t i = static_cast<size_t>(y) * smallW_ + x;
                    if (small_[i * 4 + 3] > 1e-3f) continue;
                    float acc[3] = {};
                    int cnt = 0;
                    for (int d = 0; d < 4; ++d) {
                        const int xx = x + (d == 0) - (d == 1), yy = y + (d == 2) - (d == 3);
                        if (xx < 0 || yy < 0 || xx >= smallW_ || yy >= smallH_) continue;
                        const size_t j = static_cast<size_t>(yy) * smallW_ + xx;
                        if (small_[j * 4 + 3] <= 1e-3f) continue;
                        for (int k = 0; k < 3; ++k) acc[k] += blurred_[j * 3 + k];
                        ++cnt;
                    }
                    if (cnt) {
                        for (int k = 0; k < 3; ++k) blurred_[i * 3 + k] = acc[k] / cnt;
                        small_[i * 4 + 3] = 1e-2f;
                    }
                }
        blurHalf_.resize(static_cast<size_t>(hw_) * hh_ * 3);
        ParallelRows(0, hh_, [&](int y) {
            const float sy = std::clamp((y + 0.5f) * smallH_ / hh_ - 0.5f, 0.0f, static_cast<float>(smallH_ - 1));
            const int y0 = static_cast<int>(sy), y1 = std::min(y0 + 1, smallH_ - 1);
            const float fy = sy - y0;
            uint8_t* out = &blurHalf_[static_cast<size_t>(y) * hw_ * 3];
            for (int x = 0; x < hw_; ++x) {
                const float sx = std::clamp((x + 0.5f) * smallW_ / hw_ - 0.5f, 0.0f, static_cast<float>(smallW_ - 1));
                const int x0 = static_cast<int>(sx), x1 = std::min(x0 + 1, smallW_ - 1);
                const float fx = sx - x0;
                for (int k = 0; k < 3; ++k) {
                    auto v = [&](int xx, int yy) { return blurred_[(static_cast<size_t>(yy) * smallW_ + xx) * 3 + k]; };
                    const float a = v(x0, y0) + (v(x1, y0) - v(x0, y0)) * fx;
                    const float b = v(x0, y1) + (v(x1, y1) - v(x0, y1)) * fx;
                    out[x * 3 + k] = C8(a + (b - a) * fy);
                }
            }
        });
    }

    void Composite(LcFrame& f, const uint8_t* bgY, const uint8_t* bgUV) {
        const float s = std::clamp(params_[kPersonSize] / 100.0f, 0.1f, 1.0f);
        const bool scaled = s < 0.995f;
        const int W = hw_ * 2, H = hh_ * 2;
        float ox = 0, oy = 0;
        if (scaled) {
            origY_.resize(static_cast<size_t>(W) * H);
            origUV_.resize(static_cast<size_t>(W) * hh_);
            for (int y = 0; y < H; ++y) std::memcpy(&origY_[static_cast<size_t>(y) * W], f.y + static_cast<size_t>(y) * f.y_stride, W);
            for (int y = 0; y < hh_; ++y) std::memcpy(&origUV_[static_cast<size_t>(y) * W], f.uv + static_cast<size_t>(y) * f.uv_stride, W);
            const float pw = W * s, ph = H * s, margin = W * 0.02f;
            const int pos = static_cast<int>(params_[kPosition] + 0.5f);
            ox = pos == 1 ? margin : (pos == 2 ? (W - pw) * 0.5f : W - pw - margin);
            oy = H - ph;
        }
        const float inv = 1.0f / s;
        ParallelRows(0, H, [&](int y) {
            uint8_t* row = f.y + static_cast<size_t>(y) * f.y_stride;
            const uint8_t* brow = bgY ? bgY + static_cast<size_t>(y) * f.width : &blurHalf_[static_cast<size_t>(y >> 1) * hw_ * 3];
            if (!scaled) {
                const uint8_t* arow = &alphaMap_[static_cast<size_t>(y >> 1) * hw_];
                for (int x = 0; x < W; ++x) {
                    const int a = arow[x >> 1];
                    if (a == 255) continue;
                    const int bg = bgY ? brow[x] : brow[(x >> 1) * 3];
                    row[x] = static_cast<uint8_t>(bg + ((row[x] - bg) * a + 127) / 255);
                }
                return;
            }
            const float sy = (y + 0.5f - oy) * inv - 0.5f;
            for (int x = 0; x < W; ++x) {
                const int bg = bgY ? brow[x] : brow[(x >> 1) * 3];
                const float sx = (x + 0.5f - ox) * inv - 0.5f;
                if (sx < 0 || sy < 0 || sx > W - 1 || sy > H - 1) {
                    row[x] = static_cast<uint8_t>(bg);
                    continue;
                }
                const int ix = static_cast<int>(sx), iy = static_cast<int>(sy);
                const int a = alphaMap_[static_cast<size_t>(iy >> 1) * hw_ + (ix >> 1)];
                if (a == 0) {
                    row[x] = static_cast<uint8_t>(bg);
                    continue;
                }
                const int ix1 = std::min(ix + 1, W - 1), iy1 = std::min(iy + 1, H - 1);
                const float fx = sx - ix, fy = sy - iy;
                const uint8_t* r0 = &origY_[static_cast<size_t>(iy) * W];
                const uint8_t* r1 = &origY_[static_cast<size_t>(iy1) * W];
                const float top = r0[ix] + (r0[ix1] - r0[ix]) * fx;
                const float bot = r1[ix] + (r1[ix1] - r1[ix]) * fx;
                const int person = static_cast<int>(top + (bot - top) * fy + 0.5f);
                row[x] = static_cast<uint8_t>(bg + ((person - bg) * a + 127) / 255);
            }
        });
        ParallelRows(0, hh_, [&](int y) {
            uint8_t* row = f.uv + static_cast<size_t>(y) * f.uv_stride;
            for (int x = 0; x < hw_; ++x) {
                int a;
                const uint8_t* person;
                if (!scaled) {
                    a = alphaMap_[static_cast<size_t>(y) * hw_ + x];
                    if (a == 255) continue;
                    person = row + x * 2;
                } else {
                    const float sx = (x * 2 + 1 - ox) * inv, sy = (y * 2 + 1 - oy) * inv;
                    if (sx < 0 || sy < 0 || sx > W - 1 || sy > H - 1) {
                        a = 0;
                        person = row + x * 2;
                    } else {
                        const int cx = std::min(static_cast<int>(sx) >> 1, hw_ - 1), cy = std::min(static_cast<int>(sy) >> 1, hh_ - 1);
                        a = alphaMap_[static_cast<size_t>(cy) * hw_ + cx];
                        person = &origUV_[static_cast<size_t>(cy) * W + cx * 2];
                    }
                }
                const int u = person[0], v = person[1];
                for (int k = 0; k < 2; ++k) {
                    const int bg = bgUV ? bgUV[static_cast<size_t>(y) * f.width + x * 2 + k] : blurHalf_[(static_cast<size_t>(y) * hw_ + x) * 3 + 1 + k];
                    const int p = k == 0 ? u : v;
                    row[x * 2 + k] = static_cast<uint8_t>(bg + ((p - bg) * a + 127) / 255);
                }
            }
        });
    }

    void ShowMask(LcFrame& f) {
        ParallelRows(0, hh_ * 2, [&](int y) {
            uint8_t* row = f.y + static_cast<size_t>(y) * f.y_stride;
            const uint8_t* arow = &alphaMap_[static_cast<size_t>(y >> 1) * hw_];
            for (int x = 0; x < hw_ * 2; ++x) row[x] = static_cast<uint8_t>(16 + arow[x >> 1] * 219 / 255);
        });
        for (int y = 0; y < f.height / 2; ++y) std::memset(f.uv + static_cast<size_t>(y) * f.uv_stride, 128, f.width);
    }

    LcHost host_;
    Ort::Env env_;
    std::wstring dir_;
    std::unique_ptr<Ort::Session> session_, coarse_;
    std::vector<int> labels_;
    int sessionQuality_ = -1;
    bool sessionGpu_ = false;
    bool usingGpu_ = false;
    std::vector<float> input_;
    std::vector<float> alpha_;
    int alphaW_ = 0, alphaH_ = 0;
    std::string imagePath_, imageKey_, videoPath_, videoKey_, screenKey_;
    std::unique_ptr<feeds::VideoFeed> videoFeed_;
    std::unique_ptr<feeds::ScreenFeed> screenFeed_;
    std::vector<uint8_t> origY_, origUV_;
    bool imageOk_ = false;
    std::vector<uint8_t> bgY_, bgUV_;
    std::vector<float> small_, blurred_;
    std::vector<uint8_t> alphaMap_, blurHalf_;
    std::vector<int> tapX_;
    std::vector<float> tapF_;
    int hw_ = 0, hh_ = 0;
    int64_t lastTimestamp_ = 0;
    unsigned frameIndex_ = 0;
    float blurParam_ = -1;
    int smallW_ = 0, smallH_ = 0;
    float params_[kParamCount]{};
    std::string status_;
};

void* Create(const LcHost* host) {
    try {
        return new Background(host);
    } catch (const std::exception& e) {
        if (host->log) host->log(host->host_context, LC_LOG_ERROR, (std::string("Start fehlgeschlagen: ") + e.what()).c_str());
        return nullptr;
    }
}

void Destroy(void* instance) { delete static_cast<Background*>(instance); }
void SetParam(void* instance, const char* id, float value) { static_cast<Background*>(instance)->SetParam(id, value); }
void SetText(void* instance, const char* id, const char* value) { static_cast<Background*>(instance)->SetText(id, value); }
int32_t Process(void* instance, LcFrame* frame) { return static_cast<Background*>(instance)->Process(frame); }
const char* Status(void* instance) { return static_cast<Background*>(instance)->Status(); }

const LcPluginApi kApi = {LC_API_VERSION, kParams, kParamCount, &Create, &Destroy, &SetParam, &Process, &Status, &SetText};

}

extern "C" LC_EXPORT const LcPluginApi* lenscord_plugin_get_api(void) { return &kApi; }
