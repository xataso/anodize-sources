// GaldaChanger memory engine - standalone root process.
//
// Why a binary instead of a JNI library: touching another app's address space
// needs uid 0, and spawning `su` from the app only elevates the su child -
// never the app itself. RootEngine.java launches this through `su` and reads
// its output over a pipe.
//
//   libengine.so <package> <findValue> <writeValue> <stopFile> [options]
//   libengine.so --watch <package> <findValue> <stopFile> [options]
//   libengine.so --inventory <package> <idFile> <stopFile> [options]
//   libengine.so --probe <package> <findValue> <stopFile> [options]
//   libengine.so --selftest
//
// options:
//   --loose          drop the "next dword is the stack count" narrowing
//   --follow N        the dword that must sit after the hit, default 1
//   --region NAME    rw|all|anon|unnamed|so|heap|stack|bss   (default rw)
//   --offset N       write at hit+N instead of at the hit itself
//   --type NAME      byte|word|dword|qword|float             (default dword)
//   --once           write every match one time and exit, leaving the value in place
//   --interval MS    rewrite period, default 500
//   --rescan MS      re-scan period, default 4000, 0 to pin the first hits only
//   --around N       bytes of context each side of a --probe hit, default 64
//   --force          write into read-only or file-backed mappings too
//
// A default weapon carries no skin, so its id field holds 0 and cannot be
// searched for. Two ways round that, and both need to see real memory first:
// --inventory lists which catalog items this account actually owns, so an entry
// you do own can be rewritten into the skin you want; --probe dumps the bytes
// around an anchor so the distance to a zeroed neighbour can be read off and
// handed back as --offset.
//
// --inventory reports how many times it saw each id, and the caller is expected to
// pass the stack count it printed back as --follow. Both halves matter: the client
// holds all 3275 catalog definitions in memory with a small int beside each, so a
// single sighting means nothing, and an item held in a stack of five reads
// `id 05 00 00 00`, which the old hardcoded 1 could never match.
//
// The patch mode keeps re-scanning while it runs. The list it writes into is a
// managed object the game throws away and rebuilds - opening the loadout is enough
// to move it - and writing into the discarded copy succeeds silently while the skin
// disappears, so the addresses have to be re-found, not remembered.
//
// It also confines itself to writable mappings and restores every value it changed
// when it exits, so a stopped engine leaves the client holding the state it started
// with rather than an id nothing on the account backs.
//
// --once is the opposite trade and it is what a tester's crash bought us. Holding a
// value down means writing into addresses the game may have handed to another object
// since the last re-scan, and loading a match churns allocations hard enough that the
// four-second window is wide open; the client died on match load every time. The
// changer for this game that does work writes each match a single time and exits, so
// --once does that: one pass, no re-scan, no restore. The value stays patched after
// the engine is gone, which is also what makes it survive closing the menu.
//
// Exits when <stopFile> appears, when the target dies, or on SIGTERM.

#include <cerrno>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#include <vector>

typedef uintptr_t addr_t;

static const size_t PAGE_SZ = 4096;
static const size_t CHUNK = 4u << 20;

// A pass that writes more addresses than this is corrupting the game, not
// changing a skin. Hitting the cap means the pattern was too loose to trust.
static const size_t MAX_HITS = 4096;

static volatile sig_atomic_t g_stop = 0;
static void onSignal(int) { g_stop = 1; }

// Closing the overlay is how a sweep gets cancelled, and the app runs as uid 10xxx
// while the engine runs as root - it cannot signal us, it can only touch a file. So
// every long loop has to watch the flag, not just SIGTERM. A global rather than a
// parameter threaded through scan/probe/watch/inventory: there is exactly one stop
// flag per run, and passing it five levels down only invites a loop that forgets it.
static const char* g_stopFile = nullptr;

static bool stopping() {
    return g_stop || (g_stopFile != nullptr && access(g_stopFile, F_OK) == 0);
}

// Every line lands in the overlay's status strip, which is the only diagnosis a
// tester who cannot read logcat sends back - a photo of his screen. That is why the
// lines a normal run prints are Russian: usage, options and the selftest stay English
// because nobody but the author of this file ever reads them.
#define LOG(...) do { printf(__VA_ARGS__); putchar('\n'); fflush(stdout); } while (0)
#define CHECK(c) do { if (!(c)) { LOG("selftest FAILED: %s (line %d)", #c, __LINE__); return 1; } } while (0)

static pid_t findPid(const char* package) {
    DIR* dir = opendir("/proc");
    if (!dir) return -1;
    pid_t found = -1;
    struct dirent* e;
    while (found == -1 && (e = readdir(dir)) != nullptr) {
        char* end = nullptr;
        long pid = strtol(e->d_name, &end, 10);
        if (end == e->d_name || *end != '\0') continue;  // ".", "self", "vmstat"

        char path[64];
        snprintf(path, sizeof(path), "/proc/%ld/cmdline", pid);
        int fd = open(path, O_RDONLY);
        if (fd < 0) continue;  // process died between readdir and open
        char cmdline[256] = {0};
        ssize_t n = read(fd, cmdline, sizeof(cmdline) - 1);
        close(fd);
        if (n > 0 && strcmp(cmdline, package) == 0) found = (pid_t)pid;
    }
    closedir(dir);
    return found;
}

// /proc/<pid>/mem instead of process_vm_readv/writev. Two reasons: the kernel
// honours a write through this fd even when the page is mapped read-only, which
// is the only way to reach a value living in a library's .rodata, and one open
// fd replaces a syscall pair per access.
static int g_mem = -1;

static bool memRead(addr_t addr, void* buf, size_t sz) {
    return pread(g_mem, buf, sz, (off_t)addr) == (ssize_t)sz;
}

static bool memWrite(addr_t addr, const void* buf, size_t sz) {
    return pwrite(g_mem, buf, sz, (off_t)addr) == (ssize_t)sz;
}

// A live game unmaps pages underneath us constantly. Take the mapped prefix
// instead of discarding a whole 4 MiB chunk, and let the caller step over the
// hole - an all-or-nothing read silently skips every region that has one bad
// page anywhere in it.
static size_t readAvailable(addr_t addr, uint8_t* buf, size_t sz) {
    if (memRead(addr, buf, sz)) return sz;
    size_t got = 0;
    while (got + PAGE_SZ <= sz) {
        if (!memRead(addr + got, buf + got, PAGE_SZ)) break;
        got += PAGE_SZ;
    }
    return got;
}

// Unity stores plenty of gameplay state as float, and an il2cpp field can be a
// short or a long as easily as an int, so the width is a parameter rather than
// a hardcoded 4.
static size_t typeSize(const char* name) {
    if (strcmp(name, "byte") == 0) return 1;
    if (strcmp(name, "word") == 0) return 2;
    if (strcmp(name, "dword") == 0 || strcmp(name, "float") == 0) return 4;
    if (strcmp(name, "qword") == 0) return 8;
    return 0;
}

// Text to raw bytes. Integers accept 0x-prefixed hex because dumped offsets and
// IDs are usually written that way; on little-endian aarch64 copying the low
// `size` bytes of the parsed value is the whole conversion.
static void encode(const char* text, const char* type, uint8_t out[8]) {
    memset(out, 0, 8);
    if (strcmp(type, "float") == 0) {
        float f = strtof(text, nullptr);
        memcpy(out, &f, 4);
        return;
    }
    long long v = strtoll(text, nullptr, 0);
    memcpy(out, &v, typeSize(type));
}

