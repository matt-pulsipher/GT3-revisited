#pragma once

// The device test's process (render/device_test.h): the game starts a copy of itself that runs the test and exits, so
// a driver that crashes, hangs or loses the GPU on some setting takes only the copy down. Desktop: this program again,
// with the test's arguments. Android: GT3Activity.startDeviceTest, an activity in a process of its own
// (android:process=":devicetest"), with the arguments in its intent. iOS has no second process: start fails there.

#include <optional>
#include <string>
#include <vector>

struct SDL_Process;

namespace gt3r::platform {

// This program's file, to start a copy; empty where there is none to start (phones).
std::string own_executable_path();

// The test can run in a process of its own here (not on iOS).
bool device_test_available();

class DeviceTestProcess {
public:
    DeviceTestProcess() = default;
    DeviceTestProcess(const DeviceTestProcess&) = delete;
    DeviceTestProcess& operator=(const DeviceTestProcess&) = delete;
    ~DeviceTestProcess(); // a copy still running is ended

    // Starts the copy with these arguments (after the program's name). False when it cannot start.
    bool start(const std::vector<std::string>& args);
    // nullopt while the copy runs; once it has ended, its exit code (-1: unknown, killed or crashed). Android reports
    // 0 for any end: the result file tells what happened.
    std::optional<int> poll();
    // Ends a copy that stopped answering.
    void kill();
    bool started() const { return started_; }

private:
    SDL_Process* process_ = nullptr;
    bool started_ = false;
    std::optional<int> ended_;
};

} // namespace gt3r::platform
