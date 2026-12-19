#include "hfdl.hpp"
#include "core/wide/wide.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <deque>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <stdexcept>
#include <system_error>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <pthread.h>
#include <cstdlib>
#include <filesystem>
#include <thread>
#include <utility>

extern char** environ;
namespace zdx::hf {
namespace {
using namespace std::chrono;
struct File {
    int fd;
    explicit File(int value) : fd(value) {}
    File(const File&) = delete;
    ~File() { if (fd>=0) ::close(fd); }
};
void require(int error, const char* what) {
    if (error) throw std::system_error(error, std::generic_category(), what);
}
struct Actions {
    posix_spawn_file_actions_t value;
    Actions() { require(posix_spawn_file_actions_init(&value), "spawn actions"); }
    ~Actions() { posix_spawn_file_actions_destroy(&value); }
};
// Own and reap only the helper we started. Do not leave a blocked decoder
// behind when the user cancels a file or switches views.
struct Child {
    pid_t pid = -1;
    ~Child() {
        if (pid<=0) return;
        kill(pid,SIGKILL);
        while (waitpid(pid,nullptr,0)<0 && errno==EINTR) {}
    }
    void start(int input,int output,int rate,int hz,bool vdl) {
        Actions actions;
        require(posix_spawn_file_actions_adddup2(&actions.value,input,STDIN_FILENO),"IQ input");
        require(posix_spawn_file_actions_adddup2(&actions.value,output,STDOUT_FILENO),"HFDL output");
        const auto frequency=std::to_string(vdl ? hz : hz/1000);
        const auto samples=std::to_string(vdl ? rate/105000 : rate);
        // dumphfdl 1.7 can stop its PDU consumer at file EOF while the
        // eight-block IQ queue is still draining. Bound read-ahead to two
        // seconds of CU8 rather than queuing many seconds on slow devices.
        const auto block=std::to_string(std::min(32768,2*(rate/4)));
        // Fixed argv, no shell, radio device, corrupted-PDU option or network sink.
        const char* hf_args[]{"dumphfdl", "--iq-file", "-", "--sample-format", "CU8", "--sample-rate", samples.c_str(),
            "--centerfreq", frequency.c_str(), "--fft-threads", "1", "--read-buffer-size", block.c_str(),
            "--output-queue-hwm", "128", "--output", "decoded:json:file:path=-", frequency.c_str(), nullptr};
        const char* vdl_args[]{"dumpvdl2", "--iq-file", "-", "--sample-format", "U8", "--oversample", samples.c_str(),
            "--centerfreq", frequency.c_str(), "--output", "decoded:json:file:path=-", frequency.c_str(), nullptr};
        auto args=vdl ? vdl_args : hf_args;
        pid_t child;
        const auto program=helper_path(args[0]);
        if (program.empty()) throw std::runtime_error(std::string("Install ")+args[0]+" or replay a .jsonl export");
        int err=posix_spawn(&child,program.c_str(),&actions.value,nullptr,const_cast<char* const*>(args),environ);
        if (err==ENOENT) throw std::runtime_error(std::string("Install ")+args[0]+" or replay a .jsonl export");
        require(err,args[0]);
        pid=child;
    }
    void finish(std::stop_token stop) {
        const auto end=steady_clock::now()+seconds(5);
        while (!stop.stop_requested()) {
            int code;
            const auto rc=waitpid(pid,&code,WNOHANG);
            if (rc==pid) {
                pid=-1;
                if (!WIFEXITED(code) || WEXITSTATUS(code)!=0) throw std::runtime_error("Data link decoder failed on IQ input");
                return;
            }
            if (rc<0 && errno!=EINTR) { pid=-1; require(errno,"Wait for decoder"); }
            if (steady_clock::now()>=end) throw std::runtime_error("Decoder shutdown timed out");
            poll(nullptr,0,10);
        }
    }
};

class Records {
public:
    Records(Sink& sink,bool vdl) : sink(sink),parse(vdl ? vdl2_reports : hfdl_reports) {}
    void feed(std::string_view data) {
        while (!data.empty()) {
            auto newline=data.find('\n');
            auto chunk=data.substr(0,newline);
            if (line.size()+chunk.size()>65536) discard=true;
            if (!discard) line.append(chunk);
            if (newline==data.npos) break;
            flush();
            data.remove_prefix(newline+1);
        }
    }
    void flush() {
        if (!discard && !line.empty()) {
            if (line.back()=='\r') line.pop_back();
            // Suppress identical repeated input records, not later position
            // updates with the same flight ID. Keep the cache bounded.
            if (std::ranges::find(recent,line)==recent.end()) {
                auto reports=parse(line);
                if (!reports.empty()) {
                    if (recent.size()==32) recent.pop_front();
                    recent.push_back(std::move(line));
                    for (auto& report:reports) {
                        if (sink.report) sink.report(std::move(report));
                        ++accepted;
                    }
                }
            }
        }
        line.clear(); discard=false;
    }
    int accepted=0;
private:
    Sink& sink;
    decltype(&hfdl_reports) parse;
    std::string line;
    bool discard=false;
    std::deque<std::string> recent;
};
}

std::string helper_path(const char* name) {
    // The package's own copy first (dumphfdl ships in /usr/lib/zerodx).
    if (const std::string_view bundled = ZDX_HELPER_DIR; !bundled.empty()) {
        const auto file = std::filesystem::path(bundled) / name;
        if (access(file.c_str(), X_OK) == 0) return file.string();
    }
    const char* path = std::getenv("PATH");
    if (!path) return {};
    for (std::string_view rest = path; !rest.empty();) {
        const auto colon = rest.find(':');
        const auto dir = rest.substr(0, colon);
        if (!dir.empty() && access((std::filesystem::path(dir) / name).c_str(), X_OK) == 0)
            return (std::filesystem::path(dir) / name).string();
        if (colon == std::string_view::npos) break;
        rest.remove_prefix(colon + 1);
    }
    return {};
}

bool helper_installed(const char* name) { return !helper_path(name).empty(); }

struct HfdlLive::State {
    Sink sink;
    Child helper;
    File input{-1}, output{-1};
    Records records{sink, false};
    std::jthread reader;
    std::vector<uint8_t> cu8;
};

HfdlLive::HfdlLive(int hz, int rate, Sink sink) : state(std::make_unique<State>()) {
    if (hz < 2000000 || hz > 30000000 || hz % 1000) throw std::invalid_argument("HFDL channel must be whole kHz in 2-30 MHz");
    // dumphfdl resamples any rate; RTL receivers deliver up to 3.2 MS/s.
    if (rate < 12000 || rate > 3200000) throw std::invalid_argument("HFDL needs 12000-3200000 IQ samples/s");
    if (!helper_installed("dumphfdl")) throw std::runtime_error("HFDL needs dumphfdl installed");
    auto& s = *state;
    s.sink = std::move(sink);
    int in[2], out[2];
    if (pipe(in)) require(errno, "HFDL input pipe");
    File read_end(in[0]);
    s.input.fd = in[1];
    if (pipe(out)) require(errno, "HFDL output pipe");
    s.output.fd = out[0];
    File write_end(out[1]);
    for (int fd : {read_end.fd, s.input.fd, s.output.fd, write_end.fd})
        if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) require(errno, "Configure HFDL pipes");
    s.helper.start(read_end.fd, write_end.fd, rate, hz, false);
    s.reader = std::jthread([&s] {
        std::array<char, 16384> bytes;
        for (;;) {
            const auto n = read(s.output.fd, bytes.data(), bytes.size());
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            s.records.feed({bytes.data(), size_t(n)});
        }
        s.records.flush();
    });
}