// Aligned scan: a field inside a struct sits on its own width, so stepping by
// the type size instead of 1 drops most false positives and runs that many
// times faster. `follow` is the dword that must come next, or -1 to skip the
// check.
//
// It used to be hardcoded to 1, on the reading that an inventory entry is an id
// beside a stack count and the count is usually 1. Usually is not always: own five
// of a graffiti and the entry reads `id 05 00 00 00`, the pattern matches nothing
// in the actual inventory, and the only things left matching are catalog records
// that happen to carry a 1. So the caller passes the count the sweep really saw.
static void matchChunk(const uint8_t* buf, size_t len, const uint8_t* needle, size_t size,
                       int64_t follow, addr_t base, std::vector<addr_t>& out) {
    const bool strict = follow >= 0;
    const int32_t next = (int32_t)follow;
    const size_t need = strict ? size + 4 : size;
    for (size_t i = 0; i + need <= len; i += size) {
        if (memcmp(buf + i, needle, size) != 0) continue;
        if (strict && memcmp(buf + i + size, &next, 4) != 0) continue;
        out.push_back(base + i);
        if (out.size() >= MAX_HITS) return;
    }
}

// Reading a device mapping can block or fault the driver behind it. Unity keeps
// a lot of its managed heap in ashmem, so that one stays.
static bool unsafeMapping(const char* path) {
    if (strcmp(path, "[vvar]") == 0 || strcmp(path, "[vsyscall]") == 0) return true;
    return strncmp(path, "/dev/", 5) == 0 && strstr(path, "ashmem") == nullptr;
}

// Sweeping every writable mapping is what buries one real hit under thousands
// of unrelated ints. A Unity game keeps its managed objects in [anon:...] and
// its static fields inside the mapped libil2cpp.so, so naming a range is the
// difference between four candidates and four thousand.
static bool regionWanted(const char* perms, const char* path, const char* region) {
    if (perms[0] != 'r' || unsafeMapping(path)) return false;
    if (strcmp(region, "all") == 0) return true;
    if (strcmp(region, "rw") == 0) return perms[1] == 'w';
    // "anon" is GameGuardian's Anonymous range: anything with no file behind it.
    // Not just the `[anon:...]` names - libc tags its own mmaps that way, but
    // il2cpp's GC calls mmap directly and those mappings come back with an empty
    // pathname, which is where the managed objects actually live. Matching only
    // `[anon:` was searching libc's malloc arenas and skipping the managed heap.
    if (strcmp(region, "anon") == 0) {
        return path[0] == '\0' || strncmp(path, "[anon:", 6) == 0;
    }
    if (strcmp(region, "unnamed") == 0) return path[0] == '\0';
    if (strcmp(region, "so") == 0) return strstr(path, ".so") != nullptr;
    if (strcmp(region, "heap") == 0) return strcmp(path, "[heap]") == 0;
    if (strcmp(region, "stack") == 0) return strstr(path, "[stack]") != nullptr;
    if (strcmp(region, "bss") == 0) return strstr(path, "bss") != nullptr;
    return false;
}

// Walks /proc/<pid>/maps once and keeps the wanted mappings. Collected up front
// rather than streamed: there are a few hundred of them, and every sweep in here
// needs the same filtered list, so parsing it in one place stops the value scan
// and the inventory sweep from drifting apart.
struct Region {
    addr_t start;
    addr_t end;
    bool writable;
    // Writable, and still no place for a patch. Two kinds: a file-backed image, where
    // the item catalog lives - writing a different id into a definition row cannot
    // make the account own anything, it only corrupts the table the client reads while
    // it loads a map - and a thread stack, where the dword we would overwrite is a
    // live frame. Both showed up as a game that never finishes loading.
    bool risky;
};

static std::vector<Region> regions(pid_t pid, const char* region) {
    std::vector<Region> out;
    char mapsPath[64];
    snprintf(mapsPath, sizeof(mapsPath), "/proc/%d/maps", pid);
    FILE* maps = fopen(mapsPath, "r");
    if (!maps) {
        LOG("cannot open %s: %s", mapsPath, strerror(errno));
        return out;
    }
    char line[512];
    while (fgets(line, sizeof(line), maps)) {
        addr_t start = 0, end = 0;
        char perms[8] = {0};
        char path[256] = {0};
        // The pathname field is optional, so a 3-field parse still counts.
        int got = sscanf(line, "%" SCNxPTR "-%" SCNxPTR " %7s %*s %*s %*s %255[^\n]",
                         &start, &end, perms, path);
        if (got < 3 || end <= start) continue;
        if (!regionWanted(perms, path, region)) continue;
        // The main thread's is [stack]; every other one is [anon:stack_and_tls:<tid>].
        const bool risky = (path[0] != '\0' && path[0] != '[') || strstr(path, "stack");
        Region r = {start, end, perms[1] == 'w', risky};
        out.push_back(r);
    }
    fclose(maps);
    return out;
}

// True when the whole span sits in one mapping the process can write and that holding
// a skin id cannot break. A write through /proc/<pid>/mem lands even on a read-only
// page and even on a file-backed one, which is the only way to reach a value in a
// library's .rodata - and that page is the image every mapping of that library shares,
// so a stray write there reaches far past one item. The patch loop wants an explicit
// --force before it goes anywhere near that or a stack.
static bool writableSpan(const std::vector<Region>& maps, addr_t addr, size_t sz) {
    // ponytail: linear over a few hundred mappings, resolved once per run - sort
    // and bisect if the hit list ever grows enough to notice.
    for (size_t i = 0; i < maps.size(); i++) {
        if (addr < maps[i].start || addr + sz > maps[i].end) continue;
        return maps[i].writable && !maps[i].risky;
    }
    return false;  // unmapped, or straddling two mappings
}

// One address the loop keeps rewriting, plus what was there before it started.
struct Target {
    addr_t addr;
    uint8_t original[8];
    bool saved;
};

// Write addresses from a fresh scan that are not already being held down.
//
// The inventory list is a managed object, and the game rebuilds it - every screen
// that reloads the loadout hands the old one to the collector and deserialises a
// new one somewhere else. A patch loop that resolved its addresses once at startup
// then keeps writing into the corpse: the write still succeeds, because the page is
// mapped and the allocator has handed it to something else, so nothing looks wrong
// while the skin quietly stops existing. Re-scanning catches each new copy as the
// game makes it.
static std::vector<addr_t> freshTargets(const std::vector<Target>& have,
                                        const std::vector<addr_t>& hits, long offset) {
    std::vector<addr_t> fresh;
    // ponytail: O(have x hits), both capped at MAX_HITS and this runs once every few
    // seconds - sort `have` and bisect if the cap ever rises.
    for (size_t i = 0; i < hits.size(); i++) {
        addr_t t = (addr_t)((intptr_t)hits[i] + offset);
        bool known = false;
        for (size_t j = 0; j < have.size() && !known; j++) known = have[j].addr == t;
        for (size_t j = 0; j < fresh.size() && !known; j++) known = fresh[j] == t;
        if (!known) fresh.push_back(t);
    }
    return fresh;
}

// Take on every fresh hit we are allowed to write, remembering what was there
// first. `maps` is only consulted when --force is off.
static size_t adopt(std::vector<Target>& targets, const std::vector<addr_t>& hits,
                    long offset, size_t size, bool force,
                    const std::vector<Region>& maps, size_t* skipped) {
    std::vector<addr_t> fresh = freshTargets(targets, hits, offset);
    size_t added = 0;
    for (size_t i = 0; i < fresh.size() && targets.size() < MAX_HITS; i++) {
        if (!force && !writableSpan(maps, fresh[i], size)) {
            if (skipped) (*skipped)++;
            continue;
        }
        Target t;
        t.addr = fresh[i];
        memset(t.original, 0, sizeof(t.original));
        // A snapshot that failed to read is one we must not restore later - putting
        // eight zero bytes back would be worse than leaving the skin in place.
        t.saved = memRead(t.addr, t.original, size);
        targets.push_back(t);
        added++;
    }
    return added;
}

