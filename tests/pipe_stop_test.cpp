// Regression tests for the freeze reported with auto-record in League of
// Legends. ffmpeg launched so slowly under load (35 s) that the video pipe gave
// up waiting and closed; ffmpeg then failed to open it and exited before ever
// opening the audio pipes; and stopping an AudioCapture whose pipe nobody had
// opened blocked forever inside ConnectNamedPipe, hanging the UI thread.
//
// Each test runs on a worker with a deadline, so a regression reports HUNG and
// a non-zero exit instead of hanging the test run itself.
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <future>
#include <string>
#include <thread>

#include "app/settings.h"
#include "capture/audio_capture.h"
#include "capture/game_watch.h"
#include "capture/video_capture.h"
#include "platform/log.h"
#include "platform/subprocess.h"

namespace {

using clock_type = std::chrono::steady_clock;

// Runs `body` on its own thread and gives up waiting after `deadline_ms`. A hung
// body is deliberately leaked: the process exits right after with the verdict.
bool within(const char* name, int deadline_ms, std::function<bool()> body) {
    auto task   = std::packaged_task<bool()>(std::move(body));
    auto result = task.get_future();
    std::thread(std::move(task)).detach();
    const auto t0 = clock_type::now();
    if (result.wait_for(std::chrono::milliseconds(deadline_ms)) != std::future_status::ready) {
        printf("HUNG  %-42s still running after %d ms\n", name, deadline_ms);
        return false;
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        clock_type::now() - t0).count();
    const bool ok = result.get();
    printf("%s  %-42s %lld ms\n", ok ? "PASS" : "FAIL", name, (long long)ms);
    return ok;
}

std::wstring pipe_name(const wchar_t* tag) {
    return L"\\\\.\\pipe\\oc_test_" + std::wstring(tag) + L"_" +
           std::to_wstring(GetCurrentProcessId());
}

// Opens the pipe the way ffmpeg does: as a file. True if it exists right now.
bool open_as_client(const std::wstring& name) {
    HANDLE h = CreateFileW(name.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

} // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    oc::log_init(oc::app_root());

    bool all = true;

    // The freeze itself: nobody ever opens the audio pipe, and stop() must still
    // return. Before the fix this never returned.
    all &= within("audio: stop with no client attached", 5000, [] {
        oc::AudioCapture cap;
        if (!cap.start(pipe_name(L"audio_stop"), {}, true)) {
            printf("      (audio start failed: %s)\n", cap.error().c_str());
            return false;
        }
        Sleep(300);   // let the capture thread reach ConnectNamedPipe
        cap.stop();
        return true;
    });

    // The pipe must exist by the time start() returns, because the recorder
    // launches ffmpeg immediately afterwards. It used to be created on the
    // capture thread, racing the launch.
    all &= within("audio: pipe exists when start() returns", 5000, [] {
        const auto name = pipe_name(L"audio_ready");
        oc::AudioCapture cap;
        if (!cap.start(name, {}, true)) return false;
        const bool exists = open_as_client(name);
        cap.stop();
        return exists;
    });

    all &= within("video: pipe exists when start() returns", 10000, [] {
        const auto name = pipe_name(L"video_ready");
        oc::VideoCapture cap;
        oc::VideoCapture::Config cfg;
        cfg.width = 640; cfg.height = 360; cfg.framerate = 30;
        if (!cap.start(name, cfg)) {
            printf("      (video start failed: %s)\n", cap.error().c_str());
            return false;
        }
        const bool exists = open_as_client(name);
        cap.stop();
        return exists;
    });

    // The trigger: ffmpeg took 35 s to launch under load, and the video pipe was
    // gone by the time it looked. A slow client must still find the pipe.
    all &= within("video: pipe still there after 17 s", 30000, [] {
        const auto name = pipe_name(L"video_slow");
        oc::VideoCapture cap;
        oc::VideoCapture::Config cfg;
        cfg.width = 640; cfg.height = 360; cfg.framerate = 30;
        if (!cap.start(name, cfg)) return false;
        Sleep(17000);   // past the old 15 s give-up
        const bool exists = open_as_client(name);
        cap.stop();
        return exists;
    });

    // The 18 Nov crash: game detection reads the name of every process, and
    // path::string() threw, uncaught, on one of them. Measured on the dev
    // machine, CJK and Cyrillic names convert without complaint but an emoji
    // (a surrogate pair) throws, so the emoji case is the one that reproduces
    // it. The Korean case checks that a non-ASCII game can actually be matched.
    // Each runs a harmless system program under that name and sweeps.
    auto game_watch_case = [](const wchar_t* base) {
        wchar_t sys[MAX_PATH]{}, tmp[MAX_PATH]{};
        GetSystemDirectoryW(sys, MAX_PATH);
        GetTempPathW(MAX_PATH, tmp);
        const std::wstring exe = std::wstring(tmp) + base + L".exe";
        if (!CopyFileW((std::wstring(sys) + L"\\ping.exe").c_str(), exe.c_str(), FALSE)) {
            printf("      (could not stage the test process)\n");
            return false;
        }
        std::wstring cmd = L"\"" + exe + L"\" -n 30 127.0.0.1";
        STARTUPINFOW si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                            nullptr, nullptr, &si, &pi)) {
            DeleteFileW(exe.c_str());
            return false;
        }
        Sleep(300);

        bool matched = false, threw = false;
        try {
            oc::GameWatch gw;
            // The watchlist holds names as UTF-8, the way settings.json stores them.
            gw.set_watchlist({oc::to_utf8(base)});
            matched = gw.poll(false) == oc::GameWatch::Event::Started;
        } catch (const std::exception& e) {
            printf("      (threw: %s)\n", e.what());
            threw = true;
        }
        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 5000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        DeleteFileW(exe.c_str());
        if (!threw && !matched) printf("      (survived, but did not match the name)\n");
        return !threw && matched;
    };
    all &= within("game watch: emoji in a process name", 20000,
                  [&] { return game_watch_case(L"game\U0001F3AE"); });
    all &= within("game watch: Korean process name matches", 20000,
                  [&] { return game_watch_case(L"오트라이스"); });

    // A freeze leaves no crash dump, so the watchdog writes one itself. Check the
    // writer produces a real minidump that includes a thread blocked elsewhere,
    // which is what a hung UI thread looks like from the watchdog's side.
    all &= within("hang dump: valid, includes a blocked thread", 30000, [] {
        std::atomic<bool> release{false};
        std::thread blocked([&] { while (!release) Sleep(10); });
        Sleep(50);
        const auto path = oc::write_hang_dump();
        release = true;
        blocked.join();
        FILE* f = _wfopen(path.c_str(), L"rb");
        if (!f) { printf("      (no file at %s)\n", path.string().c_str()); return false; }
        char sig[4]{};
        const bool ok = fread(sig, 1, 4, f) == 4 && memcmp(sig, "MDMP", 4) == 0;
        fseek(f, 0, SEEK_END);
        const long size = ftell(f);
        fclose(f);
        printf("      (%s, %ld KB)\n", path.filename().string().c_str(), size / 1024);
        _wremove(path.c_str());
        return ok && size > 64 * 1024;
    });

    printf("\n%s\n", all ? "ALL PASSED" : "FAILURES");
    // Exit hard: a hung test's thread is still alive, and returning from main
    // would wait on it.
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), all ? 0 : 1);
    return all ? 0 : 1;
}