HfdlLive::~HfdlLive() {
    auto& s = *state;
    // End of input lets dumphfdl flush; the reader ends at its EOF. Child's
    // destructor kills a helper that did not exit.
    if (s.input.fd >= 0) { close(s.input.fd); s.input.fd = -1; }
    if (s.reader.joinable()) {
        const auto end = steady_clock::now() + seconds(3);
        while (steady_clock::now() < end) {
            int code;
            if (waitpid(s.helper.pid, &code, WNOHANG) == s.helper.pid) { s.helper.pid = -1; break; }
            poll(nullptr, 0, 20);
        }
        if (s.helper.pid > 0) { kill(s.helper.pid, SIGKILL); waitpid(s.helper.pid, nullptr, 0); s.helper.pid = -1; }
        s.reader.join();
    }
}

void HfdlLive::push(std::span<const zdx::IQ> iq) {
    auto& s = *state;
    s.cu8.resize(2 * iq.size());
    for (size_t i = 0; i < iq.size(); ++i) {
        s.cu8[2 * i] = uint8_t(std::clamp(std::lround(127.5 + 127.5 * iq[i].real()), 0L, 255L));
        s.cu8[2 * i + 1] = uint8_t(std::clamp(std::lround(127.5 + 127.5 * iq[i].imag()), 0L, 255L));
    }
    // A helper that exited must fail this write with EPIPE, not end the app:
    // SIGPIPE is blocked in this thread and a pending one consumed.
    sigset_t pipe_signal, old;
    sigemptyset(&pipe_signal);
    sigaddset(&pipe_signal, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_signal, &old);
    bool broken = false;
    for (size_t done = 0; done < s.cu8.size();) {
        const auto n = write(s.input.fd, s.cu8.data() + done, s.cu8.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) { broken = true; break; }
        done += size_t(n);
    }
    if (broken && !sigismember(&old, SIGPIPE)) {
        sigset_t pending;
        int signal;
        if (sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE)) sigwait(&pipe_signal, &signal);
    }
    pthread_sigmask(SIG_SETMASK, &old, nullptr);
    if (broken) throw std::runtime_error("dumphfdl stopped reading IQ");
}