// Which mappings the writes actually landed in, as one line. A patch that only
// touched a library image or an unnamed GC block is the difference between dressing
// up the item the account owns and rewriting a catalog row, and without a debugger
// on the phone this tally is the only way a test tells them apart.
static void whereTargets(pid_t pid, const std::vector<Target>& targets) {
    if (targets.empty()) return;
    char mapsPath[64];
    snprintf(mapsPath, sizeof(mapsPath), "/proc/%d/maps", pid);
    FILE* maps = fopen(mapsPath, "r");
    if (!maps) return;

    struct Bucket {
        char name[48];
        size_t n;
    };
    // ponytail: eight buckets and a linear merge - a hit list this small never
    // spreads wider than that in practice, and the tally is diagnostic anyway.
    Bucket buckets[8];
    size_t nBuckets = 0;
    char line[512];
    while (fgets(line, sizeof(line), maps)) {
        addr_t start = 0, end = 0;
        char perms[8] = {0};
        char path[256] = {0};
        int got = sscanf(line, "%" SCNxPTR "-%" SCNxPTR " %7s %*s %*s %*s %255[^\n]",
                         &start, &end, perms, path);
        if (got < 3 || end <= start) continue;
        size_t n = 0;
        for (size_t i = 0; i < targets.size(); i++) {
            if (targets[i].addr >= start && targets[i].addr < end) n++;
        }
        if (n == 0) continue;
        // A full library path is 60 characters of /data/app/~~hash==/ before the
        // part that identifies it, so only the last component is worth printing.
        const char* name = path[0] == '\0' ? "[unnamed]" : path;
        const char* slash = strrchr(name, '/');
        if (slash && slash[1] != '\0') name = slash + 1;
        size_t at = nBuckets;
        for (size_t i = 0; i < nBuckets; i++) {
            if (strcmp(buckets[i].name, name) == 0) { at = i; break; }
        }
        if (at == nBuckets) {
            if (nBuckets == sizeof(buckets) / sizeof(buckets[0])) continue;
            snprintf(buckets[at].name, sizeof(buckets[at].name), "%s", name);
            buckets[at].n = 0;
            nBuckets++;
        }
        buckets[at].n += n;
    }
    fclose(maps);

    char out[400];
    size_t used = 0;
    for (size_t i = 0; i < nBuckets && used + 1 < sizeof(out); i++) {
        int wrote = snprintf(out + used, sizeof(out) - used, "%s%s x%zu",
                             i ? ", " : "", buckets[i].name, buckets[i].n);
        if (wrote < 0) break;
        used += (size_t)wrote;
    }
    if (used) LOG("запись легла в: %s", out);
}

static std::vector<addr_t> scan(pid_t pid, const uint8_t* needle, size_t size, int64_t follow,
                                const char* region) {
    std::vector<addr_t> hits;
    std::vector<Region> maps = regions(pid, region);
    std::vector<uint8_t> buf(CHUNK);
    const size_t need = follow >= 0 ? size + 4 : size;
    // Overlap enough that a pattern lying across a read seam is still found, but
    // rounded up to the type width: an overlap of 4 on a qword scan would leave
    // every read after the first one 4-misaligned, and every aligned qword in
    // the region after that would be invisible. Rounded up, reads stay aligned
    // and scanned start offsets stay disjoint - no gaps and no duplicates.
    const size_t overlap = (need - size + size - 1) / size * size;
    for (size_t m = 0; m < maps.size() && hits.size() < MAX_HITS && !stopping(); m++) {
        addr_t cur = maps[m].start;
        while (cur < maps[m].end && hits.size() < MAX_HITS && !stopping()) {
            size_t want = (size_t)(maps[m].end - cur);
            if (want > CHUNK) want = CHUNK;
            size_t chunk = readAvailable(cur, buf.data(), want);
            if (chunk < need) { cur += PAGE_SZ; continue; }  // hole, or tail too short
            matchChunk(buf.data(), chunk, needle, size, follow, cur, hits);
            cur += chunk - overlap;
        }
    }
    return hits;
}

// True once an address has left the known value and held its new one for two
// polls running. An incrementing counter never satisfies the second half.
static bool settled(uint64_t known, uint64_t was, uint64_t now) {
    return now != known && now == was;
}

// One line of the catalog file: "44002\tAKR Treasure Hunter".
struct Item {
    uint32_t id;
    char label[72];
};

static bool byId(const Item& a, const Item& b) { return a.id < b.id; }

// The catalog is 3000-odd ids, so the sweep cannot search for them one at a
// time - that is 3000 full passes over a couple of gigabytes. Sorted once here,
// every dword in memory is then one binary search away from a name.
static std::vector<Item> loadItems(const char* path) {
    std::vector<Item> items;
    FILE* f = fopen(path, "r");
    if (!f) {
        LOG("cannot open %s: %s", path, strerror(errno));
        return items;
    }
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char* end = nullptr;
        long id = strtol(line, &end, 10);
        if (end == line || id <= 0) continue;  // blank line or a comment
        while (*end == '\t' || *end == ' ') end++;
        char* nl = strpbrk(end, "\r\n");
        if (nl) *nl = '\0';
        Item it;
        it.id = (uint32_t)id;
        snprintf(it.label, sizeof(it.label), "%s", end);
        items.push_back(it);
    }
    fclose(f);
    std::sort(items.begin(), items.end(), byId);
    return items;
}

static const Item* lookup(const std::vector<Item>& items, uint32_t value) {
    size_t lo = 0, hi = items.size();
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (items[mid].id < value) lo = mid + 1;
        else hi = mid;
    }
    return lo < items.size() && items[lo].id == value ? &items[lo] : nullptr;
}

// An inventory entry is the item id followed by its stack count, which is what
// both the strict pattern and the catalog's maxStackSize have been describing all
// along. A count of 0 or a huge one is some unrelated int that happens to equal a
// catalog id, so the range is the filter that makes this readable.
static const uint32_t MAX_STACK = 9999;
// The sweep needs a much tighter bound than the patch does. A real inventory row
// holds a handful - four graffiti, sixteen charms - while a live capture showed
// every catalog id under 1000 colliding with ordinary small ints and reporting
// counts of 7281, 2242, 1011. Filtering the sweep at 100 turned 300 printed rows
// (261 of them junk) into 39 that were all genuinely owned.
// ponytail: a real stack above 100 goes unlisted; one usable source item is all
// the swap needs, so precision beats recall here.
static const uint32_t MAX_OWNED_STACK = 100;
// Enough distinct stack counts per id to cover "the catalog says 999, your list
// says 5" without keeping a growable container per catalog row.
static const size_t MAX_COUNTS = 4;
// A spinner with three thousand entries is not a spinner. This only bites in the
// fallback branch, where nothing could be confirmed and the list is guesswork.
static const size_t MAX_UNCONFIRMED = 60;

// What the sweep saw at one catalog id. Indexed by position in the sorted catalog,
// so the whole tally is 3275 fixed-size rows instead of a map that grows with the
// noise it is meant to filter.
struct Sight {
    uint32_t hits;
    uint32_t counts[MAX_COUNTS];
    addr_t addr[MAX_COUNTS];
    size_t nCounts;
};

