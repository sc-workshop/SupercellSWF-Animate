#include "ProgressUI.h"

#include "Module/Localization.h"
#include "Module/Module.h"
#include "Progress/ProgressBackend.h"
#include "animate/core/common/FCMPluginInterface.h"
#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <fmt/format.h>
#include <string>
#include <utility>

namespace sc::Adobe {
    namespace {
        const ImVec4 ACCENT = ImVec4(0.08f, 0.45f, 0.90f, 1.00f);
        const ImVec4 TEXT = ImVec4(0.86f, 0.86f, 0.86f, 1.00f);
        const ImVec4 MUTED = ImVec4(0.58f, 0.58f, 0.58f, 1.00f);
        const ImVec4 ERROR = ImVec4(0.95f, 0.40f, 0.40f, 1.00f);

        // Built-in ImGui ranges repeat ASCII. Drop it from merged fallback fonts so the
        // primary font keeps its Latin, Cyrillic and Greek glyphs.
        ImVector<ImWchar> NonLatinRanges(const ImWchar* ranges) {
            ImVector<ImWchar> result;
            for (const ImWchar* range = ranges; range[0] != 0; range += 2) {
                const ImWchar begin = std::max<ImWchar>(range[0], 0x0250);
                const ImWchar end = range[1];
                if (begin <= end) {
                    result.push_back(begin);
                    result.push_back(end);
                }
            }
            result.push_back(0);
            return result;
        }

        void SetupFont() {
            ImGuiIO& io = ImGui::GetIO();
            io.Fonts->Clear();
            constexpr float FontSize = 18.f;

            ImFontGlyphRangesBuilder primaryBuilder;
            primaryBuilder.AddRanges(io.Fonts->GetGlyphRangesDefault());
            primaryBuilder.AddRanges(io.Fonts->GetGlyphRangesCyrillic());
            primaryBuilder.AddRanges(io.Fonts->GetGlyphRangesGreek());
            ImVector<ImWchar> primaryRanges;
            primaryBuilder.BuildRanges(&primaryRanges);

#if defined(_WIN32)
            const char* primaryCandidates[] = {"C:/Windows/Fonts/segoeui.ttf",
                                               "C:/Windows/Fonts/segoeuib.ttf",
                                               "C:/Windows/Fonts/arial.ttf"};

            struct FallbackFont {
                const char* path;
                const ImWchar* ranges;
            };
            const FallbackFont fallbackCandidates[] =
                {{"C:/Windows/Fonts/msyh.ttc", io.Fonts->GetGlyphRangesChineseFull()},
                 {"C:/Windows/Fonts/simhei.ttf", io.Fonts->GetGlyphRangesChineseFull()},
                 {"C:/Windows/Fonts/malgun.ttf", io.Fonts->GetGlyphRangesKorean()},
                 {"C:/Windows/Fonts/yugothic.ttf", io.Fonts->GetGlyphRangesJapanese()},
                 {"C:/Windows/Fonts/meiryo.ttc", io.Fonts->GetGlyphRangesJapanese()}};
#else
            const char* primaryCandidates[] = {"/System/Library/Fonts/SFNS.ttf",
                                               "/System/Library/Fonts/Helvetica.ttc",
                                               "/System/Library/Fonts/Arial.ttf"};

            struct FallbackFont {
                const char* path;
                const ImWchar* ranges;
            };
            const FallbackFont fallbackCandidates[] =
                {{"/System/Library/Fonts/PingFang.ttc", io.Fonts->GetGlyphRangesChineseFull()},
                 {"/System/Library/Fonts/Hiragino Sans GB.ttc", io.Fonts->GetGlyphRangesChineseSimplifiedCommon()},
                 {"/System/Library/Fonts/AppleSDGothicNeo.ttc", io.Fonts->GetGlyphRangesKorean()},
                 {"/System/Library/Fonts/Hiragino Sans.ttc", io.Fonts->GetGlyphRangesJapanese()}};
#endif

            bool addedPrimary = false;
            for (const char* path : primaryCandidates) {
                if (!fs::exists(path))
                    continue;

                io.Fonts->AddFontFromFileTTF(path, FontSize, nullptr, primaryRanges.Data);
                addedPrimary = true;
                break;
            }

            if (!addedPrimary) {
                ImFontConfig config;
                config.SizePixels = FontSize;
                io.Fonts->AddFontDefault(&config);
                return;
            }

            for (const FallbackFont& fallback : fallbackCandidates) {
                if (!fs::exists(fallback.path))
                    continue;

                ImFontConfig config;
                config.MergeMode = true;
                config.PixelSnapH = true;

                const ImVector<ImWchar> ranges = NonLatinRanges(fallback.ranges);
                io.Fonts->AddFontFromFileTTF(fallback.path, FontSize, &config, ranges.Data);
            }
        }