void link_replay(const Input& in, Metadata& meta, Sink sink, std::stop_token stop, std::function<void(int)> progress) {
    const bool vdl=in.config.kind==Kind::Vdl2;
    const bool iq=in.path.extension()==".cu8";
    if (!iq && in.path.extension()!=".jsonl") throw std::invalid_argument("Data link replay needs .cu8 or .jsonl");
    if (vdl && iq) {
        validate_rf(in.config.kind,in.config.dial);
        if (in.iq_rate<105000 || in.iq_rate>3072000 || in.iq_rate%105000)
            throw std::invalid_argument("VDL2 requires a multiple of 105000 samples/s");
    }
    if (!vdl && iq && (in.iq_rate<12000 || in.iq_rate>192000 || in.config.dial<2000000 ||
               in.config.dial>30000000 || in.config.dial%1000))
        throw std::invalid_argument("Set IQ rate 12000-192000 and HF center in whole kHz (enter Hz)");
    if (!iq && (in.iq_rate || in.config.dial)) throw std::invalid_argument("JSONL carries its own channel metadata");
    if (in.start_ms || in.config.reverse || in.config.tone) throw std::invalid_argument("Unsupported data link audio/time override");
    if (stop.stop_requested()) return;
    File file(open(in.path.c_str(),O_RDONLY|O_NONBLOCK|O_CLOEXEC));
    if (file.fd<0) require(errno,"Open HFDL capture");
    struct stat info{};
    if (fstat(file.fd,&info)) require(errno,"Inspect HFDL capture");
    if (!S_ISREG(info.st_mode) || info.st_size<=0 || (iq && info.st_size%2))
        throw std::invalid_argument("Expected a nonempty file and complete IQ pairs");
    meta={in.path.filename().string(),in.config.dial,false,false,0};
    if (sink.status) sink.status(iq ? "IQ replay: helper time, not capture UTC" :
                                      "JSONL import: integrity flags are not authenticated");
    Child helper;
    File reader(-1);
    int fd=file.fd;
    if (iq) {
        int pair[2];
        if (pipe(pair)) require(errno,"Create HFDL pipe");
        reader.fd=pair[0];
        File writer(pair[1]);
        if (fcntl(reader.fd,F_SETFD,FD_CLOEXEC)<0 || fcntl(writer.fd,F_SETFD,FD_CLOEXEC)<0)
            require(errno,"Configure HFDL pipe");
        helper.start(file.fd,writer.fd,in.iq_rate,in.config.dial,vdl);
        fd=reader.fd;
    }
    Records records(sink,vdl);
    int last=-1;
    auto last_activity=steady_clock::now();
    off_t prior=0;
    while (!stop.stop_requested()) {
        if (progress || iq) {
            const auto offset=lseek(file.fd,0,SEEK_CUR);
            if (offset<0) require(errno,"Read capture progress");
            if (offset!=prior) { prior=offset; last_activity=steady_clock::now(); }
            const int percent=std::min(99,int(100.0*offset/info.st_size));
            if (progress && percent!=last) { progress(percent); last=percent; }
        }
        if (iq) {
            pollfd pfd{fd,POLLIN,0};
            const int ready=poll(&pfd,1,25);
            if (ready<0 && errno==EINTR) continue;
            if (ready<0) require(errno,"Poll data link helper");
            if (!ready) {
                if (steady_clock::now()-last_activity>seconds(30)) throw std::runtime_error("Data link helper stalled");
                continue;
            }
        }
        std::array<char,16384> bytes;
        auto n=read(fd,bytes.data(),bytes.size());
        if (n<0 && errno==EINTR) continue;
        if (n<0) require(errno,"Read HFDL records");
        if (!n) break;
        last_activity=steady_clock::now();
        records.feed({bytes.data(),size_t(n)});
    }
    if (iq) helper.finish(stop);
    if (stop.stop_requested()) return;
    records.flush();
    if (progress) progress(100);
    if (!records.accepted && sink.status) sink.status(vdl ? "No supported VDL2 reports" : "No complete supported HFDL reports");
}
}
