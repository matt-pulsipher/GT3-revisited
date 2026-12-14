// Hierarchical frame profiler (base/profiler.h): scopes, recursion, budget groups,
// frame unwinding, and tree reports. No game data.

#include "test_framework.h"

#include "base/profiler.h"

#include <cmath>
#include <functional>
#include <string>
#include <thread>

using namespace gt3r;

namespace {

constexpr u64 kMs = 1'000'000ull;

bool near(double a, double b, double eps = 1e-4) { return std::fabs(a - b) <= eps; }

const Profiler::Node* node_at(const Profiler& prof, std::string_view path) {
    const u32 id = prof.find_path(path);
    return id == Profiler::kNoNode ? nullptr : &prof.nodes()[id];
}

} // namespace

TEST(profiler_disabled_noop) {
    u64 now = 100 * kMs;
    int clock_calls = 0;
    Profiler prof([&] {
        ++clock_calls;
        return now;
    });
    CHECK(!prof.enabled());

    prof.begin_frame();
    {
        PROFILE_SCOPE("Update", "Update", prof);
        now += 5 * kMs;
    }
    prof.end_frame();

    CHECK(clock_calls == 0);
    CHECK(prof.frame_count() == 0);
    CHECK(prof.nodes().size() == 1); // Frame root only

    // Enabling inside an inactive scope must not cause an unmatched exit when it destructs.
    {
        ProfileScope outer("Outer", "Update", prof);
        prof.set_enabled(true);
        now += 2 * kMs;
    }
    CHECK(prof.find_path("Outer") == Profiler::kNoNode);
}

TEST(profiler_nested_inclusive_exclusive) {
    u64 now = 0;
    Profiler prof([&] { return now; });
    prof.set_enabled(true);

    prof.begin_frame();
    now += 1 * kMs; // 1 ms unprofiled pre-work
    {
        PROFILE_SCOPE("Update", "Update", prof);
        now += 1 * kMs; // Update self
        {
            PROFILE_SCOPE("SimTicks", "Sim", prof);
            now += 2 * kMs; // SimTicks self
            {
                PROFILE_SCOPE("Particles", "Particles", prof);
                now += 1 * kMs;
            }
        }
    }
    {
        PROFILE_SCOPE("Render", "Render", prof);
        {
            PROFILE_SCOPE("EnvCube", "EnvCube", prof);
            now += 2 * kMs;
        }
        {
            PROFILE_SCOPE("Car", "Render", prof);
            PROFILE_SCOPE("Draw", "Render", prof);
            now += 3 * kMs;
        }
        {
            PROFILE_SCOPE("Track", "Render", prof);
            PROFILE_SCOPE("Draw", "Render", prof);
            now += 4 * kMs;
        }
        now += 1 * kMs; // Render self
    }
    now += 1 * kMs; // 1 ms unprofiled post-work
    prof.end_frame();

    CHECK(prof.frame_count() == 1);
    CHECK(prof.last_frame_ns() == 16 * kMs);

    const Profiler::Node& root = prof.nodes()[0];
    CHECK(root.last_inclusive_ns == 16 * kMs);
    CHECK(root.last_exclusive_ns == 2 * kMs); // 1 ms pre + 1 ms post

    const Profiler::Node *upd = node_at(prof, "Update"), *ticks = node_at(prof, "Update/SimTicks");
    const Profiler::Node *part = node_at(prof, "Update/SimTicks/Particles"), *rnd = node_at(prof, "Render");
    const Profiler::Node *env = node_at(prof, "Render/EnvCube"), *car_draw = node_at(prof, "Render/Car/Draw");
    const Profiler::Node* track_draw = node_at(prof, "Render/Track/Draw");
    CHECK(upd && ticks && part && rnd && env && car_draw && track_draw);
    CHECK(car_draw != track_draw); // same name under different parents -> distinct nodes
    if (!upd || !ticks || !part || !rnd || !env || !car_draw || !track_draw) return;

    CHECK(upd->last_inclusive_ns == 4 * kMs && upd->last_exclusive_ns == 1 * kMs);
    CHECK(ticks->last_inclusive_ns == 3 * kMs && ticks->last_exclusive_ns == 2 * kMs);
    CHECK(part->last_inclusive_ns == 1 * kMs && part->last_exclusive_ns == 1 * kMs);
    CHECK(rnd->last_inclusive_ns == 10 * kMs && rnd->last_exclusive_ns == 1 * kMs);
    CHECK(env->last_inclusive_ns == 2 * kMs && env->last_exclusive_ns == 2 * kMs);
    CHECK(car_draw->last_inclusive_ns == 3 * kMs && track_draw->last_inclusive_ns == 4 * kMs);

    // Conservation law: exclusive time across all nodes (including the root) is the frame time.
    u64 sum_excl = 0;
    for (const Profiler::Node& n : prof.nodes()) sum_excl += n.last_exclusive_ns;
    CHECK(sum_excl == prof.last_frame_ns());
}