        /// @brief Dark, compact palette matching Adobe Animate panels
        void ApplyAdobeStyle() {
            ImGuiStyle& style = ImGui::GetStyle();
            style.WindowPadding = ImVec2(28.0f, 24.0f);
            style.FramePadding = ImVec2(10.0f, 8.0f);
            style.ItemSpacing = ImVec2(12.0f, 10.0f);
            style.ItemInnerSpacing = ImVec2(10.0f, 6.0f);
            style.WindowRounding = 6.0f;
            style.FrameRounding = 4.0f;
            style.ScrollbarRounding = 3.0f;
            style.GrabRounding = 2.0f;
            style.WindowBorderSize = 1.0f;
            style.ChildBorderSize = 1.0f;
            style.PopupBorderSize = 1.0f;
            style.FrameBorderSize = 1.0f;

            ImVec4* colors = style.Colors;
            colors[ImGuiCol_WindowBg] = ImVec4(0.16f, 0.16f, 0.16f, 1.00f);
            colors[ImGuiCol_ChildBg] = ImVec4(0.16f, 0.16f, 0.16f, 1.00f);
            colors[ImGuiCol_PopupBg] = ImVec4(0.13f, 0.13f, 0.13f, 1.00f);
            colors[ImGuiCol_Border] = ImVec4(0.09f, 0.09f, 0.09f, 1.00f);
            colors[ImGuiCol_BorderShadow] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
            colors[ImGuiCol_FrameBg] = ImVec4(0.11f, 0.11f, 0.11f, 1.00f);
            colors[ImGuiCol_FrameBgHovered] = ImVec4(0.26f, 0.26f, 0.26f, 1.00f);
            colors[ImGuiCol_FrameBgActive] = ImVec4(0.30f, 0.30f, 0.30f, 1.00f);
            colors[ImGuiCol_Button] = ACCENT;
            colors[ImGuiCol_ButtonHovered] = ImVec4(0.13f, 0.51f, 0.94f, 1.00f);
            colors[ImGuiCol_ButtonActive] = ImVec4(0.06f, 0.36f, 0.76f, 1.00f);
            colors[ImGuiCol_Text] = TEXT;
            colors[ImGuiCol_TextDisabled] = MUTED;
            colors[ImGuiCol_TextSelectedBg] = ImVec4(0.08f, 0.45f, 0.90f, 0.35f);
            colors[ImGuiCol_PlotHistogram] = ACCENT;
            colors[ImGuiCol_Separator] = ImVec4(0.09f, 0.09f, 0.09f, 1.00f);
        }

        std::string FormatTime(double seconds) {
            if (seconds < 0.0)
                seconds = 0.0;
            int total = (int) seconds;
            int minutes = total / 60;
            int rest = total % 60;
            return fmt::format("{:02d}:{:02d}", minutes, rest);
        }

