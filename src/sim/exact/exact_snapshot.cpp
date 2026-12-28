#include "sim/exact/exact_snapshot.h"

#include "sim/exact/suspend_container.h"
#include "sim/course_collision.h"

#include <algorithm>
#include <cstring>

namespace gt3r::sim::exact {
namespace {

using suspend::Reader;
using suspend::Writer;
namespace cx = collide::exact;

void need(bool ok, const char* message) {
    if (!ok) throw FormatError(message);
}

void fw(Writer& w, F v) { w.u32v(v.bits); }
F fr(Reader& r) { return F::raw(r.u32v()); }
void boolean(Writer& w, bool v) { w.u8v(v ? 1 : 0); }
bool boolean(Reader& r) {
    const u8 v = r.u8v();
    need(v <= 1, "invalid snapshot boolean");
    return v != 0;
}
void s8w(Writer& w, s8 v) { w.u8v(u8(v)); }
s8 s8r(Reader& r) { return s8(r.u8v()); }
void s16w(Writer& w, s16 v) { w.u16v(u16(v)); }
s16 s16r(Reader& r) { return s16(r.u16v()); }
void vecw(Writer& w, const Vec3& v) { fw(w, v.x), fw(w, v.y), fw(w, v.z); }
Vec3 vecr(Reader& r) { return {fr(r), fr(r), fr(r)}; }

void write_car_sparse(Writer& w, const Car& c) {
    const auto& schema = car_field_schema();
    w.u32v(u32(schema.size()));
    for (const CarFieldSchema& x : schema) {
        u64 bits = 0;
        need(car_field_read(c, x.ordinal, &bits), "car schema ordinal missing");
        w.u16v(x.ordinal);
        w.u8v(u32(x.type));
        w.u8v(x.width);
        w.u32v(0);
        for (unsigned k = 0; k < x.width; ++k) w.u8v(u32((bits >> (8 * k)) & 0xff));
    }
}

void read_car_sparse(Reader& r, Car& c) {
    const auto& schema = car_field_schema();
    const u32 count = r.u32v();
    need(count == schema.size(), "car sparse field count mismatch");
    u32 last = 0;
    for (u32 k = 0; k < count; ++k) {
        const u16 ordinal = r.u16v();
        const u8 type = r.u8v();
        const u8 width = r.u8v();
        need(r.u32v() == 0, "car sparse reserved word nonzero");
        need(k == 0 || ordinal > last, "car sparse ordinals not ascending");
        last = ordinal;
        need(ordinal < schema.size(), "car sparse ordinal out of range");
        const CarFieldSchema& x = schema[ordinal];
        need(type == u8(x.type) && width == x.width, "car sparse field type mismatch");
        u64 bits = 0;
        for (unsigned j = 0; j < width; ++j) bits |= u64(r.u8v()) << (8 * j);
        need(car_field_write(c, ordinal, bits), "car sparse write failed");
    }
}

void write_point(Writer& w, const cx::Point& p) {
    fw(w,p.lx), fw(w,p.ly), fw(w,p.ux), fw(w,p.uy), fw(w,p.sx), fw(w,p.sy), fw(w,p.ex), fw(w,p.ey);
    w.u32v(p.flags), boolean(w,p.hit), fw(w,p.t), w.s32v(p.wall), fw(w,p.tx), fw(w,p.ty), w.s32v(p.other), w.s32v(p.edge);
}
cx::Point read_point(Reader& r) {
    cx::Point p;
    p.lx=fr(r),p.ly=fr(r),p.ux=fr(r),p.uy=fr(r),p.sx=fr(r),p.sy=fr(r),p.ex=fr(r),p.ey=fr(r);
    p.flags=r.u32v(),p.hit=boolean(r),p.t=fr(r),p.wall=r.s32v(),p.tx=fr(r),p.ty=fr(r),p.other=r.s32v(),p.edge=r.s32v();
    return p;
}
void write_edge(Writer& w, const cx::Edge& e) {
    fw(w,e.sx),fw(w,e.sy),fw(w,e.ex),fw(w,e.ey),fw(w,e.nx),fw(w,e.ny),fw(w,e.d),boolean(w,e.hit),fw(w,e.t),w.s32v(e.wall);
}
cx::Edge read_edge(Reader& r) {
    cx::Edge e;
    e.sx=fr(r),e.sy=fr(r),e.ex=fr(r),e.ey=fr(r),e.nx=fr(r),e.ny=fr(r),e.d=fr(r),e.hit=boolean(r),e.t=fr(r),e.wall=r.s32v();
    return e;
}

void write_body(Writer& w, const cx::Body& b) {
    fw(w,b.im),fw(w,b.ii);
    for (const cx::Point& p : b.p) write_point(w,p);
    for (const cx::Edge& e : b.e) write_edge(w,e);
    fw(w,b.radius),fw(w,b.ts),fw(w,b.sx),fw(w,b.sy),fw(w,b.sz),fw(w,b.sh),fw(w,b.te),fw(w,b.ex),fw(w,b.ey),fw(w,b.ez),fw(w,b.eh);
    fw(w,b.dx),fw(w,b.dy),fw(w,b.dz),fw(w,b.dh),fw(w,b.vx),fw(w,b.vy),fw(w,b.vz),fw(w,b.w);
    fw(w,b.bx0),fw(w,b.by0),fw(w,b.bx1),fw(w,b.by1),fw(w,b.bw),fw(w,b.bh);
    boolean(w,b.have_points),boolean(w,b.pair),boolean(w,b.wpoint),boolean(w,b.wcorner),fw(w,b.t),boolean(w,b.sensor),fw(w,b.sensor_t);
    w.s32v(b.hit_edge),w.s32v(b.other),w.s32v(b.vertex),fw(w,b.cpx),fw(w,b.cpy),w.s32v(b.wk),fw(w,b.ux),fw(w,b.uy),w.s32v(b.wseg),w.s32v(b.we);
    boolean(w,b.enabled),boolean(w,b.front),boolean(w,b.rear),boolean(w,b.wall_hit),boolean(w,b.car_hit),boolean(w,b.sensor_hit),fw(w,b.strength);
    w.s32v(b.car),fw(w,b.cx),fw(w,b.cy),fw(w,b.cz),fw(w,b.cvx),fw(w,b.cvy),fw(w,b.cvz),fw(w,b.ch),fw(w,b.cw),w.s32v(b.hint);
    fw(w,b.mass),fw(w,b.dt),w.s32v(b.rumble_steps),fw(w,b.rumble_level),w.s32v(b.sound_steps),fw(w,b.sound_level);
    fw(w,b.dt_in),s8w(w,b.steer),boolean(w,b.ghost),s8w(w,b.control);
}

cx::Body read_body(Reader& r) {
    cx::Body b;
    b.im=fr(r),b.ii=fr(r);
    for (cx::Point& p : b.p) p=read_point(r);
    for (cx::Edge& e : b.e) e=read_edge(r);
    b.radius=fr(r),b.ts=fr(r),b.sx=fr(r),b.sy=fr(r),b.sz=fr(r),b.sh=fr(r),b.te=fr(r),b.ex=fr(r),b.ey=fr(r),b.ez=fr(r),b.eh=fr(r);
    b.dx=fr(r),b.dy=fr(r),b.dz=fr(r),b.dh=fr(r),b.vx=fr(r),b.vy=fr(r),b.vz=fr(r),b.w=fr(r);
    b.bx0=fr(r),b.by0=fr(r),b.bx1=fr(r),b.by1=fr(r),b.bw=fr(r),b.bh=fr(r);
    b.have_points=boolean(r),b.pair=boolean(r),b.wpoint=boolean(r),b.wcorner=boolean(r),b.t=fr(r),b.sensor=boolean(r),b.sensor_t=fr(r);
    b.hit_edge=r.s32v(),b.other=r.s32v(),b.vertex=r.s32v(),b.cpx=fr(r),b.cpy=fr(r),b.wk=r.s32v(),b.ux=fr(r),b.uy=fr(r),b.wseg=r.s32v(),b.we=r.s32v();
    b.enabled=boolean(r),b.front=boolean(r),b.rear=boolean(r),b.wall_hit=boolean(r),b.car_hit=boolean(r),b.sensor_hit=boolean(r),b.strength=fr(r);
    b.car=r.s32v(),b.cx=fr(r),b.cy=fr(r),b.cz=fr(r),b.cvx=fr(r),b.cvy=fr(r),b.cvz=fr(r),b.ch=fr(r),b.cw=fr(r),b.hint=r.s32v();
    b.mass=fr(r),b.dt=fr(r),b.rumble_steps=r.s32v(),b.rumble_level=fr(r),b.sound_steps=r.s32v(),b.sound_level=fr(r);
    b.dt_in=fr(r),b.steer=s8r(r),b.ghost=boolean(r),b.control=s8r(r);
    return b;
}

void write_splits(Writer& w, const Splits& s) {
    for (u32 v : s.sector) w.u32v(v);
    w.u32v(s.lap);
}
Splits read_splits(Reader& r) {
    Splits s;
    for (u32& v : s.sector) v=r.u32v();
    s.lap=r.u32v();
    return s;
}
void write_laps(Writer& w, const LapList& l) {
    w.u32v(l.counted_only),w.u32v(l.count),w.u32v(l.dropped),w.u32v(l.total);
    need(l.laps.size() <= 4096, "too many lap records");
    w.u32v(u32(l.laps.size()));
    for (u32 v : l.laps) w.u32v(v);
}
LapList read_laps(Reader& r) {
    LapList l;
    l.counted_only=r.u32v(),l.count=r.u32v(),l.dropped=r.u32v(),l.total=r.u32v();
    const u32 n=r.u32v();
    need(n <= 4096, "too many lap records");
    l.laps.reserve(n);
    for (u32 k=0;k<n;++k) l.laps.push_back(r.u32v());
    return l;
}
void write_entry(Writer& w, const EntryRecords& e) {
    write_laps(w,e.laps),write_splits(w,e.best),write_splits(w,e.current),w.u32v(e.best_lap),fw(w,e.top_speed);
    need(e.words.size() <= 512, "too many entry extra words");
    w.u32v(u32(e.words.size()));
    for (const auto& [k,v] : e.words) w.u32v(k),w.u32v(v);
}
EntryRecords read_entry(Reader& r) {
    EntryRecords e;
    e.laps=read_laps(r),e.best=read_splits(r),e.current=read_splits(r),e.best_lap=r.u32v(),e.top_speed=fr(r);
    const u32 n=r.u32v();
    need(n <= 512, "too many entry extra words");
    for (u32 k=0;k<n;++k) {
        const u32 key=r.u32v(),v=r.u32v();
        need(e.words.emplace(key,v).second, "duplicate entry extra word");
    }
    return e;
}

void write_snapshot_record(Writer& w, const Snapshot& s) {
    w.u8v(s.sub),w.u8v(s.phase),w.u32v(s.frame),w.u32v(s.frames),fw(w,s.frac),w.u32v(s.time);
    write_car_sparse(w,s.car);
    fw(w,s.car.later.ratio);
    for (u8 v : s.car.later.special) w.u8v(v);
    boolean(w,s.car.ev.on),fw(w,s.car.ev.regen_torque),fw(w,s.car.ev.regen_power),w.u8v(s.car.ev.waiting);
    boolean(w,s.has_body);
    for (const cx::Point& p : s.body) write_point(w,p);
}
Snapshot read_snapshot_record(Reader& r) {
    Snapshot s;
    s.sub=r.u8v(),s.phase=r.u8v(),s.frame=r.u32v(),s.frames=r.u32v(),s.frac=fr(r),s.time=r.u32v();
    need(s.sub <= 50 && s.phase < 3, "invalid snapshot timing bytes");
    read_car_sparse(r,s.car);
    s.car.later.ratio=fr(r);
    for (u8& v : s.car.later.special) v=r.u8v();
    s.car.ev.on=boolean(r),s.car.ev.regen_torque=fr(r),s.car.ev.regen_power=fr(r),s.car.ev.waiting=r.u8v();
    need(s.car.ev.waiting <= 1, "invalid snapshot electric waiting byte");
    s.has_body=boolean(r);
    for (cx::Point& p : s.body) p=read_point(r);
    return s;
}

void write_recorder_event(Writer& w, const RecorderEvent& e) {
    w.u8v(e.kind),w.s32v(e.car),w.u32v(e.time),boolean(w,e.extra),write_snapshot_record(w,e.snapshot);
}
RecorderEvent read_recorder_event(Reader& r) {
    RecorderEvent e;
    e.kind=RecorderEvent::Kind(r.u8v()),e.car=r.s32v(),e.time=r.u32v(),e.extra=boolean(r),e.snapshot=read_snapshot_record(r);
    need(e.kind <= RecorderEvent::lap_start, "invalid recorder event kind");
    need(e.car >= -1 && e.car < int(kMaxCars), "invalid recorder event car");
    return e;
}

void write_stop_zone(Writer& w, const StopZone& z) {
    w.u8v(z.active);
    for (u8 v : z.stops) w.u8v(v);
    fw(w,z.base),fw(w,z.spacing);
    for (size_t k=0;k<kMaxCars;++k) fw(w,z.x[k]),fw(w,z.y[k]),fw(w,z.dist[k]);
    w.s32v(z.cars);
}
StopZone read_stop_zone(Reader& r) {
    StopZone z;
    z.active=r.u8v();
    for (u8& v : z.stops) v=r.u8v();
    z.base=fr(r),z.spacing=fr(r);
    for (size_t k=0;k<kMaxCars;++k) z.x[k]=fr(r),z.y[k]=fr(r),z.dist[k]=fr(r);
    z.cars=r.s32v();
    need(z.cars >= 0 && z.cars <= int(kMaxCars), "invalid stop-zone car count");
    return z;
}

void write_flow(Writer& w, const RaceFlow& f) {
    w.u32v(f.clock),w.u16v(f.end_count),w.s32v(f.result),w.u32v(f.result_time),w.u32v(f.ghost),w.u32v(f.record);
    write_splits(w,f.session);
    need(f.entries.size() <= kMaxCars, "too many race-flow entries");
    w.u32v(u32(f.entries.size()));
    for (const EntryRecords& e : f.entries) write_entry(w,e);
    for (const auto& row : f.order.time) for (u32 v : row) w.u32v(v);
    for (s16 v : f.order.lap) s16w(w,v);
    for (s8 v : f.order.count) s8w(w,v);
    for (s8 v : f.order.shown) s8w(w,v);
    for (const auto& row : f.order.car) for (s8 v : row) s8w(w,v);
    need(f.logger.size() <= kMaxCars, "too many logger tables");
    w.u32v(u32(f.logger.size()));
    for (const auto& table : f.logger) {
        need(table.size() <= 20000, "too many logger rows");
        w.u32v(u32(table.size()));
        for (const auto& [k,s] : table) w.s32v(k),write_snapshot_record(w,s);
    }
    need(f.recorder.size() <= 1024, "too many queued recorder events");
    w.u32v(u32(f.recorder.size()));
    for (const RecorderEvent& e : f.recorder) write_recorder_event(w,e);
    write_stop_zone(w,f.zone);
}

RaceFlow read_flow(Reader& r) {
    RaceFlow f;
    f.clock=r.u32v(),f.end_count=r.u16v(),f.result=r.s32v(),f.result_time=r.u32v(),f.ghost=r.u32v(),f.record=r.u32v();
    f.session=read_splits(r);
    const u32 entries=r.u32v();
    need(entries <= kMaxCars, "too many race-flow entries");
    f.entries.reserve(entries);
    for (u32 k=0;k<entries;++k) f.entries.push_back(read_entry(r));
    for (auto& row : f.order.time) for (u32& v : row) v=r.u32v();
    for (s16& v : f.order.lap) v=s16r(r);
    for (s8& v : f.order.count) v=s8r(r);
    for (s8& v : f.order.shown) v=s8r(r);
    for (auto& row : f.order.car) for (s8& v : row) v=s8r(r);
    const u32 tables=r.u32v();
    need(tables <= kMaxCars, "too many logger tables");
    f.logger.resize(tables);
    for (auto& table : f.logger) {
        const u32 rows=r.u32v();
        need(rows <= 20000, "too many logger rows");
        for (u32 k=0;k<rows;++k) {
            const s32 key=r.s32v();
            Snapshot s=read_snapshot_record(r);
            need(table.emplace(key,std::move(s)).second, "duplicate logger row");
        }
    }
    const u32 events=r.u32v();
    need(events <= 1024, "too many queued recorder events");
    f.recorder.reserve(events);
    for (u32 k=0;k<events;++k) f.recorder.push_back(read_recorder_event(r));
    f.zone=read_stop_zone(r);
    return f;
}

void write_control_recorder(Writer& w, const ControlRecorder& r) {
    w.u32v(r.base),w.u32v(r.ptr),w.u8v(r.cur),w.u32v(r.bits),w.s32v(r.steer_before);
    w.bytes(ByteSpan(r.last.data(),r.last.size()));
    boolean(w,r.done),boolean(w,r.written),w.u32v(r.count),w.u32v(r.run),boolean(w,r.bound),w.u32v(r.block),w.u32v(r.capacity);
}
ControlRecorder read_control_recorder(Reader& r) {
    ControlRecorder x;
    x.base=r.u32v(),x.ptr=r.u32v(),x.cur=r.u8v(),x.bits=r.u32v(),x.steer_before=r.s32v();
    Bytes last=r.bytes(x.last.size());
    std::copy(last.begin(),last.end(),x.last.begin());
    x.done=boolean(r),x.written=boolean(r),x.count=r.u32v(),x.run=r.u32v(),x.bound=boolean(r),x.block=r.u32v(),x.capacity=r.u32v();
    return x;
}
void write_control_manager(Writer& w, const ControlManager& m) {
    w.u32v(m.mode),boolean(w,m.playing),w.s32v(m.pool),w.u32v(m.store),w.u32v(m.index),w.u32v(m.used),write_control_recorder(w,m.rec),boolean(w,m.later);
}
ControlManager read_control_manager(Reader& r) {
    ControlManager m;
    m.mode=r.u32v(),m.playing=boolean(r),m.pool=r.s32v(),m.store=r.u32v(),m.index=r.u32v(),m.used=r.u32v(),m.rec=read_control_recorder(r),m.later=boolean(r);
    need(m.mode <= 2, "invalid control manager mode");
    need(m.pool == 0 || m.pool == 1, "control manager pool out of range");
    if (m.mode == 0) {
        need(m.store == 0 && m.rec.block == 0 && m.rec.capacity == kRecordPool - 8, "whole-pool recorder block mismatch");
    } else {
        need(m.store % kRecordStore == 0 && m.store / kRecordStore < 4, "control manager store out of range");
        need(m.rec.block == m.store + store_snapshot(m.later) && m.rec.capacity == store_block(m.later),
             "store recorder block mismatch");
        need(m.index < 4 && m.used < 4, "control manager store cursor out of range");
    }
    need(m.rec.bound && m.rec.base == m.rec.block + 8, "recorder block binding mismatch");
    need(m.rec.ptr >= m.rec.base && m.rec.ptr <= m.rec.block + 8 + m.rec.capacity + 8, "recorder stream cursor out of range");
    need(m.rec.bits <= 8, "recorder bit cursor out of range");
    return m;
}
void write_recorders(Writer& w, const SoloRecorders& s) {
    need(s.pool0.size() == kRecordPool && s.pool1.size() == kRecordPool, "solo recorder pool size mismatch");
    w.bytes32(ByteSpan(s.pool0.data(),s.pool0.size()),kRecordPool);
    w.bytes32(ByteSpan(s.pool1.data(),s.pool1.size()),kRecordPool);
    for (const Snapshot& x : s.snapshot) write_snapshot_record(w,x);
    write_control_manager(w,s.player),write_control_manager(w,s.ghost),write_control_manager(w,s.lap),write_control_manager(w,s.best);
    boolean(w,s.later),boolean(w,s.ghost_empty),boolean(w,s.player_plays),boolean(w,s.ghost_option),boolean(w,s.free_run);
}
SoloRecorders read_recorders(Reader& r) {
    SoloRecorders s;
    s.pool0=r.bytes32(kRecordPool),s.pool1=r.bytes32(kRecordPool);
    need(s.pool0.size() == kRecordPool && s.pool1.size() == kRecordPool, "solo recorder pool size mismatch");
    for (Snapshot& x : s.snapshot) x=read_snapshot_record(r);
    s.player=read_control_manager(r),s.ghost=read_control_manager(r),s.lap=read_control_manager(r),s.best=read_control_manager(r);
    s.later=boolean(r),s.ghost_empty=boolean(r),s.player_plays=boolean(r),s.ghost_option=boolean(r),s.free_run=boolean(r);
    return s;
}

void write_spark(Writer& w, const Spark& p) {
    s16w(w,p.next),s16w(w,p.speed0),vecw(w,p.pos),vecw(w,p.vel),fw(w,p.inv_mass),fw(w,p.size),vecw(w,p.normal),fw(w,p.plane_d),fw(w,p.life),fw(w,p.total),vecw(w,p.last),w.u32v(p.serial);
}
Spark read_spark(Reader& r) {
    Spark p;
    p.next=s16r(r),p.speed0=s16r(r),p.pos=vecr(r),p.vel=vecr(r),p.inv_mass=fr(r),p.size=fr(r),p.normal=vecr(r),p.plane_d=fr(r),p.life=fr(r),p.total=fr(r),p.last=vecr(r),p.serial=r.u32v();
    return p;
}
void write_leaf(Writer& w, const Leaf& p) {
    vecw(w,p.angle),vecw(w,p.pos),vecw(w,p.vel),vecw(w,p.spin),vecw(w,p.normal),fw(w,p.plane_d),fw(w,p.shade),w.u8v(p.shape),vecw(w,p.last_angle),vecw(w,p.last_pos);
}
Leaf read_leaf(Reader& r) {
    Leaf p;
    p.angle=vecr(r),p.pos=vecr(r),p.vel=vecr(r),p.spin=vecr(r),p.normal=vecr(r),p.plane_d=fr(r),p.shade=fr(r),p.shape=r.u8v(),p.last_angle=vecr(r),p.last_pos=vecr(r);
    need(p.shape < 8, "invalid leaf shape");
    return p;
}
void write_sparks(Writer& w, const SparksPersistentState& s) {
    s16w(w,s.active),s16w(w,s.free),w.u32v(s.serial),boolean(w,s.leaves_on);
    for (const Spark& p : s.pool) write_spark(w,p);
    for (u8 v : s.leaf) w.u8v(v);
    for (const Leaf& p : s.leaves) write_leaf(w,p);
    for (u32 v : s.leaf_serial) w.u32v(v);
}
SparksPersistentState read_sparks(Reader& r) {
    SparksPersistentState s;
    s.active=s16r(r),s.free=s16r(r),s.serial=r.u32v(),s.leaves_on=boolean(r);
    need(s.active >= -1 && s.active < 128 && s.free >= -1 && s.free < 128, "invalid particle list head");
    for (Spark& p : s.pool) p=read_spark(r);
    for (u8& v : s.leaf) {
        v=r.u8v();
        need(v <= 1, "invalid leaf occupancy byte");
    }
    for (Leaf& p : s.leaves) p=read_leaf(r);
    for (u32& v : s.leaf_serial) v=r.u32v();
    // List topology is structural exact state: every pool slot occurs exactly once across the active and free lists,
    // links stay in range, and neither list cycles. This catches corruption race_hash cannot see.
    std::array<u8,128> seen{};
    auto walk = [&](s16 head) {
        for (s16 at = head; at != -1;) {
            need(at >= 0 && at < 128, "particle list link out of range");
            need(!seen[size_t(at)], "particle list cycle or duplicate slot");
            seen[size_t(at)] = 1;
            at = s.pool[size_t(at)].next;
        }
    };
    walk(s.active);
    walk(s.free);
    for (u8 v : seen) need(v != 0, "particle pool slot missing from both lists");
    return s;
}

template <size_t N>
void write_matrix_f(Writer& w, const std::array<std::array<F,N>,N>& m) {
    for (const auto& row : m) for (F v : row) fw(w,v);
}
template <size_t N>
void read_matrix_f(Reader& r, std::array<std::array<F,N>,N>& m) {
    for (auto& row : m) for (F& v : row) v=fr(r);
}

Bytes encode_sglb(const ExactRaceSnapshot& s) {
    Writer w;
    w.s32v(s.info.start),w.s32v(s.info.start_type),w.s32v(s.info.seconds),w.s32v(s.info.start_count),w.s32v(s.info.timer_on),w.s32v(s.info.timer);
    w.u8v(s.flow_byte),fw(w,s.time_scale),w.u32v(s.x70),w.u32v(s.ghost_switch);
    w.u8v(u8(s.kind)),w.u8v(s.category),boolean(w,s.effects),boolean(w,s.section),w.s32v(s.ghost_car),boolean(w,s.external_ghost),w.u32v(s.recorder_events_applied);
    for (u32 v : s.logger_frame) w.u32v(v);
    for (u8 v : s.logger_relative) w.u8v(v);
    return w.finish();
}
void parse_sglb(ByteSpan bytes, ExactRaceSnapshot& s) {
    Reader r(bytes);
    s.info.start=r.s32v(),s.info.start_type=r.s32v(),s.info.seconds=r.s32v(),s.info.start_count=r.s32v(),s.info.timer_on=r.s32v(),s.info.timer=r.s32v();
    s.flow_byte=r.u8v(),s.time_scale=fr(r),s.x70=r.u32v(),s.ghost_switch=r.u32v();
    s.kind=Conductor(r.u8v()),s.category=r.u8v(),s.effects=boolean(r),s.section=boolean(r),s.ghost_car=r.s32v(),s.external_ghost=boolean(r),s.recorder_events_applied=r.u32v();
    for (u32& v : s.logger_frame) v=r.u32v();
    for (u8& v : s.logger_relative) {
        v=r.u8v();
        need(v <= 1, "invalid logger-relative byte");
    }
    r.require_done("SGLB");
}

Bytes encode_scar(const ExactRaceSnapshot& s) {
    Writer w;
    need(s.cars.size() == s.posed.size(), "car/posed count mismatch");
    for (size_t k=0;k<s.cars.size();++k) {
        write_car_sparse(w,s.cars[k]);
        w.u8v(s.posed[k]);
    }
    return w.finish();
}
void parse_scar(ByteSpan bytes, ExactRaceSnapshot& s, size_t cars) {
    Reader r(bytes);
    s.cars.assign(cars,Car{});
    s.posed.assign(cars,0);
    for (size_t k=0;k<cars;++k) {
        read_car_sparse(r,s.cars[k]);
        s.posed[k]=r.u8v();
        need(s.posed[k] <= 1, "invalid posed byte");
    }
    r.require_done("SCAR");
}

Bytes encode_sbod(const ExactRaceSnapshot& s) {
    Writer w;
    need(s.bodies.size() == s.cars.size(), "body/car count mismatch");
    w.u32v(u32(s.bodies.size()));
    for (const cx::Body& b : s.bodies) write_body(w,b);
    return w.finish();
}
void parse_sbod(ByteSpan bytes, ExactRaceSnapshot& s, size_t cars) {
    Reader r(bytes);
    const u32 n=r.u32v();
    need(n == cars, "body/car count mismatch");
    s.bodies.clear(),s.bodies.reserve(n);
    for (u32 k=0;k<n;++k) s.bodies.push_back(read_body(r));
    r.require_done("SBOD");
}

Bytes encode_smat(const ExactRaceSnapshot& s) {
    Writer w;
    for (s32 v : s.order) w.s32v(v);
    for (const auto& row : s.gaps.laps) for (s8 v : row) s8w(w,v);
    write_matrix_f(w,s.gaps.gap);
    write_matrix_f(w,s.prox.slip);
    for (const auto& row : s.prox.code) for (u8 v : row) w.u8v(v);
    for (const auto& row : s.pass.timer) for (s16 v : row) s16w(w,v);
    for (const auto& row : s.pass.state) for (u8 v : row) w.u8v(v);
    return w.finish();
}
void parse_smat(ByteSpan bytes, ExactRaceSnapshot& s) {
    Reader r(bytes);
    for (s32& v : s.order) v=r.s32v();
    for (auto& row : s.gaps.laps) for (s8& v : row) v=s8r(r);
    read_matrix_f(r,s.gaps.gap);
    read_matrix_f(r,s.prox.slip);
    for (auto& row : s.prox.code) for (u8& v : row) v=r.u8v();
    for (auto& row : s.pass.timer) for (s16& v : row) v=s16r(r);
    for (auto& row : s.pass.state) for (u8& v : row) v=r.u8v();
    r.require_done("SMAT");
}

Bytes encode_sext(const ExactRaceSnapshot& s) {
    Writer w;
    for (const Car& c : s.cars) {
        fw(w,c.later.ratio);
        for (u8 v : c.later.special) w.u8v(v);
        boolean(w,c.ev.on),fw(w,c.ev.regen_torque),fw(w,c.ev.regen_power),w.u8v(c.ev.waiting);
    }
    need(s.stewards.empty() || s.stewards.size() == s.cars.size(), "event steward count mismatch");
    for (const auto& a : s.stewards) {
        w.s32v(a.stops), w.s32v(a.penalties), w.s32v(a.contact_until_ms);
        boolean(w,a.off), boolean(w,a.touching), boolean(w,a.finished), boolean(w,a.servicing);
    }
    return w.finish();
}
void parse_sext(ByteSpan bytes, ExactRaceSnapshot& s, bool event) {
    Reader r(bytes);
    for (Car& c : s.cars) {
        c.later.ratio=fr(r);
        for (u8& v : c.later.special) v=r.u8v();
        c.ev.on=boolean(r),c.ev.regen_torque=fr(r),c.ev.regen_power=fr(r),c.ev.waiting=r.u8v();
        need(c.ev.waiting <= 1, "invalid electric waiting byte");
    }
    if (event) {
        s.stewards.resize(s.cars.size());
        for (auto& a : s.stewards) {
            a.stops=r.s32v(), a.penalties=r.s32v(), a.contact_until_ms=r.s32v();
            need(a.stops >= 0 && a.stops <= 1000000 && a.penalties >= 0 && a.penalties <= 86400 &&
                 a.contact_until_ms >= -1, "invalid event steward state");
            a.off=boolean(r), a.touching=boolean(r), a.finished=boolean(r), a.servicing=boolean(r);
        }
    }
    r.require_done("SEXT");
}

void write_section_header(Writer& w, suspend::ChunkTag tag, const Bytes& payload) {
    w.bytes(ByteSpan(reinterpret_cast<const u8*>(tag.data()),4));
    w.u32v(1),w.u32v(0),w.u64v(payload.size());
    w.bytes(payload);
}

} // namespace

u32 exact_snapshot_features(const ExactRaceSnapshot& s) {
    using namespace suspend;
    u32 flags = 0;
    if (s.recorders) flags |= kFeatureSoloRecorders;
    if (s.ghost_car >= 0) flags |= kFeatureGhostCar;
    if (!s.flow.logger.empty() || s.x70 || s.ghost_switch) flags |= kFeatureDataLogger;
    bool later = false, electric = false;
    for (const Car& c : s.cars) {
        later = later || c.later.ratio.bits != 0 || std::any_of(c.later.special.begin(),c.later.special.end(),[](u8 v){return v != 0;});
        electric = electric || c.ev.on || c.ev.waiting != 0;
    }
    if (s.section) flags |= kFeaturePointToPoint;
    if (!s.stewards.empty()) flags |= kFeatureEventRules;
    if (later || s.flow.zone.active) flags |= kFeatureLaterBuild;
    if (electric) flags |= kFeatureElectricDrive;
    if (s.sparks.leaves_on || std::any_of(s.sparks.leaf.begin(),s.sparks.leaf.end(),[](u8 v){return v != 0;})) flags |= kFeatureLeafParticles;
    return flags;
}

Bytes encode_exact_snapshot(const ExactRaceSnapshot& s, u64 checkpoint_tick, u64 race_hash) {
    Writer out;
    const u32 cars = u32(s.cars.size());
    const u32 flags = exact_snapshot_features(s);
    std::array<Bytes,8> payloads = {
        encode_sglb(s), encode_scar(s), encode_sbod(s), [&]{ Writer w; write_flow(w,s.flow); return w.finish(); }(),
        encode_smat(s), [&]{ Writer w; w.u32v(s.rng.r),w.u32v(s.rng_before_sparks.r); boolean(w,s.sparks_on); write_sparks(w,s.sparks); return w.finish(); }(),
        s.recorders ? [&]{ Writer w; write_recorders(w,*s.recorders); return w.finish(); }() : Bytes{},
        encode_sext(s)
    };
    static constexpr std::array<suspend::ChunkTag,8> tags = {
        suspend::tag("SGLB"),suspend::tag("SCAR"),suspend::tag("SBOD"),suspend::tag("SFLW"),
        suspend::tag("SMAT"),suspend::tag("SRNG"),suspend::tag("SREC"),suspend::tag("SEXT")};
    for (size_t k : {size_t(0),size_t(1),size_t(2),size_t(3),size_t(4),size_t(5),size_t(7)}) need(!payloads[k].empty(), "empty mandatory snapshot section");
    out.bytes(ByteSpan(reinterpret_cast<const u8*>("GT3ESNAP"),8));
    out.u32v(1),out.u32v(8),out.u64v(checkpoint_tick),out.u64v(race_hash),out.u32v(cars),out.u32v(flags);
    for (size_t k=0;k<8;++k) write_section_header(out,tags[k],payloads[k]);
    return out.finish();
}

ExactSnapshotPackage parse_exact_snapshot(ByteSpan bytes) {
    Reader r(bytes);
    need(r.bytes(8) == Bytes({'G','T','3','E','S','N','A','P'}), "bad exact snapshot magic");
    need(r.u32v() == 1, "unsupported exact snapshot schema");
    const u32 sections = r.u32v();
    need(sections == 8, "exact snapshot section count mismatch");
    ExactSnapshotPackage out;
    out.checkpoint_tick=r.u64v(),out.race_hash=r.u64v(),out.car_count=r.u32v(),out.feature_flags=r.u32v();
    need((out.feature_flags & ~suspend::kKnownFeatureFlags) == 0, "unknown snapshot feature flags");
    need(out.car_count > 0 && out.car_count <= kMaxCars, "invalid exact snapshot car count");
    static constexpr std::array<suspend::ChunkTag,8> tags = {
        suspend::tag("SGLB"),suspend::tag("SCAR"),suspend::tag("SBOD"),suspend::tag("SFLW"),
        suspend::tag("SMAT"),suspend::tag("SRNG"),suspend::tag("SREC"),suspend::tag("SEXT")};
    std::array<Bytes,8> payloads;
    for (size_t k=0;k<8;++k) {
        Bytes tag_bytes=r.bytes(4);
        need(std::equal(tag_bytes.begin(),tag_bytes.end(),tags[k].data()), "exact snapshot section order mismatch");
        need(r.u32v() == 1, "unsupported snapshot section schema");
        need(r.u32v() == 0, "snapshot section reserved word nonzero");
        const u64 n=r.u64v();
        need(n <= r.remaining(), "snapshot section beyond end");
        need(n <= suspend::kMaxLargeChunkBytes, "snapshot section too large");
        payloads[k]=r.bytes(size_t(n));
    }
    r.require_done("GSNP");
    parse_sglb(payloads[0],out.state);
    parse_scar(payloads[1],out.state,out.car_count);
    parse_sbod(payloads[2],out.state,out.car_count);
    {
        Reader sr(payloads[3]);
        need(!payloads[3].empty(), "empty SFLW section");
        out.state.flow=read_flow(sr);
        sr.require_done("SFLW");
    }
    parse_smat(payloads[4],out.state);
    {
        Reader sr(payloads[5]);
        need(!payloads[5].empty(), "empty SRNG section");
        out.state.rng.r=sr.u32v(),out.state.rng_before_sparks.r=sr.u32v(),out.state.sparks_on=boolean(sr),out.state.sparks=read_sparks(sr);
        sr.require_done("SRNG");
    }
    if (!payloads[6].empty()) {
        Reader sr(payloads[6]);
        out.state.recorders=read_recorders(sr);
        sr.require_done("SREC");
    } else need((out.feature_flags & suspend::kFeatureSoloRecorders) == 0, "missing solo recorder state");
    parse_sext(payloads[7],out.state,(out.feature_flags & suspend::kFeatureEventRules) != 0);
    need(out.state.cars.size() == out.car_count, "snapshot car count mismatch");
    return out;
}

ExactRaceSnapshot capture_exact_snapshot(const ExactRace& race) {
    ExactRaceSnapshot out;
    out.info=race.info_,out.flow_byte=race.flow_byte_,out.time_scale=race.time_scale_,out.x70=race.x70_,out.ghost_switch=race.ghost_switch_;
    out.kind=race.kind_,out.category=race.category_,out.effects=race.effects_,out.section=race.section_marks_.has_value();
    out.cars=race.cars_;
    out.stewards=race.stewards_;
    for (Car& c : out.cars) c.pedal = {};
    out.bodies=race.bodies_;
    for (cx::Body& b : out.bodies) {
        b.course=nullptr,b.rumble=nullptr;
        b.rsum.fill(F::raw(0)),b.r2.fill(F::raw(0));
    }
    out.posed=race.posed_,out.order=race.order_,out.flow=race.flow_,out.gaps=race.gaps_,out.prox=race.prox_,out.pass=race.pass_;
    out.rng=race.rng_,out.rng_before_sparks=race.rng_step_;
    out.recorders=race.rec_,out.ghost_car=race.ghost_car_,out.external_ghost=race.external_ghost_,out.recorder_events_applied=u32(race.rec_applied_);
    out.logger_frame=race.flow_in_.logger_frame,out.logger_relative=race.flow_in_.logger_relative;
    out.sparks_on=race.sparks_on_,out.sparks=capture_sparks_state(race.sparks_);
    return out;
}

void install_exact_snapshot(ExactRace& race, const ExactRaceSnapshot& state) {
    need(state.cars.size() == race.cars_.size(), "snapshot car count mismatch");
    need(state.stewards.size() == race.stewards_.size(), "snapshot event rules mismatch");
    need(state.bodies.size() == race.bodies_.size(), "snapshot body count mismatch");
    need(state.posed.size() == race.cars_.size(), "snapshot posed count mismatch");
    std::vector<Behaviour> behaviour;
    behaviour.reserve(race.cars_.size());
    for (const Car& c : race.cars_) behaviour.push_back(c.behaviour);

    race.info_=state.info,race.flow_byte_=state.flow_byte,race.time_scale_=state.time_scale,race.x70_=state.x70,race.ghost_switch_=state.ghost_switch;
    race.kind_=state.kind,race.category_=state.category,race.effects_=state.effects;
    race.cars_=state.cars;
    race.stewards_=state.stewards;
    for (size_t k=0;k<race.cars_.size();++k) {
        race.cars_[k].behaviour=behaviour[k];
        race.cars_[k].pedal={};
    }
    race.bodies_=state.bodies;
    for (size_t k=0;k<race.bodies_.size();++k) {
        cx::Body& b=race.bodies_[k];
        b.course=race.course_->collision.get(),b.rumble=nullptr,b.behaviour=race.cars_[k].behaviour;
    }
    cx::pair_tables(race.bodies_);
    race.posed_=state.posed,race.order_=state.order,race.flow_=state.flow,race.gaps_=state.gaps,race.prox_=state.prox,race.pass_=state.pass;
    race.rng_=state.rng,race.rng_step_=state.rng_before_sparks;
    race.rec_=state.recorders,race.ghost_car_=state.ghost_car,race.external_ghost_=state.external_ghost,race.rec_applied_=state.recorder_events_applied;
    race.flow_in_.logger_frame=state.logger_frame,race.flow_in_.logger_relative=state.logger_relative;
    race.flow_in_.start_count=state.info.start_count,race.flow_in_.start_type=state.info.start_type,race.flow_in_.flow=state.flow_byte,race.pit_in_.config=state.flow_byte;
    race.sparks_on_=state.sparks_on;
    install_sparks_state(race.sparks_,state.sparks);
    race.ran_=false;
    race.events_.clear(),race.pit_events_.clear(),race.hits_.clear(),race.particles_.clear(),race.car_contacts_.clear();
    race.hit_.assign(race.cars_.size(),0),race.hit_43c_.assign(race.cars_.size(),0),race.inputs_.clear();
}

} // namespace gt3r::sim::exact
