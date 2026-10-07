// Android NDK: clang++ -std=c++17 -O2 -static-libstdc++ profile_worker.cpp -o profile_worker
// Run as the panel's root user: profile_worker PID [samples per mode].
// Reads the live game's memory, but ALL worker pwrite calls are intercepted.
#include <unistd.h>
#include <cstdint>
static uint64_t reads, bytes, failures, suppressed_writes;
static ssize_t profile_read(int fd, void* out, size_t size, off_t at) {
    ++reads;
    ssize_t n = pread(fd, out, size, at);
    if (n > 0) bytes += n;
    if (n != (ssize_t)size) ++failures;
    return n;
}
static ssize_t profile_write(int, const void*, size_t size, off_t) {
    ++suppressed_writes;
    return (ssize_t)size; // Never writes to the game, including restore calls.
}
#define pread profile_read
#define pwrite profile_write
#define main esp_worker_main
#include "../app/src/main/cpp/esp.cpp"
#undef main
#undef pwrite
#undef pread
#include <vector>

static uint64_t micros(clockid_t clock) {
    timespec t{};
    clock_gettime(clock, &t);
    return uint64_t(t.tv_sec) * 1000000 + t.tv_nsec / 1000;
}
int main(int argc, char** argv) {
    if (argc < 2 || argc > 3) return 2;
    pid_t pid = atoi(argv[1]);
    int samples = argc == 3 ? atoi(argv[2]) : 180;
    if (pid <= 0 || samples < 1 || samples > 1000) return 2;
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/mem", pid);
    mem_fd = open(path, O_RDONLY);
    addr_t base = unity_base(pid);
    if (mem_fd < 0 || !base) { perror("game memory/base unavailable"); return 3; }
    addr_t pm = player_manager(base), local = 0, list[MAX_BOXES]{};
    read_mem(pm + PM_LOCAL, local);
    printf("pid=%d base=%lx pm=%lx local=%lx alive=%d players=%d WRITES=SUPPRESSED\n",
           pid, (unsigned long)base, (unsigned long)pm, (unsigned long)local,
           healthy(local), pm ? players(pm, local, list) : -1);
    const char* modes[] = {"boxes", "aim", "spray", "aim+spray", "boxes+aim+spray"};
    setvbuf(stdout, nullptr, _IOLBF, 0);
    for (int mode = 0; mode < 5; ++mode) {
        aim_reset(); spray_restore();
        aim_config = {};
        aim_config.enabled = mode == 1 || mode >= 3;
        aim_config.spray = mode >= 2;
        std::vector<uint64_t> times;
        reads = bytes = failures = suppressed_writes = 0;
        uint64_t cpu_total = 0, total = 0;
        unsigned targets = 0, weapons = 0;
        for (int i = 0; i < samples; ++i) {
            uint64_t start = micros(CLOCK_MONOTONIC), cpu = micros(CLOCK_THREAD_CPUTIME_ID);
            const char* status = "";
            if (mode == 0 || mode == 4) make_frame(base, status, ESP_BOXES);
            spray_tick(base, pid);
            aim_tick(base, pid, elapsed_ms());
            cpu_total += micros(CLOCK_THREAD_CPUTIME_ID) - cpu;
            uint64_t spent = micros(CLOCK_MONOTONIC) - start;
            times.push_back(spent); total += spent;
            targets += aim_lock.target != 0;
            weapons += spray_state.weapon != 0;
            usleep(spent < 16000 ? 16000 - spent : 2000);
        }
        std::sort(times.begin(), times.end());
        printf("%s n=%d mean_us=%llu p50_us=%llu p95_us=%llu max_us=%llu cpu_us=%llu "
               "reads/tick=%.1f bytes/tick=%.1f failures=%llu suppressed_writes=%llu targets=%u weapons=%u\n",
               modes[mode], samples, (unsigned long long)(total/samples),
               (unsigned long long)times[samples/2], (unsigned long long)times[(samples-1)*95/100],
               (unsigned long long)times.back(), (unsigned long long)(cpu_total/samples),
               double(reads)/samples, double(bytes)/samples, (unsigned long long)failures,
               (unsigned long long)suppressed_writes, targets, weapons);
    }
    aim_reset(); spray_restore(); close(mem_fd);
}
