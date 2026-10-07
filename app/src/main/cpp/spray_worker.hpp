#pragma once

// 0.39.2 WeaponController multipliers from the matching local reference layout.
// Keep weapon tuning reversible; never repeatedly multiply our own last write.
struct SprayState {
    addr_t weapon = 0, klass = 0, properties = 0, recoil = 0;
    float original[2]{}, applied[2]{};
    bool changed[2]{};
};
static SprayState spray_state;
static int spray_fd = -1;

static bool spray_identity(const SprayState& s) {
    addr_t klass = 0, properties = 0, recoil = 0;
    return s.weapon && read_mem(s.weapon, klass) && klass == s.klass &&
        read_mem(s.weapon + 0xA8, properties) && properties == s.properties &&
        read_mem(s.weapon + 0x160, recoil) && recoil == s.recoil;
}
static bool spray_restore() {
    auto& s = spray_state;
    addr_t klass = 0, properties = 0, recoil = 0;
    // Unreadable memory is not proof that the saved object was replaced.
    if (s.weapon && (!read_mem(s.weapon, klass) ||
        !read_mem(s.weapon + 0xA8, properties) || !read_mem(s.weapon + 0x160, recoil))) return false;
    if (s.weapon && klass == s.klass && properties == s.properties && recoil == s.recoil) {
        for (int i = 0; i < 2; i++) if (s.changed[i]) {
            float current = 0;
            if (!read_mem(s.weapon + 0x240 + 4*i, current)) return false;
            // A value replaced by the game belongs to the game again.
            if (memcmp(&current, &s.applied[i], 4) == 0) {
                ssize_t written = spray_fd < 0 ? -1 :
                    pwrite(spray_fd, &s.original[i], 4, s.weapon + 0x240 + 4*i);
                if (written > 0) memcpy(&s.applied[i], &s.original[i], (size_t)written);
                if (written != 4) return false;
            }
            s.changed[i] = false;
        }
    }
    s = {};
    if (spray_fd >= 0) close(spray_fd);
    spray_fd = -1;
    return true;
}
static void spray_tick(addr_t base, pid_t pid) {
    if (!aim_config.spray || !base || pid <= 0 || aim_config.spray_percent <= 0) {
        if (!spray_restore()) aim_report("Спрей: восстановление ожидает доступ к памяти");
        return;
    }
    addr_t pm = player_manager(base), local = 0, root = 0, weapon = 0, props = 0, recoil = 0, klass = 0;
    int weapon_id = 0;
    if (!pm || !read_mem(pm + PM_LOCAL, local) || !pointer(local) || !healthy(local) ||
        !read_mem(local + 0x88, root) || !pointer(root) ||
        !read_mem(root + 0xA0, weapon) || !pointer(weapon) ||
        !read_mem(weapon, klass) || !pointer(klass) ||
        !read_mem(weapon + 0xA8, props) || !pointer(props) ||
        !read_mem(props + 0x18, weapon_id) || weapon_id < 1 || weapon_id > 69 ||
        !read_mem(weapon + 0x160, recoil) || !pointer(recoil)) {
        spray_restore();
        aim_report("Спрей: ожидаю оружие и данные отдачи 0.39.2"); return;
    }
    auto& s = spray_state;
    if (s.weapon && (s.weapon != weapon || s.klass != klass || s.properties != props || s.recoil != recoil)) {
        if (!spray_restore()) return;
    }
    float current[2]{};
    if (!read_mem(weapon + 0x240, current) || !std::isfinite(current[0]) || !std::isfinite(current[1]) ||
        current[0] < 0 || current[1] < 0 || current[0] > 10 || current[1] > 10) {
        spray_restore(); aim_report("Спрей: множители отдачи не соответствуют ожидаемому формату"); return;
    }
    if (!s.weapon) {
        s.weapon = weapon; s.klass = klass; s.properties = props; s.recoil = recoil;
        for (int i = 0; i < 2; i++) s.original[i] = current[i];
    }
    float scale = 1.f - std::clamp(aim_config.spray_percent, 0.f, 100.f) * .01f;
    float wanted[2]{};
    for (int i = 0; i < 2; i++) {
        if (!s.changed[i] || memcmp(&current[i], &s.applied[i], 4) != 0) s.original[i] = current[i];
        wanted[i] = s.original[i] * scale;
    }
    // Stable multipliers need no write-time identity/health pass or writable fd.
    if (wanted[0] == current[0] && wanted[1] == current[1]) return;
    if (spray_fd < 0) {
        char path[64]; snprintf(path, sizeof path, "/proc/%d/mem", pid);
        spray_fd = open(path, O_WRONLY);
        if (spray_fd < 0) { aim_report("Спрей: нет доступа на запись"); return; }
    }
    addr_t check_local = 0, check_root = 0, check_weapon = 0;
    if (!read_mem(pm + PM_LOCAL, check_local) || check_local != local || !healthy(local) ||
        !read_mem(local + 0x88, check_root) || check_root != root ||
        !read_mem(root + 0xA0, check_weapon) || check_weapon != weapon || !spray_identity(s)) return;
    for (int i = 0; i < 2; i++) {
        if (wanted[i] == current[i]) continue;
        ssize_t written = pwrite(spray_fd, &wanted[i], 4, weapon + 0x240 + 4*i);
        // Keep the previous successful value on failure; track actual partial bytes.
        if (written > 0) {
            s.applied[i] = current[i];
            memcpy(&s.applied[i], &wanted[i], (size_t)written);
            s.changed[i] = true;
        }
        if (written != 4) {
            spray_restore(); aim_report("Спрей: запись множителей не удалась"); return;
        }
    }
}

// Bullet-tracer fire signal. Reuses the local-weapon resolve (same chain as spray).
// The magazine round count lives at weapon+0x224 (drains per shot, refills on reload);
// bolt guns cycle the chambered round at +0x220 (1->0 each shot). A drop in either is
// a shot fired, which lights the tracer window that make_frame reads.
static uint64_t g_shot_flash_until = 0;
static void shot_tick(addr_t base) {
    if (!base) return;
    addr_t pm = player_manager(base), local = 0, root = 0, weapon = 0;
    if (!pm || !read_mem(pm + PM_LOCAL, local) || !pointer(local) ||
        !read_mem(local + 0x88, root) || !pointer(root) ||
        !read_mem(root + 0xA0, weapon) || !pointer(weapon)) return;
    int32_t mag = 0, chamber = 0;
    if (!read_mem(weapon + 0x224, mag) || !read_mem(weapon + 0x220, chamber)) return;
    static addr_t tracked = 0;
    static int32_t mag_prev = 0, chamber_prev = 0;
    // Rebaseline on a weapon swap so the switch itself never reads as a shot.
    if (tracked != weapon) { tracked = weapon; mag_prev = mag; chamber_prev = chamber; return; }
    bool fired = (mag >= 0 && mag < mag_prev && mag_prev - mag <= 12) ||
                 (chamber == 0 && chamber_prev == 1);
    if (fired) {
        g_shot_flash_until = elapsed_ms() + 150;
        static uint64_t last_log = 0;
        if (elapsed_ms() - last_log > 700) { puts("Трейсер: выстрел зафиксирован"); last_log = elapsed_ms(); }
    }
    mag_prev = mag; chamber_prev = chamber;
}
