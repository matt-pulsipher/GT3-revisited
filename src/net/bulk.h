#pragma once

// The bulk channel of a connection: package data beside the reliable channel, so lobby messages never
// queue behind it (docs/dev/ONLINE.md "Bulk channel"). Pieces are numbered, acknowledged one by one and
// handed over in order. The sender keeps the queue it builds in the network short and tolerates random loss.
//
// Both classes only read and write messages. The session sends them, in unreliable messages, and says when.

#include "net/protocol.h"

#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <optional>

namespace gt3r::net {

constexpr size_t kBulkPiece = 1056;   // package bytes per datagram, as large then as one with a PkgChunk: both get through or neither
constexpr double kLeastWindow = 23;   // pieces a sender may always have out: in bytes, the 24 chunks of the reliable channel
constexpr size_t kBulkWindow = 512;   // pieces past the oldest missing one: the most a receiver keeps and a sender has out

class BulkSender {
public:
    BulkSender();
    // Lets time pass: paces sending and gives up on what was not acknowledged for long. `sharing`: transfers this
    // machine is sending at once (they split the additive growth), at `fair_pace` on average:
    // one below it bears a longer queue, so those above it give way when they share a full link.
    // `heard`: the other side is there (other datagrams of its arrive).
    void tick(double now, int sharing, double fair_pace, bool heard);
    // Nothing gets through although the other side is there: something on the way drops these datagrams.
    bool stuck() const { return unheard_ > 4000; }
    // From where on the other side may miss a request's package (nothing: no piece of it is out).
    std::optional<size_t> missing(u32 request) const;
    double pace() const { return window_ / std::max(turn_, 1.0); } // pieces per ms
    bool idle() const { return out_.empty(); }
    bool may_send() const { return allowance_ >= 1 && flying_ < size_t(window_); }
    bool repeats() const { return waiting_ > 0; } // pieces to send again go first
    bool full() const { return out_.size() >= kBulkWindow; }
    void add(u32 request, std::shared_ptr<const Bytes> blob, size_t offset, size_t size);
    // The next piece due, as a message body. sent() once the datagram went out.
    void write(Writer& w);
    void sent(double now);
    void acknowledge(Reader& r, double arrived, double now);
    // A round trip without the other side's hold (a ping's, or an acknowledged piece's).
    void round_trip(double ms);

    double window() const { return window_; } // tests
    size_t flying() const { return flying_; }

private:
    enum class State : u8 { Waiting, Flying, Arrived };
    struct Piece {
        std::shared_ptr<const Bytes> blob;
        u32 request = 0, offset = 0;
        u32 mark = 0, last_mark = 0; // this transmission's and the one before
        u16 size = 0;
        State state = State::Waiting;
        double sent = 0, last_sent = 0;
    };
    void arrived(Piece& p);
    void lose(Piece& p);
    void adapt(double sample, double sent, double now);
    void changed(double now);

    std::deque<Piece> out_;
    u32 front_ = 0; // out_.front()'s number
    size_t flying_ = 0, waiting_ = 0;
    u8 key_[16] = {}; // marks cannot be guessed by someone who does not receive them
    u64 marks_ = 0;
    u32 next_mark_ = 0;
    // Pace and window.
    static constexpr double kNone = std::numeric_limits<double>::infinity();
    int sharing_ = 1;
    double behind_ = 1; // the fair pace over ours
    double window_ = kLeastWindow, allowance_ = 0;
    bool ramp_ = true;             // growing by a quarter each time until the first sign of a full link
    bool limited_ = false;         // the window held something back since it changed
    double ticked_ = 0, changed_ = 0, cut_ = 0;
    double least_ = kNone;         // the shortest round trip of the connection. More is a queue, or a longer path: a small window either way
    double turn_ = 100;            // from sending a piece to handling its acknowledgment, polls included (smoothed)
    double low_ = kNone;           // the shortest round trip since the window changed
    int samples_ = 0;
    double unheard_ = 0;           // time with pieces out and none arriving, while the other side is there
    double last_ = 0, jitter_ = 0; // between one round trip and the next
    int batch_ = 0, lost_ = 0;     // of the latest pieces: how many settled, and were lost
    double newest_ = 0;            // when the newest piece known to be there was sent
    double progress_ = 0, backoff_ = 1;
};

struct BulkPiece {
    u32 request = 0, total = 0, offset = 0;
    Bytes data;
};

class BulkReceiver {
public:
    void receive(Reader& r, double arrived);
    std::optional<BulkPiece> next(); // in order
    bool ack_owed() const { return owed_; }
    void write_ack(Writer& w, double now); // the message body
    size_t kept() const { return early_.size(); } // tests

private:
    u32 expected_ = 0;
    std::map<u32, BulkPiece> early_;
    u32 mark_ = 0;
    double heard_ = 0;
    bool owed_ = false, fresh_ = false;
};

} // namespace gt3r::net