static void note(Sight& s, uint32_t count, addr_t at) {
    s.hits++;
    for (size_t i = 0; i < s.nCounts; i++) {
        if (s.counts[i] == count) return;
    }
    if (s.nCounts >= MAX_COUNTS) return;
    s.counts[s.nCounts] = count;
    s.addr[s.nCounts] = at;
    s.nCounts++;
}

// One dword in memory that turned out to be a catalog id with a plausible stack
// count behind it. Kept flat and in address order so the sweep can look at the
// *shape* of what it found afterwards.
struct Hit {
    addr_t at;
    uint32_t idx;    // position in the sorted catalog
    uint32_t count;  // the stack count that followed the id
};

// Hits closer together than this belong to the same run. A page is generous on
// purpose: an inventory held as a List of structs is packed tight, one held as a
// List of object references is a row of separate heap allocations, and both
// should come out as one run.
static const size_t CLUSTER_GAP = 4096;
// No account owns six hundred distinct items, so a run that wide is a definition
// table. It is the coarse net; density below is the one that actually catches.
static const size_t CATALOG_CLUSTER = 600;
// What "next id along" means. A real sweep found the graffiti section of the
// catalog laid out as ids 4000..4519 on a 32-byte stride, every neighbour one or
// two ids up - and reported all 380 of them as an inventory, because 380 is under
// CATALOG_CLUSTER. An account's items are scattered across the whole 3275-id
// space, so consecutive ids in address order is the table's signature, not a
// list's.
static const uint32_t CATALOG_STEP = 8;
// A run needs this many hits before its density means anything. Three neighbours
// in a row can be consecutive by luck; twelve cannot.
static const size_t DENSE_MIN_HITS = 12;
// Runs bigger than this get classified as a table on size alone. Bounds what one
// pathological mapping can make the sweep allocate.
static const size_t MAX_RUN_HITS = 65536;
// Total hits carried forward from runs that survived classification.
static const size_t MAX_KEPT_HITS = 20000;
// An inventory this long is already more than a spinner can show.
static const size_t MAX_CLUSTER_PRINT = 300;

// A range inside the kept-hit list, and what made it worth keeping.
struct Run {
    size_t from;
    size_t to;  // one past the last hit
    size_t distinct;
    addr_t at;  // where it starts in the game's address space
};

// How a run of hits looks once it has ended.
struct Shape {
    size_t distinct;  // how many different catalog ids it covers
    size_t dense;     // neighbours whose ids step forward by 1..CATALOG_STEP
    size_t pairs;     // neighbours in total
};

static Shape shapeOf(const std::vector<Hit>& run, const std::vector<Item>& items,
                     std::vector<uint32_t>& scratch) {
    Shape s;
    s.pairs = run.empty() ? 0 : run.size() - 1;
    s.dense = 0;
    for (size_t k = 1; k < run.size(); k++) {
        uint32_t prev = items[run[k - 1].idx].id;
        uint32_t cur = items[run[k].idx].id;
        if (cur > prev && cur - prev <= CATALOG_STEP) s.dense++;
    }
    scratch.clear();
    for (size_t k = 0; k < run.size(); k++) scratch.push_back(run[k].idx);
    std::sort(scratch.begin(), scratch.end());
    s.distinct = (size_t)(std::unique(scratch.begin(), scratch.end()) - scratch.begin());
    return s;
}

// True when this run is one of the client's own definition tables rather than
// anybody's inventory: too wide to be owned, or a stretch of consecutive catalog
// ids in address order, which is what a sorted table of every item looks like.
static bool looksLikeCatalog(const Shape& s, size_t hits) {
    if (s.distinct >= CATALOG_CLUSTER) return true;
    return hits >= DENSE_MIN_HITS && s.dense * 4 >= s.pairs * 3;
}

// Runs are classified the moment they end rather than after the sweep, so the
// only thing held in memory is the run under construction plus the few that
// survived. The first version buffered every hit behind a 200k cap and quietly
// analysed the first six per cent of a 3.3-million-hit sweep.
struct Sweep {
    std::vector<Hit> run;    // the run being accumulated
    std::vector<Hit> kept;   // hits from runs that still look like lists
    std::vector<Run> lists;  // ranges inside kept
    std::vector<uint32_t> scratch;
    size_t runs = 0;
    size_t tables = 0;
    size_t overflowed = 0;   // runs dropped because kept was full
};

static void endRun(Sweep& sw, const std::vector<Item>& items) {
    if (sw.run.empty()) return;
    sw.runs++;
    Shape s = shapeOf(sw.run, items, sw.scratch);
    if (looksLikeCatalog(s, sw.run.size())) sw.tables++;
    else if (s.distinct >= 2) {
        if (sw.kept.size() + sw.run.size() <= MAX_KEPT_HITS) {
            Run r;
            r.from = sw.kept.size();
            r.to = r.from + sw.run.size();
            r.distinct = s.distinct;
            r.at = sw.run.front().at;
            sw.kept.insert(sw.kept.end(), sw.run.begin(), sw.run.end());
            sw.lists.push_back(r);
        } else {
            sw.overflowed++;
        }
    }
    sw.run.clear();
}

static void addHit(Sweep& sw, const Hit& h, const std::vector<Item>& items) {
    if (!sw.run.empty() && h.at - sw.run.back().at > CLUSTER_GAP) endRun(sw, items);
    if (sw.run.size() >= MAX_RUN_HITS) {
        // Nothing this long is an inventory, and letting it grow is how a sweep
        // runs a phone out of memory.
        sw.runs++;
        sw.tables++;
        sw.run.clear();
    }
    sw.run.push_back(h);
}

