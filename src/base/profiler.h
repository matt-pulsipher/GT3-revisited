#pragma once

// Hierarchical frame profiler: RAII scopes form a call tree with inclusive and exclusive
// time, rolled up into budget groups. Scope and group names are kept for the profiler's
// lifetime, so use stable names (normally string literals), never per-frame dynamic text.
//
// Zero GPU, audio, or disc dependencies. Scope capture is main-thread only; calls from other
// threads are ignored safely. When disabled, enter_scope() / end_frame() take a relaxed
// atomic check and do no clock reads or allocations. The app's coarse Render scope means
// CPU-side frame composition (screens, overlays, screenshot/readback and gamma completion);
// it does not include GPU execution, presentation, or pacing sleep.

#include "base/bytes.h"

#include <atomic>
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace gt3r {

class Profiler {
public:
    static constexpr u32 kNoNode = 0xFFFFFFFFu;
    static constexpr u32 kNoGroup = 0xFFFFFFFFu;

    using ClockFn = std::function<u64()>;

    struct Node {
        u32 id = 0;
        u32 parent = kNoNode;
        u32 first_child = kNoNode;
        u32 last_child = kNoNode;
        u32 next_sibling = kNoNode;
        u32 group_id = 0;
        std::string name;

        // Current in-flight frame (zeroed on end_frame after snapshotting).
        u64 cur_calls = 0;
        u64 cur_inclusive_ns = 0;
        u64 cur_exclusive_ns = 0;

        // Last completed frame.
        u64 last_calls = 0;
        u64 last_inclusive_ns = 0;
        u64 last_exclusive_ns = 0;

        // Session totals since the profiler was constructed.
        u64 total_calls = 0;
        u64 total_inclusive_ns = 0;
        u64 total_exclusive_ns = 0;

        // Recursion depth on the active call stack (0 when inactive).
        u32 active_count = 0;
    };

    struct BudgetGroup {
        u32 id = 0;
        std::string name;
        u64 last_frame_ns = 0;
        u64 total_ns = 0;
    };

    struct ScopeToken {
        u64 id = 0;
        bool active() const { return id != 0; }
    };

    explicit Profiler(ClockFn clock = {});

    // Enable / disable capture. The disabled fast path is a single relaxed atomic load.
    void set_enabled(bool enabled) noexcept { enabled_.store(enabled, std::memory_order_relaxed); }
    bool enabled() const noexcept { return enabled_.load(std::memory_order_relaxed); }

    // Bind the profiler to the calling thread (defaults to the thread that constructed it).
    void bind_current_thread() noexcept { owner_thread_ = std::this_thread::get_id(); }

    // Frame lifecycle. begin_frame() + end_frame() measure work inside the frame and exclude
    // sleep/pacing between frames. end_frame() unwinds any scopes still open.
    void begin_frame();
    void end_frame();

    // Scope entry / exit (prefer RAII ProfileScope).
    ScopeToken enter_scope(std::string_view name, std::string_view group = "Other");
    void exit_scope(ScopeToken token);

    // Tree, group, and frame queries. Node and group ids are stable indices into nodes() and
    // budget_groups(); kNoNode / kNoGroup mean not found.
    u64 frame_count() const { return frame_count_; }
    u64 last_frame_ns() const { return last_frame_ns_; }
    double last_frame_ms() const { return double(last_frame_ns_) / 1e6; }
    const std::vector<Node>& nodes() const { return nodes_; }
    const std::vector<BudgetGroup>& budget_groups() const { return groups_; }
    u32 find_node(std::string_view name, u32 parent = 0) const;
    u32 find_path(std::string_view path) const; // slash-separated, e.g. "Render/Draw"
    u32 find_budget_group(std::string_view name) const;

    // Hierarchical last-frame and session-average report for logs and tools.
    std::string format_report() const;

private:
    struct ActiveFrame {
        u32 node_id = 0;
        u64 start_ns = 0;
        u64 children_ns = 0;
        u64 token_id = 0;
    };

    u64 now_ns() const;
    void end_frame_at(u64 now);
    u32 register_budget_group(std::string_view name);
    u32 find_child(u32 parent_id, std::string_view name) const;
    u32 create_child(u32 parent_id, std::string_view name, u32 group_id);
    u32 find_active_ancestor(std::string_view name) const;
    void pop_frame(u64 now);
    void append_report_node(u32 node_id, u32 depth, double frame_avg_ms, std::string& out) const;

    std::atomic<bool> enabled_{false};
    std::thread::id owner_thread_;
    ClockFn clock_;

    u64 next_token_id_ = 1;
    bool frame_open_ = false;
    u64 frame_start_ns_ = 0;
    u64 root_children_ns_ = 0;
    u64 frame_count_ = 0;
    u64 last_frame_ns_ = 0;

    std::vector<Node> nodes_;
    std::vector<BudgetGroup> groups_;
    std::vector<ActiveFrame> stack_;
};

// Process-wide main-thread profiler used by PROFILE_SCOPE.
Profiler& global_profiler();

// RAII scope guard. Inactive when the profiler is disabled or the calling thread is not the
// profiler's thread; a scope unwound by end_frame() has a harmless stale-token destructor.
class ProfileScope {
public:
    explicit ProfileScope(std::string_view name, std::string_view group = "Other",
                          Profiler& profiler = global_profiler())
        : profiler_(&profiler), token_(profiler.enter_scope(name, group)) {}

    ~ProfileScope() noexcept {
        if (token_.active()) profiler_->exit_scope(token_);
    }

    ProfileScope(const ProfileScope&) = delete;
    ProfileScope& operator=(const ProfileScope&) = delete;
    ProfileScope(ProfileScope&&) = delete;
    ProfileScope& operator=(ProfileScope&&) = delete;

private:
    Profiler* profiler_;
    Profiler::ScopeToken token_;
};

} // namespace gt3r

#define GT3R_PROFILE_CAT_IMPL(a, b) a##b
#define GT3R_PROFILE_CAT(a, b) GT3R_PROFILE_CAT_IMPL(a, b)

// Accepts (name), (name, group), or (name, group, profiler).
#define PROFILE_SCOPE(...) ::gt3r::ProfileScope GT3R_PROFILE_CAT(_gt3r_prof_scope_, __LINE__)(__VA_ARGS__)
