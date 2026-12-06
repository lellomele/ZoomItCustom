#pragma once
#include "RuntimeSafety.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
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
    // The highlighter uses the oldest of a small window of logical gestures.
    // A bit denotes a visible gesture; a zero represents a click or an identical
    // fill. The most recent gesture is in the least significant bit.
    struct HighlightWindow {
        std::uint32_t changed{};
        unsigned count{};

        void Append(bool visible, unsigned limit) noexcept {
            changed = (changed << 1) | static_cast<unsigned>(visible);
            count = (std::min)(count + 1, limit);
        }

        void UndoGesture() noexcept {
            while (count) {
                const bool visible = (changed & 1u) != 0;
                changed >>= 1;
                --count;
                if (visible)
                    break;
            }
        }
    };
    struct Step {
        std::vector<SavedPatch> patches;
        size_t bytes{};
        HighlightWindow redoReference{};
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
    // Each gesture is in exactly one list. The next Undo / Redo is at the back.
    std::list<Step> history_, redo_;
    size_t bytes_{}; // shared by both lists
    HighlightWindow reference_{};
    unsigned referenceLimit_{};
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
        const int w = p.box.right - p.box.left;
        const int sw = area.right - area.left, sh = area.bottom - area.top;
        // Present only the requested scan lines as a top-down DIB. This keeps
        // the native stride intact and avoids a vertical source crop, which
        // StretchDIBits handles differently on its optimized GDI paths.
        const int stride = ((w * P::Depth + 31) / 32) * 4;
        const auto* rows = reinterpret_cast<const BYTE*>(p.pixels.data()) +
                           static_cast<size_t>(area.top - p.box.top) * stride;
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -sh, 1, P::Depth, BI_RGB};
        const int dx = area.left - origin.x, dy = area.top - origin.y;
        const int sx = area.left - p.box.left;
        const int lines = StretchDIBits(dest, dx, dy, sw, sh, sx, 0, sw, sh, rows, &info,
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
    static SavedPatch SaveRgb(RECT box, const DWORD* data, int sourceStride) {
        const int width = box.right - box.left, height = box.bottom - box.top;
        const int stride = (width * 3 + 3) & ~3;
        SavedPatch patch{box, {}};
        patch.pixels.resize(static_cast<size_t>(stride) * height);
        for (int y = 0; y < height; ++y) {
            const DWORD* source = data + static_cast<size_t>(y) * sourceStride;
            BYTE* target = patch.pixels.data() + static_cast<size_t>(y) * stride;
            for (int x = 0; x < width; ++x) {
                const DWORD pixel = *source++;
                *target++ = static_cast<BYTE>(pixel);
                *target++ = static_cast<BYTE>(pixel >> 8);
                *target++ = static_cast<BYTE>(pixel >> 16);
            }
        }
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
        step.patches.push_back(SaveRgb(changed, before + static_cast<size_t>(top) * oldStride + left, oldStride));
        step.bytes += step.patches.back().pixels.capacity() + 2 * sizeof(void*);
    }
    RECT Tile(int x, int y) const noexcept {
        return {x * Side, y * Side, (std::min)(width_, (x + 1) * Side), (std::min)(height_, (y + 1) * Side)};
    }
    RECT Bounds() const noexcept {
        return {0, 0, width_, height_};
    }
public:
    bool Active() const noexcept {
        return canvas_ != nullptr;
    }
    size_t Count() const noexcept {
        return history_.size();
    }
    size_t RedoCount() const noexcept {
        return redo_.size();
    }
    size_t Bytes() const noexcept {
        return bytes_;
    }
    void Clear() noexcept {
        End();
        history_.clear();
        redo_.clear();
        bytes_ = referenceLimit_ = 0;
        reference_ = {};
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
        referenceLimit_ = static_cast<unsigned>(std::clamp<size_t>(Budget / (size_t(width) * height * 4), 1, 32));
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
                reference_.Append(false, referenceLimit_);
                End();
                return Result::Unchanged;
            }
            step.bytes += step.patches.capacity() * sizeof(SavedPatch);
            history_.push_back(std::move(step)); // last allocation before evicting any history
            bytes_ += history_.back().bytes;
            for (const Step& abandoned : redo_)
                bytes_ -= abandoned.bytes;
            redo_.clear();
            // The desktop may exceed 64 MiB. As in earlier releases, retain
            // one complete action if it alone needs more than the normal limit.
            while (bytes_ > Budget && history_.size() > 1) {
                bytes_ -= history_.front().bytes;
                history_.pop_front();
            }
            reference_.Append(true, referenceLimit_);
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
private:
    enum class Direction { Undo, Redo };

    Result Transfer(HDC cleanCanvas, Direction direction) noexcept {
        if (Active() || !cleanCanvas)
            return Result::Failed;
        auto& source = direction == Direction::Undo ? history_ : redo_;
        if (source.empty())
            return Result::Unchanged;
        auto entry = std::prev(source.end());
        auto& step = *entry;
        // These pixels serve both as the rollback on failure and as the other
        // direction on success. Complete every allocation before the first write.
        std::vector<SavedPatch> inverse;
        try {
            inverse.reserve(step.patches.size());
            if (!scratch_.Ensure(cleanCanvas, Side, Side))
                return Result::Failed;
            for (const SavedPatch& p : step.patches) {
                if (!scratch_.Read(cleanCanvas, p.box))
                    return Result::Failed;
                inverse.push_back(SaveRgb(p.box, scratch_.pixels, Side));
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
                    !Write(cleanCanvas, {}, inverse[i], inverse[i].box))
                    restored = false;
            }
            return GdiFlush() && restored ? Result::Failed : Result::CanvasLost;
        }
        // Patches in both directions have identical dimensions, format and
        // allocation size. Keep the node and its patch table; only swap pixels.
        for (size_t i = 0; i < step.patches.size(); ++i)
            step.patches[i].pixels.swap(inverse[i].pixels);
        if (direction == Direction::Undo) {
            step.redoReference = reference_;
            reference_.UndoGesture();
            redo_.splice(redo_.end(), history_, entry);
        } else {
            reference_ = step.redoReference;
            history_.splice(history_.end(), redo_, entry);
        }
        return Result::Changed;
    }

public:
    Result Undo(HDC cleanCanvas) noexcept {
        return Transfer(cleanCanvas, Direction::Undo);
    }
    Result Redo(HDC cleanCanvas) noexcept {
        return Transfer(cleanCanvas, Direction::Redo);
    }
    bool CopyHighlightReference(HDC dest, RECT area, HDC current, HDC savedBackground) const noexcept {
        if (!dest || !current)
            return false;
        const HDC initial = Active() || reference_.count ? current : savedBackground;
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
        unsigned depth = reference_.count;
        if (Active() && depth == referenceLimit_)
            --depth;
        size_t previous = 0;
        for (unsigned i = 0; i < depth; ++i)
            previous += (reference_.changed >> i) & 1u;
        for (auto entry = history_.rbegin(); previous && entry != history_.rend(); ++entry, --previous)
            for (const SavedPatch& p : entry->patches)
                if (!Write(dest, origin, p, area))
                    return false;
        return true;
    }
};
}
