#include "AsioToolbar.h"

#include "AsioSettingsDialog.h"
#include "SessionStorage.h"

// clang-format off
#include <commctrl.h>
// clang-format on

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <fstream>
#include <ranges>

namespace soundor::vst3host
{
    namespace
    {
        constexpr std::array sizes { 75, 100, 125, 150, 175, 200, 250, 300 };
        constexpr int wideThreshold = 860;

        constexpr COLORREF background = RGB(26, 30, 36);
        constexpr COLORREF primary = RGB(240, 244, 248);
        constexpr COLORREF secondary = RGB(173, 186, 202);
        constexpr COLORREF track = RGB(57, 65, 76);
        constexpr COLORREF green = RGB(86, 220, 173);
        constexpr COLORREF amber = RGB(255, 193, 92);
        constexpr COLORREF red = RGB(255, 108, 104);

        constexpr RECT box(int left, int top, int right, int bottom)
        {
            return { .left = left, .top = top, .right = right, .bottom = bottom };
        }

        void fill(HDC dc, RECT rect, COLORREF color)
        {
            SetDCBrushColor(dc, color);
            FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        }

        // Retain brief overloads for about a second. Decay and dB conversion
        // belong to the UI thread, never the driver callback.
        struct Meter
        {
            int lit = 0;
            int clip = 0;

            bool tick(float peak)
            {
                const int before = lit;
                const bool clipped = clip > 0;
                const double db = 20.0 * std::log10(std::max(0.001, static_cast<double>(peak)));
                const int segments = static_cast<int>(std::ceil((db + 60.0) / 3.0));
                lit = std::max(lit - 1, std::clamp(segments, 0, 20));
                clip = peak >= 1.0F ? 30 : std::max(0, clip - 1);
                return before != lit || clipped != (clip > 0);
            }
        };

        // The shell still owns focus, DPI, closing and resize negotiation.
        // Only the child below the strip is exposed to IPlugView.
        class ToolbarEditor final : public EditorWindow
        {
        public:
            ToolbarEditor(AudioMonitor& monitor, const AsioSessionController& controller,
                          std::filesystem::path zoomPath)
                : monitor_(monitor), controller_(controller), zoomPath_(std::move(zoomPath))
            {
            }

            ~ToolbarEditor() override
            {
                shell_.reset();
                if (font_)
                    DeleteObject(font_);
            }

