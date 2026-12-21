// Windows-only native modal ASIO Audio Settings dialog and editor system-menu
// subclass. Never touches EditorWindowWindows.cpp or generic host behavior.
#include "AsioSettingsDialog.h"

#include "AsioSettingsIds.h"

// clang-format off
#include <commctrl.h>
// clang-format on

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace soundor::vst3host
{
    namespace
    {
        // The VST3 runtime discovers this per-window system command on attachment.
        constexpr auto audioSettingsProperty = L"Soundor.AudioSettingsCommand.v1";
        constexpr UINT_PTR kEditorSubclassId = 0x53415349U; // 'SASI'
        constexpr UINT kMsgRefreshDialog = WM_APP + 0x21U;

        std::wstring utf8ToWide(std::string_view utf8)
        {
            if (utf8.empty())
                return {};
            const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
            if (needed <= 0)
                return {};
            std::wstring out(static_cast<size_t>(needed), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
            return out;
        }

        std::string wideToUtf8(std::wstring_view wide)
        {
            if (wide.empty())
                return {};
            const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0,
                                                   nullptr, nullptr);
            if (needed <= 0)
                return {};
            std::string out(static_cast<size_t>(needed), '\0');
            WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr,
                                nullptr);
            return out;
        }

        std::wstring getWindowTextWide(HWND hwnd)
        {
            const int length = GetWindowTextLengthW(hwnd);
            if (length <= 0)
                return {};
            std::wstring buffer(static_cast<size_t>(length) + 1, L'\0');
            const int copied = GetWindowTextW(hwnd, buffer.data(), length + 1);
            buffer.resize(static_cast<size_t>(std::max(copied, 0)));
            return buffer;
        }

        std::wstring getComboSelectionText(HWND combo)
        {
            const LRESULT sel = SendMessageW(combo, CB_GETCURSEL, 0, 0);
            if (sel == CB_ERR)
                return getWindowTextWide(combo);
            const LRESULT len = SendMessageW(combo, CB_GETLBTEXTLEN, static_cast<WPARAM>(sel), 0);
            if (len <= 0)
                return {};
            std::wstring buffer(static_cast<size_t>(len) + 1, L'\0');
            const LRESULT copied =
                SendMessageW(combo, CB_GETLBTEXT, static_cast<WPARAM>(sel), reinterpret_cast<LPARAM>(buffer.data()));
            buffer.resize(static_cast<size_t>(std::max<LRESULT>(copied, 0)));
            return buffer;
        }

        std::optional<int> parseStrictIntText(std::string_view text) noexcept
        {
            while (! text.empty() && (text.front() == ' ' || text.front() == '\t'))
                text.remove_prefix(1);
            while (! text.empty() && (text.back() == ' ' || text.back() == '\t'))
                text.remove_suffix(1);
            if (text.empty())
                return std::nullopt;
            int value = 0;
            const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (ec != std::errc {} || ptr != text.data() + text.size())
                return std::nullopt;
            return value;
        }

        struct DialogContext
        {
            HWND owner = nullptr;
            AsioSessionController* controller = nullptr;
            SettingsDialog* dialog = nullptr;
            bool ownerlessRecovery = false;
            bool updatingControls = false;
            struct Input
            {
                int first;
                bool stereo;
            };
            std::vector<Input> inputValues;
            std::vector<int> outputPairStarts;
        };

        // UI-thread-only active modal dialog state (single dialog instance) and
        // single ASIO editor system-menu callback (avoids int-to-ptr casts and
        // raw heap allocations across Win32 WndProc boundaries).
        HWND gActiveSettingsDialog = nullptr;
        DialogContext* gActiveDialogCtx = nullptr;
        std::function<void()> gEditorOpenSettingsCallback;

        void populateChannelCombos(HWND hwnd, DialogContext& ctx)
        {
            HWND inputCombo = GetDlgItem(hwnd, IDC_ASIO_INPUT);
            HWND outputCombo = GetDlgItem(hwnd, IDC_ASIO_OUTPUT);
            SendMessageW(inputCombo, CB_RESETCONTENT, 0, 0);
            SendMessageW(outputCombo, CB_RESETCONTENT, 0, 0);
            ctx.inputValues.clear();
            ctx.outputPairStarts.clear();

            const AsioDeviceDescriptor* dev = findUniqueAsioDevice(ctx.controller->devices(), ctx.dialog->draft.driver);
            if (dev == nullptr)
                return;

            int inputSel = -1;
            const auto addInput = [&](int first, bool stereo, const std::wstring& label)
            {
                SendMessageW(inputCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
                ctx.inputValues.push_back({ .first = first, .stereo = stereo });
                if (first == ctx.dialog->draft.input && stereo == ctx.dialog->draft.stereoInput)
                    inputSel = static_cast<int>(ctx.inputValues.size()) - 1;
            };
            for (int ch = 1; ch <= dev->maxInputChannels; ++ch)
                addInput(ch, false, L"Mono " + std::to_wstring(ch));
            for (int ch = 1; ch < dev->maxInputChannels; ch += 2)
                addInput(ch, true, L"Stereo " + std::to_wstring(ch) + L"-" + std::to_wstring(ch + 1));
            if (inputSel >= 0)
                SendMessageW(inputCombo, CB_SETCURSEL, static_cast<WPARAM>(inputSel), 0);

            int outputSel = -1;
            ctx.outputPairStarts = availableOutputPairStarts(*dev);
            for (size_t i = 0; i < ctx.outputPairStarts.size(); ++i)
            {
                const int first = ctx.outputPairStarts[i];
                const std::wstring label = std::to_wstring(first) + L"-" + std::to_wstring(first + 1);
                SendMessageW(outputCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
                if (first == ctx.dialog->draft.firstOutput)
                    outputSel = static_cast<int>(i);
            }
            if (outputSel >= 0)
                SendMessageW(outputCombo, CB_SETCURSEL, static_cast<WPARAM>(outputSel), 0);
        }

        void populateDriverCombo(HWND hwnd, DialogContext& ctx)
        {
            HWND driverCombo = GetDlgItem(hwnd, IDC_ASIO_DRIVER);
            SendMessageW(driverCombo, CB_RESETCONTENT, 0, 0);

            const auto asioDevices = listAsioDevices(ctx.controller->devices());
            int selectedIndex = -1;
            for (size_t i = 0; i < asioDevices.size(); ++i)
            {
                const std::wstring name = utf8ToWide(asioDevices[i].name);
                SendMessageW(driverCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
                if (asioDevices[i].name == ctx.dialog->draft.driver)
                    selectedIndex = static_cast<int>(i);
            }
            if (selectedIndex >= 0)
                SendMessageW(driverCombo, CB_SETCURSEL, static_cast<WPARAM>(selectedIndex), 0);

            populateChannelCombos(hwnd, ctx);
        }

        void populateFramesCombo(HWND hwnd, const AudioSettings& draft)
        {
            HWND framesCombo = GetDlgItem(hwnd, IDC_ASIO_FRAMES);
            SendMessageW(framesCombo, CB_RESETCONTENT, 0, 0);
            constexpr std::array<int, 9> presets { 32, 48, 64, 96, 128, 192, 256, 512, 1024 };
            for (const int preset : presets)
            {
                const std::wstring text = std::to_wstring(preset);
                SendMessageW(framesCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
            }
            const std::wstring current = std::to_wstring(draft.frames);
            SetWindowTextW(framesCombo, current.c_str());
        }

        void updateStatusAndButtons(HWND hwnd, DialogContext& ctx)
        {
            const auto& controller = *ctx.controller;
            const auto& playback = controller.playback();
            ctx.dialog->live = controller.report();

            std::string statusText;
            if (const auto* playing = std::get_if<Playing>(&playback))
            {
                statusText = "Playing: " + playing->current.driver + " (in " + std::to_string(playing->current.input)
                             + (playing->current.stereoInput ? "-" + std::to_string(playing->current.input + 1) : "")
                             + ", out " + std::to_string(playing->current.firstOutput) + "-"
                             + std::to_string(playing->current.firstOutput + 1) + ", req "
                             + std::to_string(playing->current.frames) + ")";
            }
            else if (const auto* starting = std::get_if<Starting>(&playback))
            {
                statusText = "Starting: " + starting->candidate.driver + "...";
            }
            else if (const auto* idle = std::get_if<Idle>(&playback))
            {
                statusText = idle->error.empty() ? "Idle (not playing)" : ("Stopped: " + idle->error);
            }
            else if (const auto* preserved = std::get_if<Preserved>(&playback))
            {
                statusText = "Fatal ASIO teardown error: " + preserved->error;
            }
            else
            {
                statusText = "Closed";
            }

            if (! controller.lastPanelError().empty())
                statusText += " | " + controller.lastPanelError();
            if (! controller.lastSaveError().empty())
                statusText += " | Save failed: " + controller.lastSaveError();

            SetDlgItemTextW(hwnd, IDC_ASIO_STATUS, utf8ToWide(statusText).c_str());

            if (const auto report = ctx.dialog->live; report.has_value())
            {
                char rateBuf[128] {};
                (void)std::snprintf(rateBuf, sizeof(rateBuf), "Sample rate: %.1f Hz | Driver buffer: %lu frames",
                                    report->rate, report->driverFrames);
                SetDlgItemTextW(hwnd, IDC_ASIO_RATE_FRAMES, utf8ToWide(rateBuf).c_str());

                const auto total = totalLatencyMs(*report);
                char latBuf[160] {};
                if (report->inputMs.has_value() && report->outputMs.has_value() && total.has_value())
                {
                    (void)std::snprintf(latBuf, sizeof(latBuf),
                                        "Driver latency: In %.2f ms | Out %.2f ms | Total %.2f ms", *report->inputMs,
                                        *report->outputMs, *total);
                }
                else
                {
                    const std::string inStr = report->inputMs.has_value()
                                                  ? (std::to_string(*report->inputMs).substr(0, 5) + " ms")
                                                  : "Unavailable";
                    const std::string outStr = report->outputMs.has_value()
                                                   ? (std::to_string(*report->outputMs).substr(0, 5) + " ms")
                                                   : "Unavailable";
                    (void)std::snprintf(latBuf, sizeof(latBuf), "Driver latency: In %s | Out %s | Total Unavailable",
                                        inStr.c_str(), outStr.c_str());
                }
                SetDlgItemTextW(hwnd, IDC_ASIO_LATENCY, utf8ToWide(latBuf).c_str());

                char plugBuf[128] {};
                const double pluginMs =
                    report->rate > 0.0 ? (1000.0 * static_cast<double>(report->pluginSamples) / report->rate) : 0.0;
                (void)std::snprintf(plugBuf, sizeof(plugBuf), "Plugin: %d in / %d out | Latency: %u samples (%.2f ms)",
                                    report->pluginInputs, report->pluginOutputs,
                                    static_cast<unsigned>(report->pluginSamples), pluginMs);
                SetDlgItemTextW(hwnd, IDC_ASIO_PLUGIN_LATENCY, utf8ToWide(plugBuf).c_str());
            }
            else
            {
                SetDlgItemTextW(hwnd, IDC_ASIO_RATE_FRAMES, L"Sample rate: Unavailable | Driver buffer: Unavailable");
                SetDlgItemTextW(hwnd, IDC_ASIO_LATENCY, L"Driver latency: Unavailable | Total: Unavailable");
                SetDlgItemTextW(hwnd, IDC_ASIO_PLUGIN_LATENCY, L"Plugin latency: Unavailable");
            }

            const DialogActions actions = dialogActions(controller, ctx.dialog->draft);
            EnableWindow(GetDlgItem(hwnd, IDC_ASIO_APPLY), actions.canApply ? TRUE : FALSE);
            EnableWindow(GetDlgItem(hwnd, IDC_ASIO_RETRY), actions.canRetry ? TRUE : FALSE);
            EnableWindow(GetDlgItem(hwnd, IDC_ASIO_PANEL), actions.canOpenPanel ? TRUE : FALSE);
            EnableWindow(GetDlgItem(hwnd, IDCANCEL), actions.canCancel ? TRUE : FALSE);
        }

        void readDraftFromControls(HWND hwnd, DialogContext& ctx)
        {
            HWND driverCombo = GetDlgItem(hwnd, IDC_ASIO_DRIVER);
            const std::wstring driverWide = getComboSelectionText(driverCombo);
            if (! driverWide.empty())
                ctx.dialog->draft.driver = wideToUtf8(driverWide);

            HWND inputCombo = GetDlgItem(hwnd, IDC_ASIO_INPUT);
            const LRESULT inputSel = SendMessageW(inputCombo, CB_GETCURSEL, 0, 0);
            if (inputSel != CB_ERR && static_cast<size_t>(inputSel) < ctx.inputValues.size())
            {
                const auto selected = ctx.inputValues[static_cast<size_t>(inputSel)];
                ctx.dialog->draft.input = selected.first;
                ctx.dialog->draft.stereoInput = selected.stereo;
            }

            HWND outputCombo = GetDlgItem(hwnd, IDC_ASIO_OUTPUT);
            const LRESULT outputSel = SendMessageW(outputCombo, CB_GETCURSEL, 0, 0);
            if (outputSel != CB_ERR && static_cast<size_t>(outputSel) < ctx.outputPairStarts.size())
                ctx.dialog->draft.firstOutput = ctx.outputPairStarts[static_cast<size_t>(outputSel)];

            HWND framesCombo = GetDlgItem(hwnd, IDC_ASIO_FRAMES);
            const std::string framesUtf8 = wideToUtf8(getWindowTextWide(framesCombo));
            const auto parsedFrames = parseStrictIntText(framesUtf8);
            ctx.dialog->draft.frames = parsedFrames.value_or(0);
        }

        INT_PTR CALLBACK settingsDialogProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM /*lParam*/)
        {
            DialogContext* ctx = gActiveDialogCtx;

            switch (msg)
            {
                case WM_INITDIALOG:
                {
                    if (ctx == nullptr)
                        return FALSE;
#if defined(SOUNDOR_STANDALONE_ICON)
                    SendMessageW(hwnd, WM_SETICON, ICON_BIG,
                                 reinterpret_cast<LPARAM>(LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1))));
#endif
                    gActiveSettingsDialog = hwnd;
                    ctx->updatingControls = true;
                    populateDriverCombo(hwnd, *ctx);
                    populateFramesCombo(hwnd, ctx->dialog->draft);
                    ctx->updatingControls = false;
                    updateStatusAndButtons(hwnd, *ctx);
                    return TRUE;
                }

                case kMsgRefreshDialog:
                {
                    if (ctx == nullptr)
                        return TRUE;
                    ctx->updatingControls = true;
                    populateDriverCombo(hwnd, *ctx);
                    ctx->updatingControls = false;
                    updateStatusAndButtons(hwnd, *ctx);
                    if (ctx->ownerlessRecovery && std::holds_alternative<Playing>(ctx->controller->playback()))
                        EndDialog(hwnd, IDOK);
                    else if (ctx->controller->exitRequested()
                             || std::holds_alternative<Preserved>(ctx->controller->playback())
                             || std::holds_alternative<Closed>(ctx->controller->playback()))
                        EndDialog(hwnd, IDCANCEL);
                    return TRUE;
                }

                case WM_COMMAND:
                {
                    if (ctx == nullptr || ctx->updatingControls)
                        return FALSE;
                    const WORD controlId = LOWORD(wParam);
                    const WORD notifyCode = HIWORD(wParam);

                    if (controlId == IDC_ASIO_DRIVER && notifyCode == CBN_SELCHANGE)
                    {
                        const std::wstring driverWide = getComboSelectionText(GetDlgItem(hwnd, IDC_ASIO_DRIVER));
                        ctx->dialog->draft.driver = wideToUtf8(driverWide);
                        ctx->updatingControls = true;
                        populateChannelCombos(hwnd, *ctx);
                        ctx->updatingControls = false;
                        updateStatusAndButtons(hwnd, *ctx);
                        return TRUE;
                    }

                    if ((controlId == IDC_ASIO_INPUT && notifyCode == CBN_SELCHANGE)
                        || (controlId == IDC_ASIO_OUTPUT && notifyCode == CBN_SELCHANGE)
                        || (controlId == IDC_ASIO_FRAMES
                            && (notifyCode == CBN_EDITCHANGE || notifyCode == CBN_SELCHANGE)))
                    {
                        if (controlId == IDC_ASIO_FRAMES && notifyCode == CBN_SELCHANGE)
                        {
                            const std::string text =
                                wideToUtf8(getComboSelectionText(GetDlgItem(hwnd, IDC_ASIO_FRAMES)));
                            ctx->dialog->draft.frames = parseStrictIntText(text).value_or(0);
                        }
                        else
                        {
                            readDraftFromControls(hwnd, *ctx);
                        }
                        updateStatusAndButtons(hwnd, *ctx);
                        return TRUE;
                    }

                    if (controlId == IDC_ASIO_APPLY && notifyCode == BN_CLICKED)
                    {
                        readDraftFromControls(hwnd, *ctx);
                        if (! dialogActions(*ctx->controller, ctx->dialog->draft).canApply)
                            return TRUE;
                        ctx->controller->setPersistConfirmed(true);
                        ctx->controller->apply(ctx->dialog->draft);
                        if (gActiveSettingsDialog != hwnd)
                            return TRUE;
                        ctx->updatingControls = true;
                        populateDriverCombo(hwnd, *ctx);
                        ctx->updatingControls = false;
                        updateStatusAndButtons(hwnd, *ctx);
                        return TRUE;
                    }

                    if (controlId == IDC_ASIO_RETRY && notifyCode == BN_CLICKED)
                    {
                        if (! dialogActions(*ctx->controller, ctx->dialog->draft).canRetry)
                            return TRUE;
                        ctx->controller->apply(ctx->dialog->draft);
                        if (gActiveSettingsDialog != hwnd)
                            return TRUE;
                        ctx->updatingControls = true;
                        populateDriverCombo(hwnd, *ctx);
                        ctx->updatingControls = false;
                        updateStatusAndButtons(hwnd, *ctx);
                        return TRUE;
                    }

                    if (controlId == IDC_ASIO_PANEL && notifyCode == BN_CLICKED)
                    {
                        if (! dialogActions(*ctx->controller, ctx->dialog->draft).canOpenPanel)
                            return TRUE;
                        ctx->controller->panel(ctx->dialog->draft.driver);
                        if (gActiveSettingsDialog != hwnd)
                            return TRUE;
                        ctx->updatingControls = true;
                        populateDriverCombo(hwnd, *ctx);
                        ctx->updatingControls = false;
                        updateStatusAndButtons(hwnd, *ctx);
                        return TRUE;
                    }

                    if (controlId == IDCANCEL)
                    {
                        if (! dialogActions(*ctx->controller, ctx->dialog->draft).canCancel)
                            return TRUE;
                        if (ctx->ownerlessRecovery)
                            ctx->controller->requestClose();
                        EndDialog(hwnd, IDCANCEL);
                        return TRUE;
                    }
                    return FALSE;
                }

                case WM_CLOSE:
                {
                    if (ctx != nullptr && ! dialogActions(*ctx->controller, ctx->dialog->draft).canCancel)
                        return TRUE;
                    if (ctx != nullptr && ctx->ownerlessRecovery)
                        ctx->controller->requestClose();
                    EndDialog(hwnd, IDCANCEL);
                    return TRUE;
                }

                case WM_DESTROY:
                {
                    if (gActiveSettingsDialog == hwnd)
                        gActiveSettingsDialog = nullptr;
                    return TRUE;
                }

                default:
                    return FALSE;
            }
        }

        LRESULT CALLBACK editorMenuSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                                UINT_PTR /*subclassId*/, DWORD_PTR /*refData*/)
        {
            if (msg == WM_SYSCOMMAND && (wParam & 0xFFF0U) == kSysMenuAudioSettingsId)
            {
                if (gEditorOpenSettingsCallback)
                    gEditorOpenSettingsCallback();
                return 0;
            }
            if (msg == WM_NCDESTROY)
            {
                RemovePropW(hwnd, audioSettingsProperty);
                RemoveWindowSubclass(hwnd, &editorMenuSubclassProc, kEditorSubclassId);
                gEditorOpenSettingsCallback = nullptr;
            }
            return DefSubclassProc(hwnd, msg, wParam, lParam);
        }
    } // namespace

    void showSettings(HWND owner, AsioSessionController& controller, SettingsDialog& dialog)
    {
        if (gActiveSettingsDialog != nullptr && IsWindow(gActiveSettingsDialog) != 0)
        {
            SetForegroundWindow(gActiveSettingsDialog);
            return;
        }

        DialogContext ctx;
        ctx.owner = owner;
        ctx.controller = &controller;
        ctx.dialog = &dialog;
        ctx.ownerlessRecovery = (owner == nullptr);

        struct ActiveCtxGuard
        {
            explicit ActiveCtxGuard(DialogContext* active) noexcept { gActiveDialogCtx = active; }
            ~ActiveCtxGuard() noexcept { gActiveDialogCtx = nullptr; }
        } guard(&ctx);

        const INT_PTR rc = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_ASIO_SETTINGS), owner,
                                           &settingsDialogProc, 0);
        applySettingsDialogDismiss(ctx.ownerlessRecovery, rc != IDOK, rc == -1, controller);
    }

    void refreshActiveSettingsDialog()
    {
        if (gActiveSettingsDialog != nullptr && IsWindow(gActiveSettingsDialog) != 0)
            PostMessageW(gActiveSettingsDialog, kMsgRefreshDialog, 0, 0);
    }

    void closeActiveSettingsDialog()
    {
        if (gActiveSettingsDialog != nullptr && IsWindow(gActiveSettingsDialog) != 0)
            EndDialog(gActiveSettingsDialog, IDCANCEL);
    }

    void attachAsioSettingsMenu(HWND editorHwnd, std::function<void()> onOpenSettings)
    {
        if (editorHwnd == nullptr || IsWindow(editorHwnd) == 0)
            return;

        if (HMENU sysMenu = GetSystemMenu(editorHwnd, FALSE); sysMenu != nullptr)
        {
            AppendMenuW(sysMenu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(sysMenu, MF_STRING, kSysMenuAudioSettingsId, L"Audio Settings...\tAlt+Space");
        }

        gEditorOpenSettingsCallback = std::move(onOpenSettings);
        if (SetWindowSubclass(editorHwnd, &editorMenuSubclassProc, kEditorSubclassId, 0) == FALSE)
            gEditorOpenSettingsCallback = nullptr;
        else
            SetPropW(editorHwnd, audioSettingsProperty,
                     std::bit_cast<HANDLE>(static_cast<UINT_PTR>(kSysMenuAudioSettingsId)));
    }

    void detachAsioSettingsMenu(HWND editorHwnd)
    {
        if (editorHwnd != nullptr && IsWindow(editorHwnd) != 0)
        {
            RemovePropW(editorHwnd, audioSettingsProperty);
            RemoveWindowSubclass(editorHwnd, &editorMenuSubclassProc, kEditorSubclassId);
        }
        gEditorOpenSettingsCallback = nullptr;
    }
} // namespace soundor::vst3host
