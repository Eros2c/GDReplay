#include "../Encoder.hpp"

#if defined(GEODE_IS_WINDOWS) || defined(GEODE_IS_MACOS)

#include <Geode/utils/string.hpp>
#include <vector>

#ifdef GEODE_IS_WINDOWS
    #define NOMINMAX
    #include <Windows.h>
#else
    #include <crt_externs.h>
    #include <csignal>
    #include <fcntl.h>
    #include <spawn.h>
    #include <sys/wait.h>
    #include <unistd.h>
#endif

using namespace geode::prelude;
namespace fs = std::filesystem;

namespace {

#ifdef GEODE_IS_WINDOWS
    using ProcHandle = HANDLE;
    using PipeHandle = HANDLE;
    constexpr ProcHandle kNoProc = nullptr;
    constexpr PipeHandle kNoPipe = nullptr;

    std::string quote(std::string const& s) { return "\"" + s + "\""; }

    // Starts a hidden process. stdout/stderr go to `log`. Optionally returns a pipe for its stdin.
    bool spawn(std::string const& cmd, bool wantStdin, fs::path const& log, ProcHandle& proc, PipeHandle& in) {
        SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
        HANDLE rd = nullptr, wr = nullptr;
        if (wantStdin) {
            if (!CreatePipe(&rd, &wr, &sa, 1 << 22)) return false;
            SetHandleInformation(wr, HANDLE_FLAG_INHERIT, 0); // the child must not inherit the write end
        }
        HANDLE hLog = CreateFileW(
            log.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr
        );

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = rd;
        si.hStdOutput = hLog;
        si.hStdError = hLog;

        auto wide = geode::utils::string::utf8ToWide(cmd);
        std::vector<wchar_t> buf(wide.begin(), wide.end());
        buf.push_back(0);

        PROCESS_INFORMATION pi{};
        BOOL ok = CreateProcessW(
            nullptr, buf.data(), nullptr, nullptr, TRUE,
            CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi
        );
        if (rd) CloseHandle(rd);
        if (hLog != INVALID_HANDLE_VALUE) CloseHandle(hLog);
        if (!ok) {
            if (wr) CloseHandle(wr);
            return false;
        }
        CloseHandle(pi.hThread);
        proc = pi.hProcess;
        in = wr;
        return true;
    }

    bool writeAll(PipeHandle h, uint8_t const* data, size_t size) {
        size_t off = 0;
        while (off < size) {
            DWORD written = 0;
            DWORD chunk = static_cast<DWORD>((std::min)(size - off, size_t(1) << 20));
            if (!WriteFile(h, data + off, chunk, &written, nullptr) || written == 0) return false;
            off += written;
        }
        return true;
    }

    void closePipe(PipeHandle h) { if (h) CloseHandle(h); }

