#pragma once
// Child processes with pipes, for running the user's FFmpeg (ffmpeg, ffprobe) found on PATH.
// Video frames stream through stdout (decoding) or stdin (encoding); stderr is collected in the
// background so FFmpeg never blocks on a full pipe, and its last lines explain a failure.
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace proc {

class Process {
public:
    struct Options {
        bool pipeStdin = false;
        bool pipeStdout = true;
    };
    Process();
    ~Process();  // kills the process if it is still running
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    // args[0] is looked up on PATH. False (with error()) if it couldn't start.
    bool start(const std::vector<std::string>& args, Options o);
    bool start(const std::vector<std::string>& args) { return start(args, Options()); }
    bool running() const;

    // Reads up to n bytes from stdout; 0 at the end of the stream.
    size_t read(void* buf, size_t n);
    // Reads exactly n bytes; false if the stream ended first.
    bool readFull(void* buf, size_t n);
    // Writes all n bytes to stdin; false if the process stopped reading (it exited).
    bool write(const void* buf, size_t n);
    // Closes stdin, so the process sees the end of its input (an encoder then finishes the file).
    void closeStdin();

    // Waits for the process to exit and returns its exit code (-1 if it was killed or never ran).
    int wait();
    void kill();

    // Why start() failed, or the last lines the process wrote to stderr.
    std::string error() const;

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

// Runs a command to completion and collects its stdout. Returns the exit code (-1 if it couldn't
// start); err receives stderr's tail or why it didn't start.
int run(const std::vector<std::string>& args, std::string& out, std::string* err = nullptr);

// Whether a program is on PATH (cached per name for the session).
bool onPath(const std::string& program);

}  // namespace proc