TEST(profiler_repeated_scopes_reuse_nodes) {
    u64 now = 0;
    Profiler prof([&] { return now; });
    prof.set_enabled(true);

    auto frame = [&](u64 ms) {
        prof.begin_frame();
        {
            PROFILE_SCOPE("Update", "Update", prof);
            now += ms * kMs;
        }
        prof.end_frame();
    };
    frame(2);
    const size_t node_count = prof.nodes().size();
    const size_t group_count = prof.budget_groups().size();
    frame(4);

    CHECK(prof.nodes().size() == node_count);
    CHECK(prof.budget_groups().size() == group_count);
    const Profiler::Node* n = node_at(prof, "Update");
    CHECK(n != nullptr);
    if (!n) return;
    CHECK(n->last_inclusive_ns == 4 * kMs && n->total_calls == 2);
    CHECK(n->total_inclusive_ns == 6 * kMs && n->total_exclusive_ns == 6 * kMs);
    CHECK(prof.nodes()[0].total_inclusive_ns == 6 * kMs);
}

TEST(profiler_repeated_invocations_same_frame) {
    u64 now = 0;
    Profiler prof([&] { return now; });
    prof.set_enabled(true);

    prof.begin_frame();
    {
        PROFILE_SCOPE("Piece", "Update", prof);
        now += 2 * kMs;
    }
    now += 1 * kMs; // unprofiled gap belongs to the frame root
    {
        PROFILE_SCOPE("Piece", "Update", prof);
        now += 3 * kMs;
    }
    prof.end_frame();

    const Profiler::Node* n = node_at(prof, "Piece");
    CHECK(n != nullptr);
    if (!n) return;
    CHECK(n->last_calls == 2 && n->last_inclusive_ns == 5 * kMs && n->last_exclusive_ns == 5 * kMs);
    CHECK(prof.nodes()[0].last_exclusive_ns == 1 * kMs);
}

TEST(profiler_manual_out_of_order_exit) {
    u64 now = 0;
    Profiler prof([&] { return now; });
    prof.set_enabled(true);

    prof.begin_frame();
    const Profiler::ScopeToken outer = prof.enter_scope("Outer", "Update");
    now += 1 * kMs;
    const Profiler::ScopeToken inner = prof.enter_scope("Inner", "Update");
    now += 2 * kMs;
    prof.exit_scope(outer); // closes Inner first, then Outer, rather than corrupting the stack
    now += 1 * kMs;
    prof.exit_scope(inner);
    prof.end_frame();

    const Profiler::Node *o = node_at(prof, "Outer"), *i = node_at(prof, "Outer/Inner");
    CHECK(o && i);
    if (!o || !i) return;
    CHECK(o->last_inclusive_ns == 3 * kMs && o->last_exclusive_ns == 1 * kMs);
    CHECK(i->last_inclusive_ns == 2 * kMs && i->last_exclusive_ns == 2 * kMs);
    CHECK(o->active_count == 0 && i->active_count == 0);
    CHECK(prof.nodes()[0].last_exclusive_ns == 1 * kMs);
}