// Reads the account's real inventory out of memory. This is the mode that makes
// an empty-inventory account workable: whatever it lists - a graffiti, a sticker,
// a medal - is an entry that exists and can be rewritten into a skin id.
//
// The hard part is not finding ids, it is not finding all of them. The client
// keeps every one of the 3275 inventoryItemDefinitions in memory, each with a
// small int beside it, so "id followed by a plausible count" describes the whole
// catalog and the first pass reported a TEC-9 skin to an account that owns no
// skins. What separates an owned item is that it is in memory twice: once as a
// definition, once as the entry in the account's list. So the sweep tallies
// instead of printing, and the ids seen more than once go out first.
static int inventory(pid_t pid, const std::vector<Item>& items, const char* region) {
    if (items.empty()) {
        LOG("no catalog ids loaded - nothing to look for");
        return 2;
    }
    std::vector<Region> maps = regions(pid, region);
    std::vector<uint8_t> buf(CHUNK);
    std::vector<Sight> sight(items.size());
    Sweep sw;
    size_t entries = 0;
    LOG("sweeping %zu mappings for %zu catalog ids", maps.size(), items.size());

    // The stop flag counts here, not just SIGTERM - see g_stopFile.
    for (size_t m = 0; m < maps.size() && !stopping(); m++) {
        addr_t cur = maps[m].start;
        // Two mappings are never one run however close they are on paper.
        endRun(sw, items);
        while (cur < maps[m].end && !stopping()) {
            size_t want = (size_t)(maps[m].end - cur);
            if (want > CHUNK) want = CHUNK;
            size_t chunk = readAvailable(cur, buf.data(), want);
            if (chunk < 8) { cur += PAGE_SZ; continue; }
            for (size_t i = 0; i + 8 <= chunk; i += 4) {
                uint32_t id = 0, count = 0;
                memcpy(&id, buf.data() + i, 4);
                memcpy(&count, buf.data() + i + 4, 4);
                if (count == 0 || count > MAX_OWNED_STACK) continue;
                const Item* it = lookup(items, id);
                if (!it) continue;
                entries++;
                Hit h;
                h.at = cur + i;
                h.idx = (uint32_t)(it - items.data());
                h.count = count;
                note(sight[h.idx], count, h.at);
                addHit(sw, h, items);
            }
            cur += chunk - 4;  // the id/count pair can straddle a read seam
        }
    }
    endRun(sw, items);

    // Widest surviving run first: the catalog's own tables are already gone, so
    // what is left and biggest is the best candidate for the account's list.
    std::vector<Run> lists = sw.lists;
    std::sort(lists.begin(), lists.end(), [](const Run& a, const Run& b) {
        return a.distinct > b.distinct;
    });
    for (size_t r = 0; r < lists.size() && r < 5; r++) {
        LOG("run at %#" PRIxPTR ": %zu hits, %zu items", lists[r].at,
            lists[r].to - lists[r].from, lists[r].distinct);
    }

    size_t printed = 0;
    std::vector<char> shown(items.size(), 0);
    for (size_t r = 0; r < lists.size() && printed < MAX_CLUSTER_PRINT; r++) {
        for (size_t k = lists[r].from; k < lists[r].to && printed < MAX_CLUSTER_PRINT; k++) {
            const Hit& h = sw.kept[k];
            if (shown[h.idx]) continue;  // one line per item, not per sighting
            shown[h.idx] = 1;
            LOG("own %u x%u  %s  at %#" PRIxPTR " seen %ux", items[h.idx].id, h.count,
                items[h.idx].label, h.at, sight[h.idx].hits);
            printed++;
        }
    }
    LOG("inventory: %zu runs, %zu of them catalog tables, %zu look like lists,"
        " %zu dropped for space, %zu entries in %s", sw.runs, sw.tables,
        sw.lists.size(), sw.overflowed, entries, region);

    if (printed > 0) return 0;

    // Nothing in memory was shaped like a list. Fall back to the old signal - an
    // id in memory twice is a definition plus an entry - because a wrong guess the
    // user can reject beats an empty spinner and no way forward.
    std::vector<size_t> order;
    size_t confirmed = 0;
    for (size_t i = 0; i < sight.size(); i++) {
        if (sight[i].hits == 0) continue;
        order.push_back(i);
        if (sight[i].hits > 1) confirmed++;
    }
    // Most-seen first, so whatever the overlay preselects is the best guess we have.
    std::sort(order.begin(), order.end(), [&sight](size_t a, size_t b) {
        return sight[a].hits > sight[b].hits;
    });

    for (size_t k = 0; k < order.size(); k++) {
        const Sight& s = sight[order[k]];
        if (confirmed > 0 && s.hits < 2) break;         // the tail is catalog noise
        if (confirmed == 0 && printed >= MAX_UNCONFIRMED) break;
        for (size_t c = 0; c < s.nCounts; c++) {
            LOG("own %u x%u  %s  at %#" PRIxPTR " seen %ux", items[order[k]].id,
                s.counts[c], items[order[k]].label, s.addr[c], s.hits);
            printed++;
        }
    }

    LOG("inventory: no list-shaped run, fell back to %zu ids seen, %zu of them"
        " more than once", order.size(), confirmed);
    if (confirmed == 0 && printed > 0) {
        LOG("none of these could be confirmed as owned - they may all be catalog"
            " definitions. Open your inventory in game and sweep again");
    }
    return printed == 0 ? 5 : 0;
}

// Dumps the bytes around each hit. A default weapon's skin id is 0 and cannot be
// searched for, but it sits a fixed distance from something that can be - so find
// the anchor, read the distance to the zeroed dword off this dump, and pass it
// back as --offset.
static int probe(pid_t pid, const uint8_t* needle, size_t size, int64_t follow,
                 const char* region, long around) {
    std::vector<addr_t> hits = scan(pid, needle, size, follow, region);
    if (hits.empty()) {
        LOG("no match in %s - wrong value, or it is not loaded yet", region);
        return 5;
    }
    const size_t span = (size_t)around;
    std::vector<uint8_t> buf(span * 2);
    size_t shown = 0;
    for (size_t i = 0; i < hits.size() && shown < 16 && !stopping(); i++) {
        addr_t from = hits[i] > span ? hits[i] - span : 0;
        size_t got = readAvailable(from, buf.data(), buf.size());
        if (got < size) continue;
        shown++;
        LOG("--- hit %zu/%zu at %#" PRIxPTR, i + 1, hits.size(), hits[i]);
        for (size_t off = 0; off + 4 <= got; off += 4) {
            uint32_t v = 0;
            float f = 0;
            memcpy(&v, buf.data() + off, 4);
            memcpy(&f, buf.data() + off, 4);
            long rel = (long)(from + off) - (long)hits[i];
            LOG("  %+5ld  %#10" PRIx32 "  %11" PRIu32 "  %g%s", rel, v, v, f,
                rel == 0 ? "   <- anchor" : (v == 0 ? "   <- zero, try --offset here" : ""));
        }
    }
    LOG("probe done, %zu of %zu hits dumped", shown, hits.size());
    return 0;
}

// Discovery mode. A skin that never appears in game almost always means the ID
// was guessed, and a guessed ID looks exactly like a failed scan. So: scan for
// a value you already know, then change the skin in game. Whichever of those
// addresses stops holding the old value prints its new one, and that is the
// real ID - the same loop that turns one known ID into a whole table.
static int watch(pid_t pid, const uint8_t* needle, size_t size, int64_t follow,
                 const char* region, int intervalMs) {
    std::vector<addr_t> hits = scan(pid, needle, size, follow, region);
    if (hits.empty()) {
        LOG("no match in %s - wrong value, or it is not loaded yet", region);
        return 5;
    }
    uint64_t known = 0;
    memcpy(&known, needle, size);
    LOG("watching %zu addresses holding %" PRIu64 " - change the skin in game now",
        hits.size(), known);

    std::vector<uint64_t> prev(hits.size(), known);
    std::vector<uint64_t> reported;
    while (!stopping()) {
        if (kill(pid, 0) != 0) {
            LOG("target %d is gone", pid);
            break;
        }
        for (size_t i = 0; i < hits.size() && !stopping(); i++) {
            uint64_t now = 0;
            if (!memRead(hits[i], &now, size)) continue;
            const uint64_t was = prev[i];
            prev[i] = now;
            if (!settled(known, was, now)) continue;
            bool seen = false;
            for (size_t j = 0; j < reported.size() && !seen; j++) seen = reported[j] == now;
            if (seen) continue;
            reported.push_back(now);
            float asFloat = 0;
            memcpy(&asFloat, &now, 4);
            LOG("%" PRIu64 " -> %" PRIu64 " (float %g) at %#" PRIxPTR,
                known, now, asFloat, hits[i]);
        }
        usleep((useconds_t)intervalMs * 1000);
    }
    LOG("watch stopped, %zu distinct values seen", reported.size());
    return 0;
}

