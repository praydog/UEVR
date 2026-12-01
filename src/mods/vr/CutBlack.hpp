#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

namespace cutblack {

enum class Mode : uint32_t {
    Off = 0,
    Gdet = 1,
    Gsel = 2,
};

inline const char* mode_name(Mode m) {
    switch (m) {
    case Mode::Gdet: return "gdet";
    case Mode::Gsel: return "gsel";
    default: return "off";
    }
}

struct CutRing {
    static constexpr size_t N = 64;
    struct Entry {
        std::atomic<uint32_t> frame{0};
        std::atomic<uint8_t> cut{0};
    };
    std::array<Entry, N> entries{};

    void record(uint32_t frame, bool cut) {
        auto& e = entries[frame % N];
        e.cut.store(cut ? 1 : 0, std::memory_order_relaxed);
        e.frame.store(frame, std::memory_order_release);
    }

    bool cut_at(uint32_t frame) const {
        const auto& e = entries[frame % N];
        return e.frame.load(std::memory_order_acquire) == frame && e.cut.load(std::memory_order_relaxed) != 0;
    }

    int frames_since_cut(uint32_t frame, int max_back) const {
        for (int d = 0; d <= max_back && (uint32_t)d <= frame; ++d) {
            if (cut_at(frame - (uint32_t)d)) {
                return d;
            }
        }
        return -1;
    }
};

inline uint64_t now_us() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

constexpr uint64_t GATE_STALE_US = 2000000;

inline bool gate_armed(uint64_t t_us, uint64_t last_gt_us, uint64_t last_nonplayer_us, int gate_s) {
    if (gate_s <= 0) {
        return true;
    }
    if (last_gt_us == 0 || t_us < last_gt_us || t_us - last_gt_us > GATE_STALE_US) {
        return true;
    }
    if (last_nonplayer_us == 0) {
        return false;
    }
    return t_us < last_nonplayer_us || t_us - last_nonplayer_us <= (uint64_t)gate_s * 1000000ull;
}

inline int64_t pose_frame_for(int64_t last_real, uint32_t cur_frame, uint32_t queue_size) {
    if (last_real < 0 || last_real >= (int64_t)cur_frame) {
        return -1;
    }
    if ((uint64_t)(cur_frame - (uint32_t)last_real) >= (uint64_t)queue_size) {
        return -1;
    }
    return last_real;
}

struct State {
    std::atomic<uint32_t> mode{(uint32_t)Mode::Off};
    std::atomic<int> gsel_cap{3};
    std::atomic<int> gsel_gate_s{10};
    std::atomic<int> gsel_sync{0};
    std::atomic<uint64_t> gate_last_gt_us{0};
    std::atomic<uint64_t> gate_last_nonplayer_us{0};
    std::atomic<uint64_t> gate_armed_presents{0};
    std::atomic<uint64_t> gate_closed_presents{0};
    std::atomic<uint32_t> swapchain_epoch{0};
    std::atomic<bool> pending_cut{false};
    std::atomic<uint64_t> gsel_records{0};
    std::atomic<uint64_t> gsel_src_black{0};
    std::atomic<uint64_t> gsel_holds{0};
    std::atomic<uint64_t> gsel_capped{0};
    std::atomic<uint64_t> gsel_sub_black{0};
    std::atomic<uint64_t> gsel_bad{0};
    std::atomic<uint64_t> gsel_skipped{0};
    std::atomic<uint32_t> gsel_max_run{0};
    std::atomic<uint64_t> gsel_sync_waits{0};
    std::atomic<uint64_t> gsel_sync_wait_us{0};
    std::atomic<uint64_t> gsel_sync_holds{0};
    std::atomic<uint64_t> gsel_sync_unknown{0};
    CutRing ring{};

    Mode get_mode() const { return (Mode)mode.load(std::memory_order_acquire); }
};

inline State& state() {
    static State s{};
    return s;
}

inline void parse_spec(std::string_view spec, State& st) {
    if (spec.empty()) {
        return;
    }

    auto next_tok = [&](size_t& pos) -> std::string_view {
        while (pos < spec.size() && (spec[pos] == ',' || spec[pos] == ' ' || spec[pos] == '\t')) {
            ++pos;
        }
        const size_t start = pos;
        while (pos < spec.size() && spec[pos] != ',' && spec[pos] != ' ' && spec[pos] != '\t') {
            ++pos;
        }
        return spec.substr(start, pos - start);
    };

    size_t pos = 0;
    const auto tok0 = next_tok(pos);
    if (tok0 == "gsel") {
        st.mode.store((uint32_t)Mode::Gsel, std::memory_order_release);
    } else if (tok0 == "gdet") {
        st.mode.store((uint32_t)Mode::Gdet, std::memory_order_release);
    } else {
        st.mode.store((uint32_t)Mode::Off, std::memory_order_release);
        return;
    }

    auto parse_int = [](std::string_view t, int def, int lo, int hi) {
        if (t.empty()) {
            return def;
        }
        std::string tmp{t};
        char* end = nullptr;
        long v = std::strtol(tmp.c_str(), &end, 10);
        if (end == tmp.c_str()) {
            return def;
        }
        return v < lo ? lo : (v > hi ? hi : (int)v);
    };

    const auto tok1 = next_tok(pos);
    const auto tok2 = next_tok(pos);
    const auto tok3 = next_tok(pos);
    if (!tok1.empty()) {
        st.gsel_cap.store(parse_int(tok1, 3, 0, 12), std::memory_order_release);
    }
    if (!tok2.empty()) {
        st.gsel_gate_s.store(parse_int(tok2, 10, 0, 60), std::memory_order_release);
    }
    if (tok3 == "sync" || tok3 == "1") {
        st.gsel_sync.store(1, std::memory_order_release);
    }
}

inline bool active() {
    static const bool s_active = []() {
        char buf[128]{};
        const auto n = GetEnvironmentVariableA("UEVR_CUTBLACK", buf, sizeof(buf));
        if (n == 0 || n >= sizeof(buf)) {
            return false;
        }
        parse_spec(std::string_view{buf, n}, state());
        return state().get_mode() != Mode::Off;
    }();
    return s_active;
}

inline const std::string& player_prefix() {
    static const std::string s_prefix = []() -> std::string {
        char buf[128]{};
        const auto n = GetEnvironmentVariableA("UEVR_CUTBLACK_PLAYER_PREFIX", buf, sizeof(buf));
        return (n > 0 && n < sizeof(buf)) ? std::string{buf, n} : std::string{};
    }();
    return s_prefix;
}

}