        const char* PhaseTID(ExportPhase phase) {
            switch (phase) {
                case ExportPhase::Preparing:
                    return "TID_PHASE_PREPARING";
                case ExportPhase::LoadingDocuments:
                    return "TID_PHASE_DOCUMENTS";
                case ExportPhase::ExternalFile:
                    return "TID_PHASE_EXTERNAL";
                case ExportPhase::Extracting:
                    return "TID_PHASE_EXTRACTING";
                case ExportPhase::Committing:
                    return "TID_PHASE_COMMITTING";
                case ExportPhase::TextureDecode:
                    return "TID_PHASE_TEXTURE_DECODE";
                case ExportPhase::Atlas:
                    return "TID_PHASE_ATLAS";
                case ExportPhase::TextureEncode:
                    return "TID_PHASE_TEXTURE_ENCODE";
                case ExportPhase::Saving:
                    return "TID_PHASE_SAVING";
                case ExportPhase::Done:
                    return "TID_PHASE_DONE";
                case ExportPhase::Failed:
                    return "TID_PHASE_FAILED";
                case ExportPhase::Cancelled:
                    return "TID_PHASE_CANCELLED";
                default:
                    return "TID_PHASE_PREPARING";
            }
        }

        void DrawProgress(const ProgressUIConfig& config, bool& dismissed) {
            ExportProgress* progress = config.progress;
            const ProgressSnapshot snapshot = progress->Snapshot();

            auto tr = [&](const char* tid, auto&&... args) -> std::string {
                if (config.locale)
                    return config.locale->GetU8String(tid, std::forward<decltype(args)>(args)...);
                return fmt::format(fmt::runtime(std::string(tid)), std::forward<decltype(args)>(args)...);
            };

            ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize, ImGuiCond_Always);

            constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                               ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings |
                                               ImGuiWindowFlags_NoFocusOnAppearing;

            if (!ImGui::Begin("##PublishProgress", nullptr, flags)) {
                ImGui::End();
                return;
            }

            std::string title = snapshot.documentName.empty()
                                    ? tr("TID_PROGRESS_WINDOW_TITLE")
                                    : tr("TID_PROGRESS_WINDOW_DOCUMENT", snapshot.documentName);

            ImGui::TextColored(ACCENT, "%s", title.c_str());
            ImGui::Separator();

