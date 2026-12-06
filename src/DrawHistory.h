#pragma once
#include "RuntimeSafety.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <list>
#include <utility>
#include <vector>

namespace zoomit {
// Coordinates are canvas pixels, with exclusive right/bottom. The caller removes
// the temporary pointer before reading pixels and reports each area before painting.
class DrawHistory {
public:
    enum class Result { Failed, Unchanged, Changed, CanvasLost };
    static constexpr size_t Budget = 64ull * 1024 * 1024;

private:
    static constexpr int Side = 128;
    struct Patch {
        static constexpr WORD Depth = 32;
        RECT box{};
        std::vector<DWORD> pixels;
    };
    // The fourth byte of a GDI canvas is undefined. Retain the three visible
    // channels in native BGR format, including the row alignment required by GDI.
    struct SavedPatch {
        static constexpr WORD Depth = 24;
        RECT box{};
        std::vector<BYTE> pixels;
    };
    struct Step {
        std::vector<SavedPatch> patches;
        size_t bytes{};
    };
    struct Dib {
        HDC dc{};
        HBITMAP image{};
        HGDIOBJ original{};
        DWORD* pixels{};
        int width{}, height{};
        Dib() = default;
        Dib(const Dib&) = delete;
        Dib& operator=(const Dib&) = delete;
        ~Dib() {
            Reset();
        }
        void Reset() noexcept {
            if (original)
                SelectObject(dc, original);
            if (dc)
                DeleteDC(dc);
            if (image)
                DeleteObject(image);
            dc = nullptr;
            image = nullptr;
            original = nullptr;
            pixels = nullptr;
            width = height = 0;
        }
        bool Ensure(HDC source, int w, int h) noexcept {
            if (dc && width == w && height == h)
                return true;
            Reset();
            if (!runtime::Permit(runtime::Api::Graphics))
                return false;
            BITMAPINFO info{};
            info.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
            void* data{};
            dc = CreateCompatibleDC(source);
            if (dc)
                image = CreateDIBSection(source, &info, DIB_RGB_COLORS, &data, nullptr, 0);
            if (image)
                original = SelectObject(dc, image);
            if (!original || original == HGDI_ERROR || !data) {
                if (original == HGDI_ERROR)
                    original = nullptr;
                Reset();
                return false;
            }
            pixels = static_cast<DWORD*>(data);
            width = w;
            height = h;
            return true;
        }
        bool Read(HDC source, RECT area) noexcept {
            return runtime::Permit(runtime::Api::Capture) &&
                   BitBlt(dc, 0, 0, area.right - area.left, area.bottom - area.top, source, area.left,
                          area.top, SRCCOPY) &&
                   GdiFlush();
        }
    };
    std::list<Step> history_; // oldest first
    size_t bytes_{}, referenceCount_{}, referenceLimit_{};
    // The highlighter sampled the oldest of up to 32 full snapshots. Empty
    // actions advance that visual reference without acquiring an actual Undo.
    std::array<bool, 32> referenceSteps_{};
    int width_{}, height_{}, columns_{};
    HDC canvas_{};
    std::vector<BYTE> touched_;
    std::vector<Patch> before_;
    Dib scratch_, fullBefore_;

