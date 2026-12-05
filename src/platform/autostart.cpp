#include "platform/autostart.h"

#include <windows.h>

#include <string>
#include <vector>

#pragma comment(lib, "advapi32.lib")

namespace oc {
namespace {

constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
// Where Task Manager records an entry being switched off. The Run value stays
// put; this one marks it disabled.
constexpr wchar_t kApprovedKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
constexpr wchar_t kValueName[] = L"Outriced";

std::filesystem::path this_exe() {
    std::vector<wchar_t> buf(MAX_PATH);
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), (DWORD)buf.size());
        if (n == 0) return {};
        if (n < buf.size()) return std::filesystem::path(std::wstring(buf.data(), n));
        buf.resize(buf.size() * 2);
    }
}

// The exe path out of a command line like `"C:\x\outriced.exe" --background`.
std::filesystem::path exe_from_command(const std::wstring& cmd) {
    if (cmd.empty()) return {};
    if (cmd[0] == L'"') {
        const auto end = cmd.find(L'"', 1);
        return std::filesystem::path(cmd.substr(1, end == std::wstring::npos ? std::wstring::npos
                                                                             : end - 1));
    }
    const auto space = cmd.find(L' ');
    return std::filesystem::path(cmd.substr(0, space));
}

bool same_file(const std::filesystem::path& a, const std::filesystem::path& b) {
    std::error_code ec;
    if (a.empty() || b.empty()) return false;
    const bool eq = std::filesystem::equivalent(a, b, ec);
    if (!ec) return eq;
    // One of them no longer exists: fall back to comparing the text.
    return _wcsicmp(a.c_str(), b.c_str()) == 0;
}

std::wstring read_run_value() {
    DWORD type = 0, size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kValueName, RRF_RT_REG_SZ, &type,
                     nullptr, &size) != ERROR_SUCCESS || size == 0)
        return {};
    std::wstring s(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kValueName, RRF_RT_REG_SZ, &type,
                     s.data(), &size) != ERROR_SUCCESS)
        return {};
    s.resize(wcsnlen(s.c_str(), s.size()));
    return s;
}

// Task Manager stores a 12-byte value whose first byte is even when the entry
// is allowed to run and odd when it has been switched off. No value at all means
// it was never touched, which counts as allowed.
bool disabled_in_task_manager() {
    BYTE data[16]{};
    DWORD size = sizeof(data);
    if (RegGetValueW(HKEY_CURRENT_USER, kApprovedKey, kValueName, RRF_RT_REG_BINARY,
                     nullptr, data, &size) != ERROR_SUCCESS || size == 0)
        return false;
    return (data[0] & 1) != 0;
}

void clear_task_manager_mark() {
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kApprovedKey, 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
        RegDeleteValueW(k, kValueName);
        RegCloseKey(k);
    }
}

} // namespace

AutostartState autostart_state() {
    AutostartState st;
    const std::wstring cmd = read_run_value();
    if (cmd.empty()) return st;
    st.registered = exe_from_command(cmd);
    const bool ours = same_file(st.registered, this_exe());
    st.enabled    = ours && !disabled_in_task_manager();
    st.other_copy = !ours;
    return st;
}

bool set_autostart(bool on) {
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr,
                        &k, nullptr) != ERROR_SUCCESS)
        return false;

    LSTATUS rc;
    if (on) {
        // Quoted, because the install path may contain spaces.
        const std::wstring cmd = L"\"" + this_exe().wstring() + L"\" " + kBackgroundArg;
        rc = RegSetValueExW(k, kValueName, 0, REG_SZ, (const BYTE*)cmd.c_str(),
                            (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        rc = RegDeleteValueW(k, kValueName);
        if (rc == ERROR_FILE_NOT_FOUND) rc = ERROR_SUCCESS;   // already off
    }
    RegCloseKey(k);

    // Either way the Task Manager mark goes: enabling means the user wants it
    // to run, and disabling removes our entry entirely, mark included.
    if (rc == ERROR_SUCCESS) clear_task_manager_mark();
    return rc == ERROR_SUCCESS;
}

} // namespace oc