            bool initialize(EventLoop& loop, const std::string& title, int width, int height, Callbacks callbacks,
                            std::string& error)
            {
                resize_ = std::move(callbacks.resized);
                callbacks.resized = [this](int w, int h)
                {
                    if (shell_ && resize_)
                        resize_(w, std::max(1, h - stripHeight(w)));
                };
                shell_ = EditorWindow::create(loop, title, width, height, std::move(callbacks), error);
                if (! shell_ || ! shell_->parentHandle())
                    return false;
                const auto owner = static_cast<HWND>(shell_->parentHandle());
                const auto instance = GetModuleHandleW(nullptr);
                static const ATOM windowClass = []
                {
                    WNDCLASSEXW description {};
                    description.cbSize = sizeof description;
                    description.hInstance = GetModuleHandleW(nullptr);
                    description.hCursor = LoadCursorW(nullptr, IDC_ARROW);
                    description.lpfnWndProc = &ToolbarEditor::windowProc;
                    description.lpszClassName = L"SoundorAsioToolbar";
                    return RegisterClassExW(&description);
                }();
                INITCOMMONCONTROLSEX controls { .dwSize = sizeof(INITCOMMONCONTROLSEX), .dwICC = ICC_BAR_CLASSES };
                if (! windowClass || ! InitCommonControlsEx(&controls))
                    return false;
                constexpr DWORD child = WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN;
                view_ =
                    CreateWindowExW(0, L"STATIC", L"", child, 0, 0, width, height, owner, nullptr, instance, nullptr);
                bar_ = CreateWindowExW(0, MAKEINTATOM(windowClass), L"Audio", child, 0, 0, 1, 1, owner, nullptr,
                                       instance, nullptr);
                if (! view_ || ! bar_)
                    return false;
                SetWindowLongPtrW(bar_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
                constexpr DWORD button = WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW;
                settings_ = CreateWindowExW(0, L"BUTTON", L"Audio Settings", button, 0, 0, 1, 1, bar_, nullptr,
                                            instance, nullptr);
                size_ = CreateWindowExW(0, L"BUTTON", L"Size", button, 0, 0, 1, 1, bar_, nullptr, instance, nullptr);
                mute_ = CreateWindowExW(0, L"BUTTON", L"Mute", button, 0, 0, 1, 1, bar_, nullptr, instance, nullptr);
                slider_ = CreateWindowExW(0, TRACKBAR_CLASSW, L"Volume",
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_NOTICKS | TBS_FIXEDLENGTH, 0, 0, 1,
                                          1, bar_, nullptr, instance, nullptr);
                if (! settings_ || ! mute_ || ! slider_ || ! size_)
                    return false;
                SendMessageW(slider_, TBM_SETRANGE, FALSE, MAKELPARAM(0, 100));
                SendMessageW(slider_, TBM_SETPOS, TRUE, monitor_.volume.load());
                base_ = { width, height };
                baseScale_ = scale();
                setContentSize(width, height);
                return SetTimer(bar_, 1, 33, nullptr) != 0;
            }

            [[nodiscard]] const char* platformType() const override { return shell_->platformType(); }
            [[nodiscard]] void* parentHandle() const override { return view_; }
            [[nodiscard]] double scale() const override { return shell_->scale(); }
            void show() override
            {
                base_ = windowSize();
                baseScale_ = scale();
                if (resizable_ && resize_)
                {
                    const int requested = readAsioEditorSize(zoomPath_);
                    for (const int candidate : std::views::reverse(sizes))
                    {
                        if (candidate <= requested && fits(candidate))
                        {
                            applySize(candidate, false);
                            break;
                        }
                    }
                }
                shell_->show();
            }
            void setResizable(bool resizable) override
            {
                resizable_ = resizable;
                EnableWindow(size_, resizable);
                shell_->setResizable(resizable);
            }
            void setEditorMinimum(int width, int height) override { minimum_ = { width, height }; }
            void setEditorMaximum(int width, int height) override { maximum_ = { width, height }; }
            [[nodiscard]] std::pair<int, int> windowSize() const override
            {
                RECT rect {};
                GetClientRect(view_, &rect);
                return { rect.right, rect.bottom };
            }

            void setContentSize(int width, int height) override
            {
                dpiScale_ = scale() * zoom_ / 100.0;
                wchar_t label[24] {};
                std::swprintf(label, 24, L"Size %d%%", zoom_);
                SetWindowTextW(size_, dimensions(zoom_) == Size { width, height } ? label : L"Size");
                const int w = std::max(width, px(400));
                const int h = stripHeight(w);
                const bool compact = narrow(w);
                shell_->setContentSize(w, height + h);
                MoveWindow(view_, (w - width) / 2, h, width, height, TRUE);
                MoveWindow(bar_, 0, 0, w, h, TRUE);
                const int size = px(13);
                if (size != fontSize_)
                {
                    if (font_)
                        DeleteObject(font_);
                    fontSize_ = size;
                    font_ =
                        CreateFontW(-size, 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                    CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
                }
                const int y = h - px(27);
                muteX_ = w - px(compact ? 88 : 314);
                sliderX_ = compact ? (w >= px(490) ? px(218) : px(157)) : std::max(px(382), muteX_ - px(218));
                MoveWindow(size_, w - px(230), px(11), px(90), px(32), TRUE);
                MoveWindow(settings_, w - px(132), px(11), px(120), px(32), TRUE);
                MoveWindow(mute_, muteX_, y - px(16), px(76), px(32), TRUE);
                SendMessageW(slider_, TBM_SETTHUMBLENGTH, px(20), 0);
                MoveWindow(slider_, sliderX_, y - px(13), muteX_ - px(53) - sliderX_, px(26), TRUE);
                InvalidateRect(bar_, nullptr, FALSE);
            }

        private:
            [[nodiscard]] int px(int units) const { return static_cast<int>(std::lround(dpiScale_ * units)); }
            [[nodiscard]] bool narrow(int width) const { return width < px(wideThreshold); }
            [[nodiscard]] int stripHeight(int width) const { return px(narrow(width) ? 104 : 54); }

            // Base dimensions are the plugin's attached size, at the original
            // monitor density. Avoid accumulating rounding across presets.
            using Size = std::pair<int, int>;
            [[nodiscard]] Size dimensions(int percent) const
            {
                const double ratio = scale() / baseScale_ * percent / 100.0;
                return { static_cast<int>(std::lround(base_.first * ratio)),
                         static_cast<int>(std::lround(base_.second * ratio)) };
            }

            [[nodiscard]] RECT workArea() const
            {
                MONITORINFO info {};
                info.cbSize = sizeof info;
                GetMonitorInfoW(MonitorFromWindow(GetParent(bar_), MONITOR_DEFAULTTONEAREST), &info);
                return info.rcWork;
            }

            [[nodiscard]] bool fits(int percent) const
            {
                const auto [width, height] = dimensions(percent);
                if (width < minimum_.first || height < minimum_.second || width > maximum_.first
                    || height > maximum_.second)
                    return false;
                const double factor = scale() * percent / 100.0;
                const int w = std::max(width, static_cast<int>(std::lround(400 * factor)));
                const int h =
                    height
                    + static_cast<int>(std::lround((w < std::lround(wideThreshold * factor) ? 104 : 54) * factor));
                RECT outer {};
                GetWindowRect(GetParent(bar_), &outer);
                const auto [cw, ch] = shell_->windowSize();
                const auto area = workArea();
                return w + outer.right - outer.left - cw <= area.right - area.left
                       && h + outer.bottom - outer.top - ch <= area.bottom - area.top;
            }

            void applySize(int percent, bool save)
            {
                if (! resizable_ || ! resize_ || ! std::ranges::binary_search(sizes, percent) || ! fits(percent))
                    return;
                const auto [width, height] = dimensions(percent);
                zoom_ = percent;
                // This is the same constraint negotiation as a user resize.
                resize_(width, height);
                const auto owner = GetParent(bar_);
                RECT bounds {};
                GetWindowRect(owner, &bounds);
                const auto area = workArea();
                const auto x = std::max(area.left, std::min(bounds.left, area.right - (bounds.right - bounds.left)));
                const auto y = std::max(area.top, std::min(bounds.top, area.bottom - (bounds.bottom - bounds.top)));
                if (x != bounds.left || y != bounds.top)
                    SetWindowPos(owner, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                if (save && ! zoomPath_.empty())
                {
                    try
                    {
                        writeFileAtomically(zoomPath_, std::to_string(percent));
                    }
                    catch (const std::exception& error)
                    {
                        std::fprintf(stderr, "soundor-vst3-host: could not save editor size: %s\n", error.what());
                    }
                }
            }

            void sizeMenu() const
            {
                HMENU menu = CreatePopupMenu();
                if (! menu)
                    return;
                for (const auto percent : sizes)
                {
                    wchar_t label[12] {};
                    std::swprintf(label, 12, L"%d%%", percent);
                    const UINT flags =
                        static_cast<UINT>(fits(percent) ? MF_ENABLED : MF_GRAYED)
                        | static_cast<UINT>(windowSize() == dimensions(percent) ? MF_CHECKED : MF_UNCHECKED);
                    AppendMenuW(menu, flags, static_cast<UINT_PTR>(percent), label);
                }
                RECT rect {};
                GetWindowRect(size_, &rect);
                TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN, rect.left, rect.bottom, 0, bar_, nullptr);
                DestroyMenu(menu);
            }

            void text(HDC dc, std::wstring_view label, RECT rect, COLORREF color, UINT align = DT_LEFT) const
            {
                auto previous = SelectObject(dc, font_);
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, color);
                DrawTextW(dc, label.data(), static_cast<int>(label.size()), &rect,
                          DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | align);
                SelectObject(dc, previous);
            }

            void meter(HDC dc, const Meter& level, const wchar_t* name, int x, int y, int width) const
            {
                text(dc, name, box(x, y - px(9), x + px(31), y + px(9)), secondary);
                x += px(34);
                for (int i = 0; i < 20; ++i)
                {
                    const auto color = i >= 18 ? amber : green;
                    fill(dc, box(x + i * width / 20, y - px(3), x + (i + 1) * width / 20 - px(1), y + px(3)),
                         i < level.lit ? color : track);
                }
                fill(dc, box(x + width + px(2), y - px(3), x + width + px(7), y + px(3)), level.clip ? red : track);
            }

            void paint(HDC dc, RECT bounds) const
            {
                fill(dc, bounds, background);
                const int w = bounds.right;
                const bool compact = narrow(w);
                const int y = bounds.bottom - px(27);
                fill(dc, box(px(14), px(14), px(21), px(21)), readout_.color);
                text(dc, readout_.status, box(px(29), px(7), px(175), px(27)), primary);
                wchar_t info[64] {};
                if (readout_.frames)
                {
                    if (readout_.latency)
                        std::swprintf(info, 64, L"%lu frames   \u00b7   %.2f ms", readout_.frames, *readout_.latency);
                    else
                        std::swprintf(info, 64, L"%lu frames   \u00b7   N/A", readout_.frames);
                }
                text(dc, info, box(px(13), px(26), px(180), px(46)), secondary);
                const int start = compact ? px(13) : px(184);
                const int length = compact ? px(90) : sliderX_ - start - px(114);
                meter(dc, input_, L"IN", start, y - px(9), length);
                meter(dc, output_, L"OUT", start, y + px(9), length);
                if (! compact || w >= px(490))
                    text(dc, L"Volume", box(sliderX_ - px(57), y - px(11), sliderX_, y + px(11)), secondary);
                wchar_t percent[12] {};
                std::swprintf(percent, 12, L"%d%%", monitor_.volume.load());
                text(dc, percent, box(muteX_ - px(53), y - px(12), muteX_ - px(10), y + px(12)), primary, DT_RIGHT);
                fill(dc, box(0, bounds.bottom - 1, w, bounds.bottom), track);
            }

            // Keep native hit testing, keyboard navigation and accessibility.
            void drawSlider(HDC dc) const
            {
                RECT bounds {}, thumb {};
                GetClientRect(slider_, &bounds);
                SendMessageW(slider_, TBM_GETTHUMBRECT, 0, reinterpret_cast<LPARAM>(&thumb));
                const int x = (thumb.left + thumb.right) / 2;
                const int y = bounds.bottom / 2;
                fill(dc, bounds, background);
                fill(dc, box(px(4), y - px(2), x, y + px(2)), green);
                fill(dc, box(x, y - px(2), bounds.right - px(4), y + px(2)), track);
                auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
                auto pen = SelectObject(dc, GetStockObject(NULL_PEN));
                SetDCBrushColor(dc, primary);
                const int r = px(6);
                Ellipse(dc, x - r, y - r, x + r, y + r);
                SelectObject(dc, pen);
                SelectObject(dc, brush);
                if (GetFocus() == slider_)
                    DrawFocusRect(dc, &bounds);
            }

            void button(const DRAWITEMSTRUCT& item) const
            {
                const bool mute = item.hwndItem == mute_;
                const bool active = mute && monitor_.muted.load();
                const bool pressed = (item.itemState & ODS_SELECTED) != 0;
                const auto dc = item.hDC;
                RECT rect = item.rcItem;
                fill(dc, rect, background);
                auto oldBrush = SelectObject(dc, GetStockObject(DC_BRUSH));
                auto oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
                SetDCBrushColor(dc, pressed ? secondary : active ? red : track);
                RoundRect(dc, 0, 0, rect.right, rect.bottom, px(10), px(10));
                SelectObject(dc, oldPen);
                SelectObject(dc, oldBrush);
                wchar_t caption[32] {};
                GetWindowTextW(item.hwndItem, caption, 32);
                text(dc, caption, rect,
                     (item.itemState & ODS_DISABLED) != 0 ? secondary
                     : active || pressed                  ? background
                                                          : primary,
                     DT_CENTER);
                if ((item.itemState & ODS_FOCUS) != 0)
                {
                    InflateRect(&rect, -px(3), -px(3));
                    DrawFocusRect(dc, &rect);
                }
            }

            static LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
            {
                auto* self = std::bit_cast<ToolbarEditor*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
                if (! self)
                    return DefWindowProcW(hwnd, msg, wp, lp);
                switch (msg)
                {
                    case WM_COMMAND:
                        if (lp == 0 && HIWORD(wp) == 0)
                        {
                            self->applySize(LOWORD(wp), true);
                            return 0;
                        }
                        if (HIWORD(wp) == BN_CLICKED && std::bit_cast<HWND>(lp) == self->size_)
                        {
                            self->sizeMenu();
                            return 0;
                        }
                        if (HIWORD(wp) == BN_CLICKED && std::bit_cast<HWND>(lp) == self->settings_)
                            PostMessageW(GetParent(hwnd), WM_SYSCOMMAND, kSysMenuAudioSettingsId, 0);
                        if (HIWORD(wp) == BN_CLICKED && std::bit_cast<HWND>(lp) == self->mute_)
                        {
                            const bool mute = ! self->monitor_.muted.load();
                            self->monitor_.muted.store(mute);
                            SetWindowTextW(self->mute_, mute ? L"Unmute" : L"Mute");
                            InvalidateRect(self->mute_, nullptr, FALSE);
                        }
                        return 0;
                    case WM_HSCROLL:
                        if (std::bit_cast<HWND>(lp) == self->slider_)
                        {
                            self->monitor_.volume.store(
                                static_cast<int>(SendMessageW(self->slider_, TBM_GETPOS, 0, 0)));
                            InvalidateRect(hwnd, nullptr, FALSE);
                        }
                        return 0;
                    case WM_NOTIFY:
                    {
                        const auto* header = std::bit_cast<const NMHDR*>(lp);
                        if (header->hwndFrom == self->slider_ && header->code == NM_CUSTOMDRAW)
                        {
                            const auto* draw = std::bit_cast<const NMCUSTOMDRAW*>(lp);
                            if (draw->dwDrawStage == CDDS_PREPAINT)
                            {
                                self->drawSlider(draw->hdc);
                                return CDRF_SKIPDEFAULT;
                            }
                        }
                        break;
                    }
                    case WM_DRAWITEM:
                        self->button(*std::bit_cast<const DRAWITEMSTRUCT*>(lp));
                        return TRUE;
                    case WM_CTLCOLORSTATIC:
                        SetDCBrushColor(std::bit_cast<HDC>(wp), background);
                        return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
                    case WM_TIMER:
                    {
                        const bool inputChanged = self->input_.tick(self->monitor_.inputPeak.exchange(0));
                        const bool outputChanged = self->output_.tick(self->monitor_.outputPeak.exchange(0));
                        const auto next = self->readout();
                        if (inputChanged || outputChanged || self->readout_ != next)
                        {
                            self->readout_ = next;
                            InvalidateRect(hwnd, nullptr, FALSE);
                        }
                        return 0;
                    }
                    case WM_PAINT:
                    {
                        PAINTSTRUCT ps {};
                        auto dc = BeginPaint(hwnd, &ps);
                        RECT bounds {};
                        GetClientRect(hwnd, &bounds);
                        auto memory = CreateCompatibleDC(dc);
                        auto bitmap = CreateCompatibleBitmap(dc, bounds.right, bounds.bottom);
                        auto old = SelectObject(memory, bitmap);
                        self->paint(memory, bounds);
                        BitBlt(dc, 0, 0, bounds.right, bounds.bottom, memory, 0, 0, SRCCOPY);
                        SelectObject(memory, old);
                        DeleteObject(bitmap);
                        DeleteDC(memory);
                        EndPaint(hwnd, &ps);
                        return 0;
                    }
                    case WM_PRINTCLIENT:
                    {
                        RECT bounds {};
                        GetClientRect(hwnd, &bounds);
                        self->paint(std::bit_cast<HDC>(wp), bounds);
                        return 0;
                    }
                    case WM_NCDESTROY:
                        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
                        break;
                    default:
                        break;
                }
                return DefWindowProcW(hwnd, msg, wp, lp);
            }

            struct Readout
            {
                std::wstring_view status;
                COLORREF color;
                unsigned long frames;
                std::optional<double> latency;
                bool operator==(const Readout&) const = default;
            };
            [[nodiscard]] Readout readout() const
            {
                const auto& state = controller_.playback();
                const bool playing = std::holds_alternative<Playing>(state);
                const bool starting = std::holds_alternative<Starting>(state);
                const auto* idle = std::get_if<Idle>(&state);
                const bool error = (idle && ! idle->error.empty()) || std::holds_alternative<Preserved>(state);
                const wchar_t* status = playing    ? L"Playing"
                                        : starting ? L"Starting"
                                        : error    ? L"Audio error"
                                                   : L"Disconnected";
                const auto report = controller_.report();
                return { .status = status,
                         .color = playing ? green
                                  : error ? red
                                          : amber,
                         .frames = report ? report->driverFrames : 0,
                         .latency = report ? totalLatencyMs(*report) : std::nullopt };
            }

            AudioMonitor& monitor_;
            const AsioSessionController& controller_;
            Readout readout_ = readout();
            Meter input_;
            Meter output_;
            HWND view_ = nullptr;
            HWND bar_ = nullptr;
            const std::filesystem::path zoomPath_;
            std::function<void(int, int)> resize_;
            Size base_;
            Size minimum_ { 1, 1 };
            Size maximum_ { std::numeric_limits<int>::max(), std::numeric_limits<int>::max() };
            double baseScale_ = 1.0;
            int zoom_ = 100;
            bool resizable_ = false;
            HWND size_ = nullptr;
            HWND settings_ = nullptr;
            HWND mute_ = nullptr;
            HWND slider_ = nullptr;
            HFONT font_ = nullptr;
            int fontSize_ = 0;
            int muteX_ = 0;
            int sliderX_ = 0;
            double dpiScale_ = 1.0;
            std::unique_ptr<EditorWindow> shell_;
        };
    } // namespace

    int readAsioEditorSize(const std::filesystem::path& path)
    {
        if (path.empty())
            return 100;
        std::ifstream file(path, std::ios::binary);
        std::array<char, 4> bytes {};
        file.read(bytes.data(), bytes.size());
        const std::string_view value(bytes.data(), static_cast<size_t>(file.gcount()));
        for (const auto percent : sizes)
            if (value == std::to_string(percent))
                return percent;
        return 100;
    }

    std::unique_ptr<EditorWindow> createAsioEditor(EventLoop& loop, const std::string& title, int width, int height,
                                                   EditorWindow::Callbacks callbacks, std::string& error,
                                                   AudioMonitor* monitor, const AsioSessionController& controller,
                                                   std::filesystem::path zoomPath)
    {
        if (! monitor)
            return EditorWindow::create(loop, title, width, height, std::move(callbacks), error);
        auto editor = std::make_unique<ToolbarEditor>(*monitor, controller, std::move(zoomPath));
        if (! editor->initialize(loop, title, width, height, std::move(callbacks), error))
        {
            error = "could not create the ASIO toolbar";
            return nullptr;
        }
        return editor;
    }
} // namespace soundor::vst3host