    static DWORD PixelDifference(DWORD a, DWORD b) noexcept {
        return (a ^ b) & 0x00ffffff;
    }
    template <class P> static bool Write(HDC dest, POINT origin, const P& p, RECT clip) noexcept {
        const RECT area{(std::max)(p.box.left, clip.left), (std::max)(p.box.top, clip.top),
                        (std::min)(p.box.right, clip.right), (std::min)(p.box.bottom, clip.bottom)};
        if (area.left >= area.right || area.top >= area.bottom)
            return true;
        const int w = p.box.right - p.box.left, h = p.box.bottom - p.box.top;
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, P::Depth, BI_RGB};
        const int dx = area.left - origin.x, dy = area.top - origin.y;
        // StretchDIBits measures its source Y from the lower edge even for
        // a top-down DIB when copying a subrectangle.
        const int sx = area.left - p.box.left, sy = p.box.bottom - area.bottom;
        const int sw = area.right - area.left, sh = area.bottom - area.top;
        const int lines = StretchDIBits(dest, dx, dy, sw, sh, sx, sy, sw, sh, p.pixels.data(), &info,
                                        DIB_RGB_COLORS, SRCCOPY);
        return lines != 0 && lines != GDI_ERROR;
    }
    static Patch CopyPatch(RECT box, const DWORD* data, int stride) {
        Patch patch{box, {}};
        const int width = box.right - box.left, height = box.bottom - box.top;
        patch.pixels.resize(static_cast<size_t>(width) * height);
        for (int y = 0; y < height; ++y)
            std::memcpy(&patch.pixels[static_cast<size_t>(y) * width], data + static_cast<size_t>(y) * stride,
                        width * sizeof(DWORD));
        return patch;
    }
    void End() noexcept {
        canvas_ = nullptr;
        std::fill(touched_.begin(), touched_.end(), BYTE{0});
        std::vector<Patch>().swap(before_);
        fullBefore_.Reset();
    }
    // Keep a tight rectangle per changed tile. Padding/unused DIB alpha cannot
    // turn an invisible click into an undo step.
    static void Difference(Step& step, RECT box, const DWORD* before, int oldStride, const DWORD* after,
                           int newStride) {
        const int width = box.right - box.left, height = box.bottom - box.top;
        int left = width, top = height, right = 0, bottom = 0;
        for (int y = 0; y < height; ++y) {
            const auto* old = before + static_cast<size_t>(y) * oldStride;
            const auto* now = after + static_cast<size_t>(y) * newStride;
            if (std::memcmp(old, now, width * sizeof(DWORD)) == 0)
                continue;
            int first = 0, last = width;
            while (first < width && !PixelDifference(old[first], now[first]))
                ++first;
            if (first == width)
                continue;
            while (last > first + 1 && !PixelDifference(old[last - 1], now[last - 1]))
                --last;
            left = (std::min)(left, first);
            right = (std::max)(right, last);
            top = (std::min)(top, y);
            bottom = y + 1;
        }
        if (!right)
            return;
        RECT changed{box.left + left, box.top + top, box.left + right, box.top + bottom};
        const int stride = ((right - left) * 3 + 3) & ~3;
        const size_t payload = static_cast<size_t>(stride) * (bottom - top);
        const size_t cost = payload + 2 * sizeof(void*); // payload and allocation bookkeeping
        SavedPatch patch{changed, {}};
        patch.pixels.resize(payload);
        for (int y = top; y < bottom; ++y) {
            const DWORD* source = before + static_cast<size_t>(y) * oldStride + left;
            BYTE* target = patch.pixels.data() + static_cast<size_t>(y - top) * stride;
            for (int x = left; x < right; ++x) {
                const DWORD pixel = *source++;
                *target++ = static_cast<BYTE>(pixel);
                *target++ = static_cast<BYTE>(pixel >> 8);
                *target++ = static_cast<BYTE>(pixel >> 16);
            }
        }
        step.patches.push_back(std::move(patch));
        step.bytes += cost;
    }
    RECT Tile(int x, int y) const noexcept {
        return {x * Side, y * Side, (std::min)(width_, (x + 1) * Side), (std::min)(height_, (y + 1) * Side)};
    }
    RECT Bounds() const noexcept {
        return {0, 0, width_, height_};
    }
    void RememberReference(bool changed) noexcept {
        if (referenceCount_ == referenceLimit_) {
            for (size_t i = 1; i < referenceCount_; ++i)
                referenceSteps_[i - 1] = referenceSteps_[i];
            --referenceCount_;
        }
        referenceSteps_[referenceCount_++] = changed;
    }

public:
    bool Active() const noexcept {
        return canvas_ != nullptr;
    }
    size_t Count() const noexcept {
        return history_.size();
    }
    size_t Bytes() const noexcept {
        return bytes_;
    }
    void Clear() noexcept {
        End();
        history_.clear();
        bytes_ = referenceCount_ = referenceLimit_ = 0;
        width_ = height_ = columns_ = 0;
        scratch_.Reset();
        std::vector<BYTE>().swap(touched_);
    }
    bool Begin(HDC canvas, int width, int height) noexcept {
        if (Active() || !canvas || width <= 0 || height <= 0 || width > 32768 || height > 32768)
            return false;
        if (static_cast<uint64_t>(width) * height * sizeof(DWORD) > 512ull * 1024 * 1024)
            return false; // same bound as GraphicsSession
        if (width_ && (width != width_ || height != height_))
            return false; // a new canvas requires Clear
        const int cols = (width + Side - 1) / Side, rows = (height + Side - 1) / Side;
        try {
            touched_.resize(static_cast<size_t>(cols) * rows);
        } catch (...) {
            return false;
        }
        width_ = width;
        height_ = height;
        columns_ = cols;
        canvas_ = canvas;
        referenceLimit_ =
            std::clamp<size_t>(Budget / (size_t(width) * height * 4), 1, referenceSteps_.size());
        return true;
    }
    bool Touch(RECT dirty) noexcept {
        if (!Active())
            return false;
        RECT area{}, bounds = Bounds();
        if (!IntersectRect(&area, &dirty, &bounds) || fullBefore_.dc)
            return true;
        if (before_.empty() && EqualRect(&area, &bounds)) {
            if (!fullBefore_.Ensure(canvas_, width_, height_))
                return false;
            if (fullBefore_.Read(canvas_, area))
                return true;
            fullBefore_.Reset();
            return false;
        }
        try {
            for (int y = area.top / Side; y <= (area.bottom - 1) / Side; ++y) {
                for (int x = area.left / Side; x <= (area.right - 1) / Side; ++x) {
                    const size_t index = static_cast<size_t>(y) * columns_ + x;
                    if (touched_[index])
                        continue;
                    const RECT box = Tile(x, y);
                    if (!scratch_.Ensure(canvas_, Side, Side) || !scratch_.Read(canvas_, box))
                        return false;
                    before_.push_back(CopyPatch(box, scratch_.pixels, Side));
                    touched_[index] = 1;
                }
            }
            return true;
        } catch (...) {
            return false;
        }
    }
    Result Finish() noexcept {
        if (!Active())
            return Result::Failed;
        try {
            Step step;
            step.bytes = sizeof(Step) + 4 * sizeof(void*); // list node incl. allocator bookkeeping
            if (fullBefore_.dc) {
                Dib after;
                if (!after.Ensure(canvas_, width_, (std::min)(height_, Side)))
                    return Result::Failed;
                for (int y = 0; y < height_; y += Side) {
                    const RECT band{0, y, width_, (std::min)(height_, y + Side)};
                    if (!after.Read(canvas_, band))
                        return Result::Failed;
                    for (int x = 0; x < width_; x += Side) {
                        const auto offset = static_cast<size_t>(y) * width_ + x;
                        Difference(step, Tile(x / Side, y / Side), fullBefore_.pixels + offset, width_,
                                   after.pixels + x, width_);
                    }
                }
            } else {
                for (const Patch& p : before_) {
                    if (!scratch_.Read(canvas_, p.box))
                        return Result::Failed;
                    Difference(step, p.box, p.pixels.data(), p.box.right - p.box.left, scratch_.pixels, Side);
                }
            }
            if (step.patches.empty()) {
                RememberReference(false);
                End();
                return Result::Unchanged;
            }
            step.bytes += step.patches.capacity() * sizeof(SavedPatch);
            history_.push_back(std::move(step)); // last allocation before evicting any history
            bytes_ += history_.back().bytes;
            // The desktop may exceed 64 MiB. As in earlier releases, retain
            // one complete action if it alone needs more than the normal limit.
            while (bytes_ > Budget && history_.size() > 1) {
                bytes_ -= history_.front().bytes;
                history_.pop_front();
            }
            RememberReference(true);
            End();
            return Result::Changed;
        } catch (...) {
            return Result::Failed;
        }
    }
    Result Cancel() noexcept {
        if (!Active())
            return Result::Unchanged;
        const bool touched = fullBefore_.dc || !before_.empty();
        if (fullBefore_.dc) {
            if (!BitBlt(canvas_, 0, 0, width_, height_, fullBefore_.dc, 0, 0, SRCCOPY))
                return Result::Failed;
        } else
            for (const Patch& p : before_)
                if (!Write(canvas_, {}, p, p.box))
                    return Result::Failed;
        if (touched && !GdiFlush())
            return Result::Failed;
        End();
        return touched ? Result::Changed : Result::Unchanged;
    }
    Result Undo(HDC cleanCanvas) noexcept {
        if (Active() || !cleanCanvas)
            return Result::Failed;
        if (history_.empty())
            return Result::Unchanged;
        const auto& step = history_.back();
        // Prepare the opposite direction before changing a single pixel. If a
        // device or drawing call fails mid-Undo, restore the original canvas and
        // leave its history entry available for a retry.
        std::vector<Patch> rollback;
        try {
            rollback.reserve(step.patches.size());
            if (!scratch_.Ensure(cleanCanvas, Side, Side))
                return Result::Failed;
            for (const SavedPatch& p : step.patches) {
                if (!scratch_.Read(cleanCanvas, p.box))
                    return Result::Failed;
                rollback.push_back(CopyPatch(p.box, scratch_.pixels, Side));
            }
        } catch (...) {
            return Result::Failed;
        }
        size_t affected = 0;
        bool failed = false;
        for (const SavedPatch& p : step.patches) {
            if (!runtime::Permit(runtime::Api::Graphics)) {
                failed = true;
                break;
            }
            ++affected; // a failing native write can have changed part of its destination
            if (!Write(cleanCanvas, {}, p, p.box)) {
                failed = true;
                break;
            }
        }
        if (failed || !runtime::Permit(runtime::Api::Flush) || !GdiFlush()) {
            if (!affected)
                return Result::Failed;
            bool restored = true;
            for (size_t i = 0; i < affected; ++i) {
                if (!runtime::Permit(runtime::Api::Graphics) ||
                    !Write(cleanCanvas, {}, rollback[i], rollback[i].box))
                    restored = false;
            }
            return GdiFlush() && restored ? Result::Failed : Result::CanvasLost;
        }
        bytes_ -= step.bytes;
        history_.pop_back();
        while (referenceCount_ && !referenceSteps_[--referenceCount_]) {
        }
        return Result::Changed;
    }
    bool CopyHighlightReference(HDC dest, RECT area, HDC current, HDC savedBackground) const noexcept {
        if (!dest || !current)
            return false;
        const HDC initial = Active() || referenceCount_ ? current : savedBackground;
        if (!initial || !BitBlt(dest, 0, 0, area.right - area.left, area.bottom - area.top, initial,
                                area.left, area.top, SRCCOPY))
            return false;
        const POINT origin{area.left, area.top};
        if (fullBefore_.dc) {
            if (!BitBlt(dest, 0, 0, area.right - area.left, area.bottom - area.top, fullBefore_.dc, area.left,
                        area.top, SRCCOPY))
                return false;
        } else
            for (const auto& p : before_)
                if (!Write(dest, origin, p, area))
                    return false;
        // The ongoing gesture already occupies the newest logical slot.
        const size_t first = Active() && referenceCount_ == referenceLimit_ ? 1 : 0;
        size_t previous = 0;
        for (size_t i = first; i < referenceCount_; ++i)
            if (referenceSteps_[i])
                ++previous;
        for (auto entry = history_.rbegin(); previous && entry != history_.rend(); ++entry, --previous)
            for (const SavedPatch& p : entry->patches)
                if (!Write(dest, origin, p, area))
                    return false;
        return true;
    }
};
}