    int waitProc(ProcHandle p, bool kill) {
        if (kill) TerminateProcess(p, 1);
        WaitForSingleObject(p, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(p, &code);
        CloseHandle(p);
        return static_cast<int>(code);
    }
#else
    using ProcHandle = pid_t;
    using PipeHandle = int;
    constexpr ProcHandle kNoProc = -1;
    constexpr PipeHandle kNoPipe = -1;

    // Single-quote for /bin/sh.
    std::string quote(std::string const& s) {
        std::string out = "'";
        for (char c : s) {
            if (c == '\'') out += "'\\''";
            else out += c;
        }
        return out + "'";
    }

    bool spawn(std::string const& cmd, bool wantStdin, fs::path const& log, ProcHandle& proc, PipeHandle& in) {
        signal(SIGPIPE, SIG_IGN); // a dead ffmpeg must not kill the game

        int fds[2] = { -1, -1 };
        if (wantStdin && pipe(fds) != 0) return false;

        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        if (wantStdin) {
            posix_spawn_file_actions_adddup2(&fa, fds[0], 0);
            posix_spawn_file_actions_addclose(&fa, fds[0]);
            posix_spawn_file_actions_addclose(&fa, fds[1]);
        } else {
            posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
        }
        posix_spawn_file_actions_addopen(&fa, 1, log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        posix_spawn_file_actions_adddup2(&fa, 1, 2);

        // GUI apps don't inherit the shell PATH, so add the usual Homebrew locations.
        std::string full = "export PATH=\"$PATH:/opt/homebrew/bin:/usr/local/bin:/opt/local/bin\"; " + cmd;
        std::vector<char> cmdBuf(full.begin(), full.end());
        cmdBuf.push_back(0);
        char sh[] = "/bin/sh";
        char dashC[] = "-c";
        char* argv[] = { sh, dashC, cmdBuf.data(), nullptr };

        pid_t pid = -1;
        int rc = posix_spawn(&pid, "/bin/sh", &fa, nullptr, argv, *_NSGetEnviron());
        posix_spawn_file_actions_destroy(&fa);

        if (wantStdin) close(fds[0]);
        if (rc != 0) {
            if (wantStdin) close(fds[1]);
            return false;
        }
        proc = pid;
        in = wantStdin ? fds[1] : -1;
        return true;
    }

    bool writeAll(PipeHandle fd, uint8_t const* data, size_t size) {
        size_t off = 0;
        while (off < size) {
            ssize_t n = ::write(fd, data + off, size - off);
            if (n <= 0) return false;
            off += static_cast<size_t>(n);
        }
        return true;
    }

    void closePipe(PipeHandle fd) { if (fd >= 0) close(fd); }

    int waitProc(ProcHandle p, bool kill) {
        if (kill) ::kill(p, SIGTERM);
        int st = 0;
        waitpid(p, &st, 0);
        return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
    }
#endif

    std::string q(fs::path const& p) { return quote(geode::utils::string::pathToString(p)); }

    class FfmpegEncoder : public Encoder {
        EncoderConfig m_cfg;
        std::string m_ff;
        fs::path m_tmp;
        ProcHandle m_proc = kNoProc;
        PipeHandle m_in = kNoPipe;
        int m_frames = 0;

    public:
        bool begin(EncoderConfig const& cfg, std::string& error) override {
            m_cfg = cfg;
            auto mod = Mod::get();
            m_ff = mod->getSettingValue<std::string>("ffmpeg-path");
            if (m_ff.empty()) m_ff = "ffmpeg";
            m_tmp = cfg.out;
            m_tmp.replace_extension(".video.mp4");

            auto cmd = fmt::format(
                "{} -y -f rawvideo -pix_fmt rgba -s {}x{} -r {} -i - -vf \"vflip,scale={}:{}\" {} {}",
                quote(m_ff), cfg.srcW, cfg.srcH, cfg.fps, cfg.outW, cfg.outH,
                mod->getSettingValue<std::string>("video-args"), q(m_tmp)
            );

            if (!spawn(cmd, true, cfg.logDir / "ffmpeg.log", m_proc, m_in)) {
                error = "could not start ffmpeg. Check the FFmpeg Path setting.";
                return false;
            }
            return true;
        }

        bool write(uint8_t const* rgba, size_t size) override {
            if (!writeAll(m_in, rgba, size)) return false;
            ++m_frames;
            return true;
        }

        EncodeResult finish(bool save) override {
            EncodeResult res;
            res.file = m_cfg.out;
            std::error_code ec;

            closePipe(m_in); // EOF => ffmpeg finalizes the file
            m_in = kNoPipe;
            int code = waitProc(m_proc, !save);

            if (!save) {
                fs::remove(m_tmp, ec);
                return res;
            }
            if (code != 0) {
                fs::remove(m_tmp, ec);
                res.message = "encoding failed. See renders/ffmpeg.log";
                return res;
            }

            bool muxed = false;
            if (!m_cfg.song.empty() && fs::exists(m_cfg.song, ec)) {
                double duration = static_cast<double>(m_frames) / m_cfg.fps;
                auto cmd = fmt::format(
                    "{} -y -nostdin -i {} -ss {:.3f} -i {} -map 0:v:0 -map 1:a:0 "
                    "-c:v copy -c:a aac -b:a 192k -af apad -t {:.3f} {}",
                    quote(m_ff), q(m_tmp), m_cfg.songOffset, q(m_cfg.song), duration, q(m_cfg.out)
                );
                ProcHandle p = kNoProc;
                PipeHandle none = kNoPipe;
                if (spawn(cmd, false, m_cfg.logDir / "ffmpeg-mux.log", p, none)) {
                    muxed = (waitProc(p, false) == 0) && fs::exists(m_cfg.out, ec);
                }
            }

            if (muxed) fs::remove(m_tmp, ec);
            else fs::rename(m_tmp, m_cfg.out, ec);

            res.ok = !ec;
            if (ec) res.message = "could not write the output file";
            return res;
        }
    };
}

std::unique_ptr<Encoder> Encoder::create() {
    return std::make_unique<FfmpegEncoder>();
}

#endif