            if (snapshot.outcome == ExportOutcome::Failure) {
                ImGui::TextColored(ERROR, "%s", tr("TID_PHASE_FAILED").c_str());
                ImGui::TextWrapped("%s", snapshot.error.c_str());
            } else {
                std::string phase = tr(PhaseTID(snapshot.phase));
                if (snapshot.cancelling && snapshot.outcome == ExportOutcome::None)
                    phase += "  -  " + tr("TID_PROGRESS_CANCELLING");
                ImGui::TextColored(ACCENT, "%s", phase.c_str());

                if (!snapshot.detail.empty())
                    ImGui::TextUnformatted(snapshot.detail.c_str());
                if (!snapshot.subdetail.empty())
                    ImGui::TextColored(MUTED, "%s", snapshot.subdetail.c_str());

                ImGui::Spacing();
                ImGui::Spacing();

                std::string overlay;
                if (snapshot.total > 0)
                    overlay = fmt::format("{}/{}", std::min(snapshot.done, snapshot.total), snapshot.total);

                float fraction =
                    snapshot.total > 0 ? std::min(1.0f, (float) snapshot.done / (float) snapshot.total) : -1.0f;
                constexpr float BAR_INSET = 12.0f;
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + BAR_INSET);
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 9.0f));
                ImGui::ProgressBar(fraction,
                                   ImVec2(-2.0f * BAR_INSET, 0.0f),
                                   overlay.empty() ? nullptr : overlay.c_str());
                ImGui::PopStyleVar();
                ImGui::Spacing();

                if (snapshot.documentCount > 1) {
                    ImGui::TextColored(MUTED,
                                       "%s",
                                       tr("TID_PROGRESS_DOCUMENT",
                                          std::min(snapshot.document + 1, snapshot.documentCount),
                                          snapshot.documentCount)
                                           .c_str());
                }
            }

            double eta = -1.0;
            if (snapshot.total > 0 && snapshot.done > 0 && snapshot.done < snapshot.total)
                eta = snapshot.elapsedSeconds / (double) snapshot.done * (double) (snapshot.total - snapshot.done);

            std::string stats =
                tr("TID_PROGRESS_STATS", FormatTime(snapshot.elapsedSeconds), eta >= 0.0 ? FormatTime(eta) : "--:--");
            ImGui::TextColored(MUTED, "%s", stats.c_str());

            const float buttonHeight = ImGui::GetFrameHeight();
            const float footerTop = ImGui::GetWindowHeight() - ImGui::GetStyle().WindowPadding.y - buttonHeight;
            const float currentY = ImGui::GetCursorPosY();
            if (footerTop > currentY)
                ImGui::Dummy(ImVec2(0.0f, footerTop - currentY));

            std::string buttonLabel =
                snapshot.outcome == ExportOutcome::Failure ? tr("TID_PROGRESS_CLOSE") : tr("TID_PROGRESS_CANCEL");
            bool disableButton = snapshot.outcome != ExportOutcome::None ? snapshot.outcome != ExportOutcome::Failure
                                                                         : snapshot.cancelling;
            if (disableButton)
                ImGui::BeginDisabled();
            if (ImGui::Button(buttonLabel.c_str(), ImVec2(130.0f, 0.0f))) {
                if (snapshot.outcome == ExportOutcome::Failure)
                    dismissed = true;
                else
                    progress->RequestCancel();
            }
            if (disableButton)
                ImGui::EndDisabled();

            ImGui::End();
        }
    }

    bool RunProgressUI(const ProgressUIConfig& config) {
        if (!config.progress)
            return false;

        // A previous publish may have unwound before the backend was shut down. Drop any
        // stale context before creating a fresh one; concurrent publishes are rejected by
        // SCPublisher::Publish, so an existing context here is never a live dialog.
        if (ImGui::GetCurrentContext())
            ImGui::DestroyContext();

        struct ContextGuard {
            ~ContextGuard() {
                if (ImGui::GetCurrentContext())
                    ImGui::DestroyContext();
            }
        };
        ContextGuard contextGuard;

        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.DisplaySize = ImVec2(PROGRESS_WINDOW_WIDTH, PROGRESS_WINDOW_HEIGHT);
        SetupFont();
        ApplyAdobeStyle();

        std::string title =
            config.locale ? config.locale->GetU8String("TID_PROGRESS_WINDOW_TITLE") : std::string("Publishing");
        auto backend = CreateProgressBackend();
        if (!backend || !backend->Create(title.c_str(), config.progress))
            return false;

        bool dismissed = false;
        auto lastFrame = std::chrono::steady_clock::now();
        while (backend->IsOpen()) {
            // This modal loop runs on the thread Animate used for IPublisher::Publish. Graphic
            // playback reads must happen here, so poll messages and drain host tasks without
            // waiting for a rendered frame; rendering is still capped at ~60 fps.
            backend->PollEvents();
            FCM::PluginModule::Instance().PumpHostThreadTasks(std::chrono::milliseconds(1));

            ProgressSnapshot snapshot = config.progress->Snapshot();
            if (snapshot.outcome == ExportOutcome::Failure) {
                if (dismissed)
                    break;
            } else if (config.progress->IsFinished()) {
                break;
            }

            const auto now = std::chrono::steady_clock::now();
            if (now - lastFrame < std::chrono::milliseconds(16))
                continue;
            lastFrame = now;

            backend->BeginFrame();
            DrawProgress(config, dismissed);
            backend->EndFrame();

            if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                if (snapshot.outcome == ExportOutcome::Failure)
                    dismissed = true;
                else if (!config.progress->IsFinished())
                    config.progress->RequestCancel();
            }
        }

        return true;
    }
}