// Runnable on the device: su -c "<nativeLibraryDir>/libengine.so --selftest"
static int selftest() {
    uint8_t needle[8];
    uint8_t buf[64] = {0};
    const int32_t value = 0x1234;
    const int32_t one = 1;
    memcpy(buf + 0, &value, 4);
    memcpy(buf + 4, &one, 4);     // strict pair
    memcpy(buf + 16, &value, 4);  // value, suffix is zero
    memcpy(buf + 34, &value, 4);  // misaligned, must never be reported

    encode("4660", "dword", needle);  // 0x1234
    CHECK(memcmp(needle, &value, 4) == 0);
    encode("0x1234", "dword", needle);
    CHECK(memcmp(needle, &value, 4) == 0);

    std::vector<addr_t> hits;
    matchChunk(buf, sizeof(buf), needle, 4, 1, 0, hits);
    CHECK(hits.size() == 1);
    CHECK(hits[0] == 0);

    hits.clear();
    matchChunk(buf, sizeof(buf), needle, 4, -1, 0, hits);
    CHECK(hits.size() == 2);
    CHECK(hits[0] == 0);
    CHECK(hits[1] == 16);

    // A stack of five. The pattern has to be able to follow the count the sweep
    // really saw, or the one entry that matters is the one entry it skips.
    uint8_t five[16] = {0};
    const int32_t stack = 5;
    memcpy(five + 0, &value, 4);
    memcpy(five + 4, &stack, 4);
    hits.clear();
    matchChunk(five, sizeof(five), needle, 4, 5, 0, hits);
    CHECK(hits.size() == 1 && hits[0] == 0);
    hits.clear();
    matchChunk(five, sizeof(five), needle, 4, 1, 0, hits);
    CHECK(hits.empty());

    // The seam: a strict pair split across two reads. The first read ends at 8
    // and finds nothing; the second starts 4 bytes back and catches it. Without
    // that overlap this match is lost at every 4 MiB boundary.
    uint8_t split[16] = {0};
    memcpy(split + 4, &value, 4);
    memcpy(split + 8, &one, 4);
    hits.clear();
    matchChunk(split, 8, needle, 4, 1, 0, hits);
    CHECK(hits.empty());
    matchChunk(split + 4, 8, needle, 4, 1, 0, hits);
    CHECK(hits.size() == 1);
    CHECK(hits[0] == 4);

    // A float needle finds the float and not the integer that looks like it.
    const float f = 1.5f;
    const int32_t asInt = 1;
    uint8_t fbuf[16] = {0};
    memcpy(fbuf + 0, &asInt, 4);
    memcpy(fbuf + 8, &f, 4);
    encode("1.5", "float", needle);
    hits.clear();
    matchChunk(fbuf, sizeof(fbuf), needle, 4, -1, 0, hits);
    CHECK(hits.size() == 1);
    CHECK(hits[0] == 8);

    // Widths, so a qword needle never gets truncated to an int and a byte scan
    // never reads past its field.
    CHECK(typeSize("byte") == 1 && typeSize("word") == 2 && typeSize("dword") == 4);
    CHECK(typeSize("qword") == 8 && typeSize("float") == 4);
    CHECK(typeSize("nonsense") == 0);
    encode("4294967296", "qword", needle);  // 1 << 32, lost in 4 bytes
    CHECK(needle[4] == 1);

    // Range selection. "rw" is the old behaviour, "so" is where il2cpp keeps
    // static fields, and a device mapping is refused no matter what was asked.
    CHECK(regionWanted("rw-p", "", "rw"));
    CHECK(!regionWanted("r--p", "", "rw"));
    CHECK(!regionWanted("---p", "", "all"));
    CHECK(regionWanted("r--p", "/data/app/x/lib/arm64/libil2cpp.so", "so"));
    CHECK(!regionWanted("rw-p", "[anon:libc_malloc]", "so"));
    CHECK(regionWanted("rw-p", "[anon:libc_malloc]", "anon"));
    CHECK(regionWanted("rw-p", "", "anon"));       // il2cpp's GC mmaps land here
    CHECK(!regionWanted("rw-p", "[heap]", "anon"));
    CHECK(regionWanted("rw-p", "", "unnamed"));
    CHECK(!regionWanted("rw-p", "[heap]", "unnamed"));
    CHECK(!regionWanted("rw-p", "/dev/kgsl-3d0", "all"));
    CHECK(regionWanted("rw-p", "/dev/ashmem/x", "all"));

    // Watch mode's noise filter: nothing is reported on the poll where the value
    // first moves, a counter that keeps climbing is never reported at all, and an
    // address still holding the known value is never reported.
    CHECK(!settled(5, 5, 5));    // untouched
    CHECK(!settled(5, 5, 99));   // just changed, one more poll to confirm
    CHECK(settled(5, 99, 99));   // held its new value, this is the ID we want
    CHECK(!settled(5, 41, 42));  // a counter
    CHECK(!settled(5, 99, 5));   // came back to the default

    // The catalog lookup. A miss must not return the neighbour it landed on -
    // that would name every unrelated int in memory as an item you own.
    std::vector<Item> items;
    const uint32_t ids[] = {11001, 44002, 51006, 1240197};
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
        Item it;
        it.id = ids[i];
        snprintf(it.label, sizeof(it.label), "item%zu", i);
        items.push_back(it);
    }
    std::sort(items.begin(), items.end(), byId);
    CHECK(lookup(items, 11001) != nullptr && lookup(items, 11001)->id == 11001);
    CHECK(lookup(items, 1240197) != nullptr);          // last entry
    CHECK(lookup(items, 44002) != nullptr);            // middle
    CHECK(lookup(items, 44001) == nullptr);            // just below a real id
    CHECK(lookup(items, 44003) == nullptr);            // just above a real id
    CHECK(lookup(items, 1) == nullptr);                // below everything
    CHECK(lookup(items, 0xFFFFFFFF) == nullptr);       // above everything
    std::vector<Item> none;
    CHECK(lookup(none, 44002) == nullptr);             // empty catalog

    // Where a write is allowed to land. A hit in a read-only, file-backed mapping
    // is reachable through /proc/<pid>/mem, but the page belongs to the shared
    // library image, so it takes --force rather than happening by default.
    std::vector<Region> wmaps;
    Region rw = {0x1000, 0x2000, true, false};
    Region ro = {0x2000, 0x3000, false, false};
    Region img = {0x3000, 0x4000, true, true};
    wmaps.push_back(rw);
    wmaps.push_back(ro);
    wmaps.push_back(img);
    CHECK(writableSpan(wmaps, 0x1000, 4));
    CHECK(writableSpan(wmaps, 0x1ffc, 4));   // last aligned dword still inside
    CHECK(!writableSpan(wmaps, 0x1ffe, 4));  // tail crosses into the read-only one
    CHECK(!writableSpan(wmaps, 0x2000, 4));  // read-only
    CHECK(!writableSpan(wmaps, 0x3000, 4));  // writable, but an image or a stack
    CHECK(!writableSpan(wmaps, 0x0800, 4));  // unmapped
    CHECK(!writableSpan(wmaps, 0x4000, 4));  // past the last mapping

    // What a re-scan adds. Anything already held down must not be taken on twice -
    // a duplicate would be written twice a pass and, worse, restored to a snapshot
    // taken after our own patch had already landed on it.
    std::vector<Target> held;
    Target t1 = {0x1010, {0}, true};
    Target t2 = {0x1020, {0}, true};
    held.push_back(t1);
    held.push_back(t2);
    std::vector<addr_t> rehits;
    rehits.push_back(0x1000);   // -> 0x1010 with offset 16, already held
    rehits.push_back(0x1030);   // -> 0x1040, new
    rehits.push_back(0x1030);   // the same hit twice in one scan
    rehits.push_back(0x1010);   // -> 0x1020, already held
    std::vector<addr_t> fresh = freshTargets(held, rehits, 16);
    CHECK(fresh.size() == 1);
    CHECK(fresh[0] == 0x1040);
    CHECK(freshTargets(held, rehits, 0).size() == 2);       // 0x1000 and 0x1030
    CHECK(freshTargets(held, std::vector<addr_t>(), 16).empty());
    std::vector<Target> nothingHeld;
    CHECK(freshTargets(nothingHeld, rehits, 16).size() == 3);

    // The tally that separates an owned item from a catalog row. Two sightings of
    // one id is the signal; a second sighting with the same count must still count,
    // or an item held in two stacks of one looks like a definition.
    Sight s;
    memset(&s, 0, sizeof(s));
    note(s, 1, 0x100);
    CHECK(s.hits == 1 && s.nCounts == 1 && s.counts[0] == 1 && s.addr[0] == 0x100);
    note(s, 1, 0x200);
    CHECK(s.hits == 2 && s.nCounts == 1 && s.addr[0] == 0x100);  // first address wins
    note(s, 5, 0x300);
    CHECK(s.hits == 3 && s.nCounts == 2 && s.counts[1] == 5 && s.addr[1] == 0x300);
    for (int i = 0; i < 10; i++) note(s, (uint32_t)(100 + i), 0x400);
    CHECK(s.nCounts == MAX_COUNTS);  // bounded, never reallocating mid-sweep
    CHECK(s.hits == 13);

    // The run classifier. A real sweep handed back 380 consecutive graffiti
    // definitions on a 32-byte stride and called them an inventory, so the check
    // that matters is that a dense ascending stretch is rejected while a scattered
    // one of the same width survives.
    std::vector<Item> cat;
    for (uint32_t i = 0; i < 4000; i++) {
        Item it;
        it.id = i + 1;                       // catalog position i holds id i+1
        snprintf(it.label, sizeof(it.label), "item %u", it.id);
        cat.push_back(it);
    }
    std::vector<uint32_t> scratch;
    std::vector<Hit> table;
    Hit h;
    h.count = 1;
    for (uint32_t k = 0; k < 40; k++) {      // ids 4000, 4001, 4002 ... on a stride
        h.at = 0x70a71e74 + k * 0x20;
        h.idx = 3999 + k;
        table.push_back(h);
    }
    Shape ts = shapeOf(table, cat, scratch);
    CHECK(ts.distinct == 40 && ts.pairs == 39 && ts.dense == 39);
    CHECK(looksLikeCatalog(ts, table.size()));

    std::vector<Hit> list;
    for (uint32_t k = 0; k < 40; k++) {      // the same width, ids scattered
        h.at = 0x12340000 + k * 0x18;
        h.idx = (uint32_t)((k * 97) % 4000);
        list.push_back(h);
    }
    Shape ls = shapeOf(list, cat, scratch);
    CHECK(ls.distinct == 40);
    CHECK(!looksLikeCatalog(ls, list.size()));
    // Under DENSE_MIN_HITS density proves nothing, so a short ascending run has to
    // survive - an account owning three sequential graffiti is not a table.
    std::vector<Hit> tiny(table.begin(), table.begin() + 3);
    CHECK(!looksLikeCatalog(shapeOf(tiny, cat, scratch), tiny.size()));

    // Runs split on an address gap, and a run that ends must still be classified -
    // the version that buffered everything behind a cap analysed six per cent of
    // the sweep and reported the catalog as the answer.
    Sweep sw;
    for (size_t k = 0; k < list.size(); k++) addHit(sw, list[k], cat);
    Hit far = list[0];
    far.at = 0x12340000 + CLUSTER_GAP + 0x10000;
    addHit(sw, far, cat);
    CHECK(sw.lists.size() == 1);             // the scattered run was kept
    CHECK(sw.runs == 1 && sw.tables == 0);
    CHECK(sw.kept.size() == list.size());
    endRun(sw, cat);
    CHECK(sw.runs == 2);                     // a single hit is a run with no list
    CHECK(sw.lists.size() == 1);

    // The cancel path every sweep now hangs off. A flag that is not there yet is
    // not a stop, and the file turning up is - the app cannot signal a root pid, so
    // if this is wrong the overlay's CLOSE stops meaning anything.
    const char* flagPath = "/data/local/tmp/galda_selftest_stop";
    unlink(flagPath);
    g_stopFile = flagPath;
    CHECK(!stopping());
    int flagFd = open(flagPath, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    CHECK(flagFd >= 0);
    close(flagFd);
    CHECK(stopping());
    unlink(flagPath);
    CHECK(!stopping());
    g_stopFile = nullptr;

    LOG("selftest ok");
    return 0;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc == 2 && strcmp(argv[1], "--selftest") == 0) return selftest();

    // Every discovery mode takes <package> <arg> <stopFile>; only the patch mode
    // needs a fourth. Sliding the argument window over the mode keyword keeps
    // that as one parser instead of four.
    char** a = argv + 1;
    int n = argc - 1;
    enum Mode { PATCH, WATCH, INVENTORY, PROBE } mode = PATCH;
    if (n > 0 && strcmp(a[0], "--watch") == 0) mode = WATCH;
    else if (n > 0 && strcmp(a[0], "--inventory") == 0) mode = INVENTORY;
    else if (n > 0 && strcmp(a[0], "--probe") == 0) mode = PROBE;
    if (mode != PATCH) { a++; n--; }
    const int fixed = mode == PATCH ? 4 : 3;
    if (n < fixed) {
        LOG("usage: %s <package> <findValue> <writeValue> <stopFile> [options]", argv[0]);
        LOG("       %s --watch <package> <findValue> <stopFile> [options]", argv[0]);
        LOG("       %s --inventory <package> <idFile> <stopFile> [options]", argv[0]);
        LOG("       %s --probe <package> <findValue> <stopFile> [options]", argv[0]);
        LOG("       %s --selftest", argv[0]);
        LOG("options: --loose --force --once --region NAME --offset N --type NAME"
            " --interval MS --rescan MS --around N --follow N");
        LOG("regions: rw all anon unnamed so heap stack bss");
        LOG("types:   byte word dword qword float");
        return 2;
    }

    const char* package = a[0];
    const char* findText = a[1];
    const char* writeText = mode == PATCH ? a[2] : "";
    // Only the global is used from here on, so there is no second copy to keep in
    // step with it.
    g_stopFile = mode == PATCH ? a[3] : a[2];

    const char* region = "rw";
    const char* type = "dword";
    long offset = 0;
    long around = 64;
    int intervalMs = 500;
    int rescanMs = 4000;
    // The dword expected after the needle. 1 is the stack count of a single item,
    // which is what the pattern used to hardcode; --follow N is how a caller that
    // knows the real count (five of one graffiti reads `id 05 00 00 00`) says so.
    int64_t follow = 1;
    bool force = false;
    bool once = false;
    for (int i = fixed; i < n; i++) {
        if (strcmp(a[i], "--loose") == 0) { follow = -1; continue; }
        if (strcmp(a[i], "--force") == 0) { force = true; continue; }
        if (strcmp(a[i], "--once") == 0) { once = true; continue; }
        const char* flag = a[i];
        if (i + 1 >= n) {
            LOG("%s needs a value", flag);
            return 2;
        }
        const char* v = a[++i];
        if (strcmp(flag, "--region") == 0) region = v;
        else if (strcmp(flag, "--type") == 0) type = v;
        else if (strcmp(flag, "--offset") == 0) offset = strtol(v, nullptr, 0);
        else if (strcmp(flag, "--around") == 0) around = strtol(v, nullptr, 0);
        else if (strcmp(flag, "--interval") == 0) intervalMs = (int)strtol(v, nullptr, 10);
        else if (strcmp(flag, "--rescan") == 0) rescanMs = (int)strtol(v, nullptr, 10);
        else if (strcmp(flag, "--follow") == 0) follow = strtoll(v, nullptr, 0);
        else {
            LOG("unknown option %s", flag);
            return 2;
        }
    }

    const size_t size = typeSize(type);
    if (size == 0) {
        LOG("unknown type %s - byte|word|dword|qword|float", type);
        return 2;
    }
    if (intervalMs < 10) intervalMs = 10;  // a tighter loop only burns battery
    // A full re-sweep costs about what the first scan cost, so it is not something
    // to run every pass. 0 turns it off and pins whatever the first scan found.
    if (rescanMs < 0) rescanMs = 0;
    if (rescanMs > 0 && rescanMs < 1000) rescanMs = 1000;
    if (around < 16) around = 16;
    if (around > 4096) around = 4096;      // a dump nobody can read is not a dump
    if (getuid() != 0) {
        LOG("нет рута (uid %d) — /proc/<pid>/mem чужого приложения не откроется", getuid());
        return 3;
    }

    // The inventory sweep reads its needles from a file, so the value guards
    // below do not apply to it.
    std::vector<Item> items;
    if (mode == INVENTORY) {
        items = loadItems(findText);
        if (items.empty()) return 2;
    } else {
        uint8_t probeNeedle[8];
        encode(findText, type, probeNeedle);
        uint64_t v = 0;
        memcpy(&v, probeNeedle, size);
        const bool broad = strcmp(region, "rw") == 0 || strcmp(region, "all") == 0;
        if (v == 0) {
            LOG("искать 0 бесполезно — под него подходит каждое обнулённое поле в процессе;"
                " возьми скин, который у тебя есть, или дотянись до поля через --offset");
            return 4;
        }
        if (follow < 0 && broad && v < 16) {
            LOG("%" PRIu64 " слишком частое значение для свободного поиска по %s —"
                " включи строгий поиск или сузь до --region anon / --region so", v, region);
            return 4;
        }
    }

    uint8_t needle[8], patch[8];
    encode(findText, type, needle);
    encode(writeText, type, patch);
    uint64_t findValue = 0;
    memcpy(&findValue, needle, size);

    signal(SIGTERM, onSignal);
    signal(SIGINT, onSignal);

    LOG("жду %s", package);
    pid_t pid = -1;
    while (pid < 0 && !stopping()) {
        pid = findPid(package);
        if (pid < 0) usleep(500000);
    }
    if (pid < 0) {
        LOG("остановлен раньше, чем запустился %s", package);
        return 0;
    }

    char memPath[64];
    snprintf(memPath, sizeof(memPath), "/proc/%d/mem", pid);
    g_mem = open(memPath, O_RDWR);
    if (g_mem < 0) {
        LOG("не могу открыть %s: %s", memPath, strerror(errno));
        return 3;
    }
    LOG("pid %d", pid);

    if (mode == WATCH) {
        int rc = watch(pid, needle, size, follow, region, intervalMs);
        close(g_mem);
        return rc;
    }
    if (mode == INVENTORY) {
        int rc = inventory(pid, items, region);
        close(g_mem);
        return rc;
    }
    if (mode == PROBE) {
        int rc = probe(pid, needle, size, follow, region, around);
        close(g_mem);
        return rc;
    }

    if (follow >= 0) {
        LOG("ищу в %s значение %" PRIu64 " (%s), а следом %" PRId64, region, findValue,
            type, follow);
    } else {
        LOG("ищу в %s значение %" PRIu64 " (%s, свободный поиск)", region, findValue, type);
    }
    std::vector<addr_t> hits = scan(pid, needle, size, follow, region);
    if (hits.empty()) {
        LOG("в %s совпадений нет — не то значение, или инвентарь ещё не загружен", region);
        close(g_mem);
        return 5;
    }
    if (hits.size() >= MAX_HITS) {
        LOG("совпадений %zu и больше — слишком много, чтобы писать наугад; сузь --region"
            " или --offset", hits.size());
        close(g_mem);
        return 6;
    }
    // Resolve write addresses, drop the ones we must not touch, remember what was
    // there. Re-scans below feed the same routine, so a copy the game creates ten
    // minutes in gets the same treatment as the first one.
    std::vector<Region> maps;
    if (!force) maps = regions(pid, "all");
    std::vector<Target> targets;
    size_t skippedRO = 0;
    adopt(targets, hits, offset, size, force, maps, &skippedRO);
    if (skippedRO) {
        LOG("пропускаю %zu совпадени(й) в образе библиотеки, в стеке или на"
            " read-only странице — это каталог предметов или живой кадр вызова, а не"
            " твой инвентарь; --force пишет и туда", skippedRO);
    }
    if (targets.empty()) {
        LOG("писать некуда — ни одного безопасного адреса не осталось");
        close(g_mem);
        return 6;
    }

    if (once) {
        size_t wrote = 0;
        for (size_t i = 0; i < targets.size(); i++) {
            if (memWrite(targets[i].addr, patch, size)) wrote++;
        }
        whereTargets(pid, targets);
        LOG("записал %s в %zu из %zu адрес(ов) один раз — значение остаётся, открой"
            " лоадаут и надень скин", writeText, wrote, targets.size());
        close(g_mem);
        return wrote ? 0 : 6;
    }

    LOG("%zu target(s), writing %s at +%ld every %d ms, re-scanning every %d ms",
        targets.size(), writeText, offset, intervalMs, rescanMs);

    long sinceRescan = 0;
    while (!stopping()) {
        if (kill(pid, 0) != 0) {
            LOG("target %d is gone", pid);
            break;
        }
        // A write that fails means the mapping went away. Drop it instead of
        // treating it as fatal - the re-scan is what replaces it.
        for (size_t i = 0; i < targets.size();) {
            if (memWrite(targets[i].addr, patch, size)) {
                i++;
            } else {
                targets.erase(targets.begin() + (std::ptrdiff_t)i);
            }
        }
        usleep((useconds_t)intervalMs * 1000);
        sinceRescan += intervalMs;
        if (rescanMs <= 0 || sinceRescan < rescanMs) continue;
        sinceRescan = 0;

        // Let go of anything holding a third value. Our patch means we are winning
        // the race; the snapshot means the game reset the field and we are still on
        // the right one. Anything else is memory the allocator handed to an unrelated
        // object after the list moved, and continuing to write a skin id into that is
        // how a patcher corrupts a client instead of dressing up a gun.
        uint8_t live[8];
        for (size_t i = 0; i < targets.size();) {
            bool keep = memRead(targets[i].addr, live, size) &&
                        (memcmp(live, patch, size) == 0 ||
                         (targets[i].saved && memcmp(live, targets[i].original, size) == 0));
            if (keep) i++;
            else targets.erase(targets.begin() + (std::ptrdiff_t)i);
        }

        // Mappings the game did not have when we started - a rebuilt list often
        // lands in one, and judging it against the old map would reject every
        // address in it as unwritable.
        if (!force) maps = regions(pid, "all");
        // Only the values still holding the original id turn up here: the copies we
        // already patched read back as the skin, so they cannot match twice.
        hits = scan(pid, needle, size, follow, region);
        size_t added = adopt(targets, hits, offset, size, force, maps, nullptr);
        if (added) LOG("+%zu new copy/copies of the list, %zu target(s)", added, targets.size());
        if (targets.empty()) {
            LOG("nothing left to hold - waiting for the game to rebuild the list");
        }
    }

    // Put the original back only where our value is still sitting there. If the
    // game has written something else since, restoring a stale snapshot over it is
    // the destructive move, not the tidy one.
    size_t undone = 0;
    uint8_t now[8];
    for (size_t i = 0; i < targets.size(); i++) {
        if (!targets[i].saved || !memRead(targets[i].addr, now, size)) continue;
        if (memcmp(now, patch, size) != 0) continue;
        if (memWrite(targets[i].addr, targets[i].original, size)) undone++;
    }
    LOG("engine stopped, %zu of %zu target(s) restored", undone, targets.size());
    close(g_mem);
    return 0;
}