TEST(profiler_direct_recursion) {
    u64 now = 0;
    Profiler prof([&] { return now; });
    prof.set_enabled(true);

    // Direct self-recursion: Fact(3) -> Fact(2) -> Fact(1), 2 ms per level.
    std::function<void(int)> fact = [&](int n) {
        PROFILE_SCOPE("Fact", "Sim", prof);
        now += 1 * kMs;
        if (n > 1) fact(n - 1);
        now += 1 * kMs;
    };

    prof.begin_frame();
    fact(3);
    prof.end_frame();

    const Profiler::Node* n = node_at(prof, "Fact");
    CHECK(n != nullptr);
    if (!n) return;
    CHECK(n->first_child == Profiler::kNoNode); // collapsed, no infinite chain
    CHECK(n->last_calls == 3 && n->active_count == 0);
    CHECK(n->last_inclusive_ns == 6 * kMs); // outermost only, never double-counted
    CHECK(n->last_exclusive_ns == 6 * kMs);
}

TEST(profiler_mutual_recursion) {
    u64 now = 0;
    Profiler prof([&] { return now; });
    prof.set_enabled(true);

    // Even(0..10) -> Odd(2..8) -> Even(5..7).
    // Even self = 2 (0..2) + 2 (5..7) + 2 (8..10) = 6 ms.
    // Odd self  = 3 (2..5) + 1 (7..8) = 4 ms.
    prof.begin_frame();
    {
        PROFILE_SCOPE("Even", "Sim", prof);
        now += 2 * kMs;
        {
            PROFILE_SCOPE("Odd", "Render", prof);
            now += 3 * kMs;
            {
                PROFILE_SCOPE("Even", "Sim", prof);
                now += 2 * kMs;
            }
            now += 1 * kMs;
        }
        now += 2 * kMs;
    }
    prof.end_frame();

    const Profiler::Node *even = node_at(prof, "Even"), *odd = node_at(prof, "Even/Odd");
    CHECK(even && odd);
    if (!even || !odd) return;
    CHECK(odd->first_child == Profiler::kNoNode); // did not create Even/Odd/Even
    CHECK(even->last_calls == 2 && even->last_inclusive_ns == 10 * kMs && even->last_exclusive_ns == 6 * kMs);
    CHECK(odd->last_calls == 1 && odd->last_inclusive_ns == 6 * kMs && odd->last_exclusive_ns == 4 * kMs);
    CHECK(even->last_exclusive_ns + odd->last_exclusive_ns == 10 * kMs);
}

TEST(profiler_budget_group_rollups) {
    u64 now = 0;
    Profiler prof([&] { return now; });
    prof.set_enabled(true);

    // Frame 1: Render(10 ms total: 1 self + 2 EnvCube + 3 Collect(Render) + 4 Draw(Render)) + Update 5 ms.
    prof.begin_frame();
    {
        PROFILE_SCOPE("Update", "Update", prof);
        now += 5 * kMs;
    }
    {
        PROFILE_SCOPE("Render", "Render", prof);
        now += 1 * kMs;
        {
            PROFILE_SCOPE("EnvCube", "EnvCube", prof);
            now += 2 * kMs;
        }
        {
            PROFILE_SCOPE("Collect", "Render", prof);
            now += 3 * kMs;
        }
        {
            PROFILE_SCOPE("Draw", "Render", prof);
            now += 4 * kMs;
        }
    }
    prof.end_frame();

    const u32 update_group = prof.find_budget_group("Update");
    const u32 render_group = prof.find_budget_group("Render");
    const u32 env_group = prof.find_budget_group("EnvCube");
    CHECK(update_group != Profiler::kNoGroup && render_group != Profiler::kNoGroup && env_group != Profiler::kNoGroup);
    if (update_group == Profiler::kNoGroup || render_group == Profiler::kNoGroup || env_group == Profiler::kNoGroup) return;

    CHECK(prof.budget_groups()[update_group].last_frame_ns == 5 * kMs);
    // 1 + 3 + 4: nested scopes in one group are not double-counted.
    CHECK(prof.budget_groups()[render_group].last_frame_ns == 8 * kMs);
    CHECK(prof.budget_groups()[env_group].last_frame_ns == 2 * kMs);
    CHECK(prof.budget_groups()[update_group].last_frame_ns + prof.budget_groups()[render_group].last_frame_ns +
              prof.budget_groups()[env_group].last_frame_ns ==
          15 * kMs);

    // Frame 2: heavier EnvCube. Render's own exclusive time is zero because EnvCube covers it.
    prof.begin_frame();
    {
        PROFILE_SCOPE("Update", "Update", prof);
        now += 3 * kMs;
    }
    {
        PROFILE_SCOPE("Render", "Render", prof);
        {
            PROFILE_SCOPE("EnvCube", "EnvCube", prof);
            now += 6 * kMs;
        }
    }
    prof.end_frame();

    CHECK(prof.budget_groups()[update_group].total_ns == 8 * kMs);
    CHECK(prof.budget_groups()[render_group].total_ns == 8 * kMs);
    CHECK(prof.budget_groups()[env_group].total_ns == 8 * kMs && prof.budget_groups()[env_group].last_frame_ns == 6 * kMs);
}

