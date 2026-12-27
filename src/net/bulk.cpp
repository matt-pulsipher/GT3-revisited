#include "net/bulk.h"

#include "net/rendezvous.h"

#include <algorithm>
#include <cmath>
#include <random>

namespace gt3r::net {

namespace {
constexpr double kQueueMs = 15;        // the queue a transfer may build in the network
constexpr double kTooMuchLoss = 0.18;  // more than this is a full link, not a bad one
constexpr double kMaxHoldMs = 50;      // the most a receiver may say it held an acknowledgment (else it could hide a queue)
constexpr double kBaseMs = 30000;      // the shortest round trip is of the last one to two of these
constexpr double kRoomMs = 5000;       // without a cut for this long, the window doubles again
} // namespace

// --- sending ---

BulkSender::BulkSender() {
    std::random_device rd;
    for (size_t i = 0; i < sizeof key_; ++i) key_[i] = u8(rd());
}

void BulkSender::changed(double now) {
    changed_ = now;
    low_ = kNone;
    samples_ = 0;
    limited_ = false;
}

void BulkSender::tick(double now, int sharing, double fair_pace) {
    sharing_ = std::max(1, sharing);
    behind_ = std::clamp(fair_pace / pace(), 0.25, 4.0);
    const double dt = std::clamp(now - ticked_, 0.0, 100.0);
    ticked_ = now;
    const double add = (ramp_ ? 2.0 : 1.25) * window_ * dt / std::max(turn_, 1.0);
    allowance_ = std::min(allowance_ + add, add + 1);
    // Sent before one that arrived, and not there well after it should have been: lost.
    const double late = std::max({5.0, base() < kNone ? base() / 8 : 0, 3 * jitter_});
    for (Piece& p : out_)
        if (p.state == State::Flying && p.sent <= newest_ && (p.sent + late < newest_ || p.sent + turn_ + late < now)) lose(p);
    if (flying_ == 0) progress_ = now;
    const double wait = std::max(1.5 * turn_ + 50, 100.0);
    if (now - progress_ < std::min(wait * backoff_, std::max(wait, 1000.0))) return;
    // Nothing came back: the link is down or everything was lost. Feel for it with a few pieces.
    for (Piece& p : out_)
        if (p.state == State::Flying) lose(p);
    window_ = 2;
    ramp_ = true;
    feeling_ = false;
    batch_ = lost_ = 0;
    backoff_ *= 2;
    progress_ = now;
    changed(now);
}

void BulkSender::add(u32 request, std::shared_ptr<const Bytes> blob, size_t offset, size_t size) {
    Piece p;
    p.blob = std::move(blob);
    p.request = request, p.offset = u32(offset), p.size = u16(size);
    out_.push_back(std::move(p));
    ++waiting_;
}

void BulkSender::write(Writer& w) {
    const auto p = std::find_if(out_.begin(), out_.end(), [](const Piece& x) { return x.state == State::Waiting; });
    if (p == out_.end()) return;
    u8 count[8];
    for (size_t i = 0; i < 8; ++i) count[i] = u8(marks_ >> (8 * i));
    next_mark_ = u32(siphash24(key_, count)) | 1; // (0: no mark)
    w.u32_(front_ + u32(p - out_.begin()));
    w.u32_(next_mark_);
    w.u32_(p->request);
    w.u32_(u32(p->blob->size()));
    w.u32_(p->offset);
    w.bytes(ByteSpan(p->blob->data() + p->offset, p->size));
}

void BulkSender::sent(double now) {
    const auto p = std::find_if(out_.begin(), out_.end(), [](const Piece& x) { return x.state == State::Waiting; });
    if (p == out_.end()) return;
    ++marks_;
    p->last_mark = p->mark, p->mark = next_mark_;
    p->last_sent = p->sent, p->sent = now;
    p->state = State::Flying;
    --waiting_, ++flying_;
    allowance_ -= 1;
    if (flying_ >= size_t(window_)) limited_ = true;
}

void BulkSender::arrived(Piece& p) {
    if (p.state == State::Arrived) return;
    --(p.state == State::Flying ? flying_ : waiting_);
    p.state = State::Arrived;
    p.blob.reset();
    ++batch_;
}

void BulkSender::lose(Piece& p) {
    p.state = State::Waiting;
    --flying_, ++waiting_;
    ++batch_, ++lost_;
}

void BulkSender::acknowledge(Reader& r, double arrived_at, double now) {
    const u32 next = r.u32_(), mark = r.u32_();
    const double hold = r.u16_() / 10.0;
    const ByteSpan bits = r.bytes(r.remaining());
    if (!r.ok() || !mark || bits.size() > kBulkWindow / 8 || next > front_ + out_.size()) return;
    // The mark proves that a piece got there. Without one on its way, the acknowledgment says nothing.
    const auto heard = std::find_if(out_.begin(), out_.end(), [&](const Piece& p) { return p.mark == mark || p.last_mark == mark; });
    if (heard == out_.end()) return;
    const double sent = heard->mark == mark ? heard->sent : heard->last_sent;
    progress_ = now, backoff_ = 1;
    for (size_t i = 0; i < out_.size(); ++i) {
        const u32 seq = front_ + u32(i), k = seq - next;
        if (seq < next || (k / 8 < bits.size() && (bits[k / 8] >> (k % 8) & 1))) arrived(out_[i]);
    }
    newest_ = std::max(newest_, sent);
    turn_ += (now - sent - turn_) / 8;
    const double sample = arrived_at - sent - std::min(hold, kMaxHoldMs);
    if (sample >= 0) {
        round_trip(sample, now);
        adapt(sample, sent, now);
    }
    while (!out_.empty() && out_.front().state == State::Arrived) out_.pop_front(), ++front_;
}

void BulkSender::round_trip(double ms, double now) {
    if (now - base_at_ > kBaseMs) base_[1] = base_[0], base_[0] = kNone, base_at_ = now;
    base_[0] = std::min(base_[0], ms);
    turn_ = std::max(turn_, ms);
}

void BulkSender::adapt(double sample, double sent, double now) {
    if (last_ > 0) jitter_ += (std::abs(sample - last_) - jitter_) / 16;
    last_ = sample;
    if (sent < changed_) return; // (it saw the window before)
    if (feeling_) { // alone on the way: the path itself takes this long
        base_[0] = base_[1] = sample, base_at_ = now;
        feeling_ = false;
        return changed(now);
    }
    low_ = std::min(low_, sample);
    if (++samples_ < 3 + int(jitter_ / 4)) return;
    const double queue = low_ - base(), share = 4.0 / sharing_;
    const bool queued = queue > (kQueueMs + jitter_ / 2) * std::clamp(behind_, 1.0, 2.0);
    const bool lossy = batch_ >= 200 && lost_ > kTooMuchLoss * batch_;
    if (batch_ >= 200) batch_ = lost_ = 0;
    if (!queued) stuck_ = 0;
    if (lossy) {
        window_ = std::max(window_ * 0.7, 1.0);
    } else if (queued) {
        const double least = std::min(window_, std::max(1.0, share));
        // Still a queue with next to nothing on its way: it is not ours, or the path got longer. Measure it again.
        if (window_ <= least && ++stuck_ >= 3) feeling_ = true, stuck_ = 0;
        window_ = std::max(window_ * std::clamp(1 - queue / std::max(turn_, 1.0), 0.5, 0.95), least); // (drains it)
    } else if (limited_ && (batch_ < 20 || lost_ <= kTooMuchLoss * batch_)) {
        if (now - cut_ > kRoomMs) ramp_ = true; // the link got faster
        window_ = std::min(ramp_ ? window_ * 2 : window_ + share * behind_, double(kBulkWindow));
    }
    if (lossy || queued) ramp_ = false, cut_ = now;
    changed(now);
}

// --- receiving ---

void BulkReceiver::receive(Reader& r, double arrived) {
    const u32 seq = r.u32_(), mark = r.u32_();
    BulkPiece p;
    p.request = r.u32_(), p.total = r.u32_(), p.offset = r.u32_();
    const ByteSpan data = r.bytes(r.remaining());
    if (!r.ok() || data.size() > kBulkPiece) return;
    const bool is_new = seq >= expected_ && seq - expected_ < kBulkWindow && !early_.count(seq);
    if (is_new) {
        p.data.assign(data.begin(), data.end());
        early_.emplace(seq, std::move(p));
    } else if (seq >= expected_ && seq - expected_ >= kBulkWindow) {
        return; // past what a sender may have out
    }
    owed_ = true;
    if (!is_new && fresh_) return; // (a repeat's mark may be of a piece the sender already let go)
    mark_ = mark, heard_ = arrived, fresh_ = is_new;
}

std::optional<BulkPiece> BulkReceiver::next() {
    const auto it = early_.find(expected_);
    if (it == early_.end()) return std::nullopt;
    BulkPiece p = std::move(it->second);
    early_.erase(it);
    ++expected_;
    return p;
}

void BulkReceiver::write_ack(Writer& w, double now) {
    w.u32_(expected_);
    w.u32_(mark_);
    w.u16_(u16(std::clamp((now - heard_) * 10, 0.0, 65535.0)));
    Bytes bits;
    for (const auto& [seq, p] : early_) {
        const u32 k = seq - expected_;
        bits.resize(k / 8 + 1); // (in order: only grows)
        bits[k / 8] |= u8(1 << (k % 8));
    }
    w.bytes(bits);
    owed_ = fresh_ = false;
}

} // namespace gt3r::net
