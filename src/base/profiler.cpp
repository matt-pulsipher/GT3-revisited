#include "base/profiler.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <utility>

namespace gt3r {

namespace {

u64 steady_clock_ns() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

double ns_to_ms(u64 ns) { return static_cast<double>(ns) / 1e6; }

} // namespace

Profiler::Profiler(ClockFn clock) : owner_thread_(std::this_thread::get_id()), clock_(std::move(clock)) {
    groups_.push_back(BudgetGroup{0, "Other", 0, 0});

    Node root;
    root.id = 0;
    root.parent = kNoNode;
    root.group_id = 0;
    root.name = "Frame";
    nodes_.push_back(std::move(root));
}

u64 Profiler::now_ns() const { return clock_ ? clock_() : steady_clock_ns(); }

u32 Profiler::register_budget_group(std::string_view name) {
    if (name.empty()) return 0;
    if (const u32 existing = find_budget_group(name); existing != kNoGroup) return existing;
    const u32 id = static_cast<u32>(groups_.size());
    groups_.push_back(BudgetGroup{id, std::string(name), 0, 0});
    return id;
}

u32 Profiler::find_budget_group(std::string_view name) const {
    for (const BudgetGroup& g : groups_)
        if (g.name == name) return g.id;
    return kNoGroup;
}

void Profiler::begin_frame() {
    if (!enabled_.load(std::memory_order_relaxed)) return;
    if (std::this_thread::get_id() != owner_thread_) return;
    frame_start_ns_ = now_ns();
    frame_open_ = true;
}

void Profiler::end_frame() {
    if (std::this_thread::get_id() != owner_thread_) return;
    if (!enabled_.load(std::memory_order_relaxed) && !frame_open_ && stack_.empty() && root_children_ns_ == 0) return;
    end_frame_at(now_ns());
}

u32 Profiler::find_active_ancestor(std::string_view name) const {
    for (auto it = stack_.rbegin(); it != stack_.rend(); ++it)
        if (nodes_[it->node_id].name == name) return it->node_id;
    return kNoNode;
}

u32 Profiler::find_child(u32 parent_id, std::string_view name) const {
    if (parent_id >= nodes_.size()) return kNoNode;
    for (u32 child = nodes_[parent_id].first_child; child != kNoNode; child = nodes_[child].next_sibling)
        if (nodes_[child].name == name) return child;
    return kNoNode;
}

u32 Profiler::create_child(u32 parent_id, std::string_view name, u32 group_id) {
    const u32 id = static_cast<u32>(nodes_.size());
    Node n;
    n.id = id;
    n.parent = parent_id;
    n.group_id = group_id;
    n.name = std::string(name);
    nodes_.push_back(std::move(n));

    Node& parent = nodes_[parent_id];
    if (parent.first_child == kNoNode) {
        parent.first_child = id;
        parent.last_child = id;
    } else {
        nodes_[parent.last_child].next_sibling = id;
        parent.last_child = id;
    }
    return id;
}

Profiler::ScopeToken Profiler::enter_scope(std::string_view name, std::string_view group) {
    if (!enabled_.load(std::memory_order_relaxed)) return {};
    if (std::this_thread::get_id() != owner_thread_) return {};
    if (name.empty()) return {};

    // Reuse an already-active node on the call stack for direct or mutual recursion so the
    // tree stays acyclic and finite while inclusive/exclusive timings remain exact.
    u32 node_id = find_active_ancestor(name);
    if (node_id == kNoNode) {
        const u32 parent_id = stack_.empty() ? 0u : stack_.back().node_id;
        node_id = find_child(parent_id, name);
        if (node_id == kNoNode) node_id = create_child(parent_id, name, register_budget_group(group));
    }

    Node& node = nodes_[node_id];
    ++node.cur_calls;
    ++node.active_count;

    const u64 token_id = next_token_id_++;
    stack_.push_back(ActiveFrame{node_id, now_ns(), 0, token_id});
    return ScopeToken{token_id};
}

void Profiler::pop_frame(u64 now) {
    const ActiveFrame frame = stack_.back();
    stack_.pop_back();

    const u64 elapsed = now >= frame.start_ns ? now - frame.start_ns : 0;
    const u64 self_ns = elapsed >= frame.children_ns ? elapsed - frame.children_ns : 0;

    if (!stack_.empty()) stack_.back().children_ns += elapsed;
    else root_children_ns_ += elapsed;

    Node& node = nodes_[frame.node_id];
    node.cur_exclusive_ns += self_ns;
    if (node.active_count > 0) --node.active_count;
    // Only the outermost active invocation contributes inclusive time so recursion never double-counts.
    if (node.active_count == 0) node.cur_inclusive_ns += elapsed;
}

void Profiler::exit_scope(ScopeToken token) {
    if (!token.active()) return;
    if (std::this_thread::get_id() != owner_thread_) return;
    if (stack_.empty()) return;

    const u64 now = now_ns();
    if (stack_.back().token_id == token.id) {
        pop_frame(now);
        return;
    }

    // Defensive unwind if a manual exit is out of order. RAII scopes normally take the fast path above.
    bool found = false;
    for (const ActiveFrame& f : stack_) {
        if (f.token_id == token.id) {
            found = true;
            break;
        }
    }
    if (!found) return;
    while (!stack_.empty()) {
        const bool match = stack_.back().token_id == token.id;
        pop_frame(now);
        if (match) break;
    }
}

void Profiler::end_frame_at(u64 now) {
    // Unwind any scopes still open at frame end so counts stay balanced.
    while (!stack_.empty()) pop_frame(now);

    u64 frame_ns = root_children_ns_;
    if (frame_open_) {
        const u64 wall = now >= frame_start_ns_ ? now - frame_start_ns_ : 0;
        frame_ns = std::max(wall, root_children_ns_);
    }
    const u64 profiled_ns = root_children_ns_;
    const u64 root_excl_ns = frame_ns >= profiled_ns ? frame_ns - profiled_ns : 0;

    ++frame_count_;
    last_frame_ns_ = frame_ns;
    frame_open_ = false;
    root_children_ns_ = 0;

    // Update the root from the completed frame. Its exclusive time is the frame's unprofiled remainder.
    Node& root = nodes_[0];
    root.cur_calls = 1;
    root.cur_inclusive_ns = frame_ns;
    root.cur_exclusive_ns = root_excl_ns;

    for (BudgetGroup& g : groups_) g.last_frame_ns = 0;

    // Roll up per-group exclusive time so nested scopes in the same group never double-count.
    for (size_t i = 0; i < nodes_.size(); ++i) {
        Node& n = nodes_[i];
        n.last_calls = n.cur_calls;
        n.last_inclusive_ns = n.cur_inclusive_ns;
        n.last_exclusive_ns = n.cur_exclusive_ns;

        n.total_calls += n.cur_calls;
        n.total_inclusive_ns += n.cur_inclusive_ns;
        n.total_exclusive_ns += n.cur_exclusive_ns;

        // Exclude the root's unprofiled remainder; only explicit scopes count in budget groups.
        if (i > 0 && n.group_id < groups_.size()) groups_[n.group_id].last_frame_ns += n.cur_exclusive_ns;

        n.cur_calls = 0;
        n.cur_inclusive_ns = 0;
        n.cur_exclusive_ns = 0;
    }

    for (BudgetGroup& g : groups_) g.total_ns += g.last_frame_ns;
}

u32 Profiler::find_node(std::string_view name, u32 parent) const { return find_child(parent, name); }

u32 Profiler::find_path(std::string_view path) const {
    u32 cur = 0;
    while (!path.empty()) {
        if (path.front() == '/') {
            path.remove_prefix(1);
            continue;
        }
        const size_t slash = path.find('/');
        const std::string_view seg = slash == std::string_view::npos ? path : path.substr(0, slash);
        const u32 next = find_node(seg, cur);
        if (next == kNoNode) return kNoNode;
        cur = next;
        if (slash == std::string_view::npos) break;
        path.remove_prefix(slash + 1);
    }
    return cur;
}

void Profiler::append_report_node(u32 node_id, u32 depth, double frame_avg_ms, std::string& out) const {
    const Node& n = nodes_[node_id];
    const double frames = frame_count_ > 0 ? static_cast<double>(frame_count_) : 1.0;
    const double avg_calls = static_cast<double>(n.total_calls) / frames;
    const double last_incl = ns_to_ms(n.last_inclusive_ns);
    const double last_excl = ns_to_ms(n.last_exclusive_ns);
    const double avg_incl = ns_to_ms(n.total_inclusive_ns) / frames;
    const double avg_excl = ns_to_ms(n.total_exclusive_ns) / frames;
    const double pct = frame_avg_ms > 0.0 ? (avg_incl / frame_avg_ms) * 100.0 : 0.0;
    const char* gname = node_id == 0 ? "-" : groups_[n.group_id < groups_.size() ? n.group_id : 0].name.c_str();

    std::string label(static_cast<size_t>(depth) * 2, ' ');
    label += n.name;
    if (label.size() > 30) {
        label.resize(27);
        label += "...";
    }

    char line[256];
    std::snprintf(line, sizeof(line), "  %-30s %-10s %6.1f %7.2f %7.2f %7.2f %7.2f %5.1f%%\n", label.c_str(),
                  gname, avg_calls, last_incl, last_excl, avg_incl, avg_excl, pct);
    out += line;

    for (u32 child = n.first_child; child != kNoNode; child = nodes_[child].next_sibling)
        append_report_node(child, depth + 1, frame_avg_ms, out);
}

std::string Profiler::format_report() const {
    std::string out;
    char buf[256];

    const double frames = frame_count_ > 0 ? static_cast<double>(frame_count_) : 1.0;
    const double session_avg_ms = frame_count_ > 0 ? ns_to_ms(nodes_[0].total_inclusive_ns) / frames : 0.0;

    std::snprintf(buf, sizeof(buf), "Profiler: %llu frames | avg %.2f ms (%.1f fps) | last %.2f ms\n",
                  static_cast<unsigned long long>(frame_count_), session_avg_ms,
                  session_avg_ms > 0.0 ? 1000.0 / session_avg_ms : 0.0, last_frame_ms());
    out += buf;
    out += "  Scope                          Group      Call/f  LastIn  LastEx   AvgIn   AvgEx    Pct\n";
    out += "  ------------------------------ ---------- ------ ------- ------- ------- ------- ------\n";
    append_report_node(0, 0, session_avg_ms, out);

    bool any = false;
    for (const BudgetGroup& g : groups_) {
        if (g.total_ns > 0) {
            any = true;
            break;
        }
    }
    if (any) {
        out += "Budget groups (exclusive):\n";
        std::vector<size_t> order;
        for (size_t i = 0; i < groups_.size(); ++i)
            if (groups_[i].total_ns > 0) order.push_back(i);
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return groups_[a].total_ns > groups_[b].total_ns; });
        for (size_t i : order) {
            const BudgetGroup& g = groups_[i];
            const double avg = ns_to_ms(g.total_ns) / frames;
            const double pct = session_avg_ms > 0.0 ? (avg / session_avg_ms) * 100.0 : 0.0;
            std::snprintf(buf, sizeof(buf), "  %-14s last %6.2f ms  avg %6.2f ms (%5.1f%%)\n", g.name.c_str(),
                          ns_to_ms(g.last_frame_ns), avg, pct);
            out += buf;
        }
    }
    return out;
}

Profiler& global_profiler() {
    static Profiler instance;
    return instance;
}

} // namespace gt3r
