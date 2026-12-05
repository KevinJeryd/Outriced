#pragma once
#include <filesystem>

namespace oc {

// Starting Outriced when Windows signs in, through the per-user Run key. No
// administrator rights are needed, and the entry shows in Task Manager's
// Startup tab like any other app, where it can be turned off too.
//
// The registry is the only record of this setting. Nothing is stored in
// settings.json, so a change made in Task Manager is reflected here rather than
// overwritten by a stale copy.
struct AutostartState {
    // Registered, not disabled in Task Manager, and pointing at this exe.
    bool enabled = false;
    // Registered for a different copy of Outriced. The app is portable, so a
    // moved folder or a second copy leaves an entry pointing elsewhere.
    bool other_copy = false;
    std::filesystem::path registered;   // what the entry points at, if anything
};

AutostartState autostart_state();

// Registers this exe to start with Windows, launched with --background so it
// goes straight to the tray, or removes the entry. Enabling also clears a
// "disabled" mark left by Task Manager, since ticking the box is an explicit
// request for it to run. Returns false if the registry could not be written.
bool set_autostart(bool on);

// The argument the Run entry passes. When present the window stays hidden and
// Outriced sits in the tray, so signing in does not open a window.
inline constexpr wchar_t kBackgroundArg[] = L"--background";

} // namespace oc
