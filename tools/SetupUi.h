#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <functional>
#include <string>

namespace crmsetup
{
struct SetupUiResult
{
    bool accepted = false;
    bool allUsers = false;
    bool applyThumbLut = false;
    bool applyVideoLut = false;
    bool thumbnailsOnly = false;
    bool forUninstall = false;
};

struct ProgressReporter
{
    HWND hwnd = nullptr;
    UINT msgId = 0;

    void Report(int percent, const std::wstring& statusText) const;
};

struct SetupWizardParams
{
    HINSTANCE hInstance = nullptr;
    bool currentlyElevated = false;
    bool initialAllUsers = false;
    bool initialThumbLut = false;
    bool initialVideoLut = false;
    bool initialThumbnailsOnly = false;
    bool autoStart = false;
    bool startInUninstallMode = false;

    bool hasUserInstall = false;
    bool hasSystemInstall = false;
    std::wstring installedBadgeText;

    std::wstring userDir;
    std::wstring adminDir;
    std::wstring uninstallScopeSummary;
    std::wstring versionStr;
    std::wstring archStr;

    std::function<bool(bool allUsers)> installNeedsElevationFn;
    std::function<void(
        bool allUsers,
        bool applyThumbLut,
        bool applyVideoLut,
        bool thumbnailsOnly,
        const ProgressReporter& progress,
        bool& outSuccess,
        std::wstring& outSummaryTitle,
        std::wstring& outSummaryBody)> installWorkerFn;

    std::function<bool(bool removeAllUsers)> uninstallNeedsElevationFn;
    std::function<void(
        bool removeAllUsers,
        const ProgressReporter& progress,
        bool& outSuccess,
        std::wstring& outSummaryTitle,
        std::wstring& outSummaryBody)> uninstallWorkerFn;
};

/**
 * Runs the unified native Windows Setup window with context-aware Maintenance Mode:
 * - Fresh PC: Scope cards + optional Viewing-LUT toggle + Install.
 * - Existing installation detected: shows installed status, "Repair / Update" when targeting
 *   an existing scope, and a "Uninstall" action in the footer that transitions in-place
 *   into the uninstall view (with Per-User vs All-Users choice when both exist).
 */
int RunSetupWizardWindow(const SetupWizardParams& params, SetupUiResult& outChoice);

/**
 * Runs the standalone native Windows Uninstall window (confirmation/scope -> progress -> completion/error).
 */
int RunUninstallWizardWindow(
    HINSTANCE hInstance,
    bool currentlyElevated,
    bool hasUserInstall,
    bool hasSystemInstall,
    bool initialAllUsers,
    bool autoStartUninstall,
    const std::wstring& userDir,
    const std::wstring& adminDir,
    const std::wstring& scopeSummary,
    const std::wstring& versionStr,
    const std::wstring& archStr,
    const std::function<bool(bool removeAllUsers)>& needsElevationFn,
    const std::function<void(
        bool removeAllUsers,
        const ProgressReporter& progress,
        bool& outSuccess,
        std::wstring& outSummaryTitle,
        std::wstring& outSummaryBody)>& uninstallWorkerFn,
    bool& outConfirmedElevationNeeded,
    bool& outRemoveAllUsers);
} // namespace crmsetup