TEST(profiler_unclosed_scope_unwinds) {
    u64 now = 0;
    Profiler prof([&] { return now; });
    prof.set_enabled(true);

    prof.begin_frame();
    const Profiler::ScopeToken leaked = prof.enter_scope("Leaked", "Other");
    now += 5 * kMs;
    prof.end_frame(); // unwinds Leaked cleanly

    const Profiler::Node* leaked_node = node_at(prof, "Leaked");
    CHECK(leaked_node != nullptr);
    if (!leaked_node) return;
    CHECK(leaked_node->last_inclusive_ns == 5 * kMs);
    CHECK(leaked_node->active_count == 0);
    prof.exit_scope(leaked); // already unwound -> harmless no-op
}

TEST(profiler_worker_thread_ignored) {
    u64 now = 0;
    Profiler prof([&] { return now; });
    prof.set_enabled(true);

    std::thread worker([&] {
        PROFILE_SCOPE("WorkerScope", "Audio", prof);
    });
    worker.join();
    CHECK(prof.find_path("WorkerScope") == Profiler::kNoNode);
}

TEST(profiler_tree_report) {
    u64 now = 0;
    Profiler prof([&] { return now; });
    prof.set_enabled(true);

    prof.begin_frame();
    {
        PROFILE_SCOPE("Update", "Update", prof);
        now += 4 * kMs;
    }
    {
        PROFILE_SCOPE("Render", "Render", prof);
        {
            PROFILE_SCOPE("EnvCube", "EnvCube", prof);
            now += 2 * kMs;
        }
        {
            PROFILE_SCOPE("Draw", "Render", prof);
            now += 6 * kMs;
        }
    }
    prof.end_frame();

    prof.begin_frame();
    {
        PROFILE_SCOPE("Update", "Update", prof);
        now += 2 * kMs;
    }
    {
        PROFILE_SCOPE("Render", "Render", prof);
        {
            PROFILE_SCOPE("Draw", "Render", prof);
            now += 4 * kMs;
        }
    }
    prof.end_frame();

    const std::string report = prof.format_report();
    for (const char* text : {"Profiler: 2 frames", "Frame", "\n    Update", "\n    Render", "\n      Draw", "EnvCube",
                             "Call/f", "LastIn", "LastEx", "AvgIn", "AvgEx", "Budget groups (exclusive):"})
        CHECK(report.find(text) != std::string::npos);
    for (const char* absent : {"History", "Counters", "Spikes"}) CHECK(report.find(absent) == std::string::npos);

    // Session totals behind the averages: Update 4+2, Draw 6+4, frames 12+6 ms.
    const Profiler::Node *update = node_at(prof, "Update"), *draw = node_at(prof, "Render/Draw");
    CHECK(update && draw);
    if (!update || !draw) return;
    CHECK(update->total_inclusive_ns == 6 * kMs && draw->total_inclusive_ns == 10 * kMs);
    CHECK(prof.nodes()[0].total_inclusive_ns == 18 * kMs);
    CHECK(near(prof.last_frame_ms(), 6.0));
}
