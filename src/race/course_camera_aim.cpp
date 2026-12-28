#include "race/course_camera_aim.h"

#include "base/ee_float.h"
#include "base/ee_math.h"

#include <algorithm>
#include <cmath>

namespace gt3r::race {

namespace {

using ee::F;

constexpr float kPi = 3.14159265f;
constexpr float kToDeg = 57.29578f;

// fn_00206260: a - b, brought into -180 .. 180 by one turn.
F diff(F a, F b) {
    F d = a - b;
    if (F(180.0f) < d) d = d - F(360.0f);
    if (d < F(-180.0f)) d = d + F(360.0f);
    return d;
}

// fn_002062B0: into 0 .. 360 by whole turns (truncated), from below as 360 - (|a| mod 360).
F wrap360(F a) {
    const F turn = F(360.0f);
    if (turn < a) a = a - ee::int_to_f(ee::to_int(a / turn)) * turn;
    if (a < F(0.0f)) {
        a = -a;
        a = a - ee::int_to_f(ee::to_int(a / turn)) * turn;
        a = turn - a;
    }
    return a;
}

// fn_00206460 on the curve fn_00206330(1, 0, 2): ((0 t - 0.5) t + 1) t 2, t clamped to 0 .. 1.
F ease(F t) {
    if (t < F(0.0f)) t = F(0.0f);
    if (F(1.0f) < t) t = F(1.0f);
    F p = F(0.0f) * t;
    p = p + F(-0.5f);
    p = p * t;
    p = p + F(1.0f);
    p = p * t;
    return p * F(2.0f);
}

} // namespace

float angle_diff(float a, float b) { return diff(F(a), F(b)).host(); }
float angle_wrap360(float a) { return wrap360(F(a)).host(); }
float aim_yaw(const render::Vec3& v) { return (kPi - std::atan2(v.x, v.z)) * kToDeg; }
float aim_pitch(const render::Vec3& v) { return -std::atan2(v.y, std::hypot(v.x, v.z)) * kToDeg; }

render::Vec3 aim_direction(float yaw, float pitch) {
    const float a = kPi - yaw / kToDeg, p = pitch / kToDeg;
    return {std::cos(p) * std::sin(a), -std::sin(p), std::cos(p) * std::cos(a)};
}

void OperatorNoise::reset(u32 seed) {
    x = target = v = 0;
    frames = calls = 0;
    rng.x = seed;
}

void OperatorNoise::step(float amp_in) {
    // fn_00206D08: a draw every frame; every third frame a chance of a new target.
    rng.next();
    const F r = F(rng.rand01());
    if (calls < 2) {
        ++calls;
    } else {
        calls = 0;
        F amp = F(amp_in);
        if (amp < F(0.0f)) amp = -amp;
        if (F(1.0f) < amp) amp = F(1.0f);
        const F p = amp * F::raw(0xBE2147A8u) + F::raw(0x3F7E4B17u); // -0.1575, 0.99333
        if (p < r) {
            rng.next();
            (void)rng.rand01(); // a draw whose value is never used
            const F r3 = F(rng.rand01());
            frames = 0;
            target = (((r3 * F(0.8f)) + F(0.2f)) * F(256.0f) - F(128.0f)).host();
        }
    }
    // fn_00206E68: v += (60 n (target - x) - 10 v) / 60, x += v / 60 (n the frames, at least 1).
    if (frames <= 0) ++frames;
    const F n = ee::int_to_f(frames);
    F a = n * F(60.0f);
    const F e = F(target) - F(x);
    const F b = F(v) * F(-10.0f);
    a = a * e;
    a = a + b;
    a = a / F(60.0f);
    const F nv = F(v) + a;
    v = nv.host();
    x = (F(x) + nv / F(60.0f)).host();
}

void AimFilter::push(float theta) {
    // fn_00206520: the history (128 long; only the last two count) and its newest change.
    if (count < 128) ++count;
    const float prev = newest;
    newest = theta;
    delta = count >= 2 ? diff(F(theta), F(prev)).host() : 0.0f;
}

float AimFilter::lead(float k_in) const {
    const F k = F(k_in);
    const F d = F(delta) * F(5.0f);
    const F at = F(newest) + d;
    if (F(0.0f) < d) {
        const F kp = k * ease(d / (k * F(3.0f)));
        if (!(kp < F(0.0f))) return (at + kp).host();
        const F nd = -kp;
        return (at + (-k) * ease(nd / (k * F(3.0f)))).host();
    }
    if (d < F(0.0f)) {
        const F nd = -d;
        return (at + (-k) * ease(nd / (k * F(3.0f)))).host();
    }
    return (at + d).host();
}

float AimFilter::reset(float cur, float target, float k, int mode_in, float scale, u32 seed) {
    F c = F(cur);
    if (mode_in == 1) { // scale ((k 0.4) cos(cur))
        const F a = c * F(kPi) / F(180.0f);
        F off = F(k) * F(0.4f);
        off = off * ee::cos(a);
        off = F(scale) * off;
        c = c - off;
    }
    out = c.host();
    count = 0, delta = 0, newest = target; // fn_002064B8: the history holds the target
    push(out);
    v = diff(c, F(target)).host();
    noise.reset(seed);
    mode = mode_in;
    return out;
}

float AimFilter::step(float theta_in, float k_in, float scale, bool full_gain) {
    noise.step(1.0f);
    const F k = F(k_in);
    F theta = F(theta_in);
    if (mode == 1) { // ((scale 0.4) k) cos(theta)
        const F a = theta * F(kPi) / F(180.0f);
        F off = F(scale) * F(0.4f);
        off = off * k;
        off = off * ee::cos(a);
        theta = theta - off;
    }
    push(theta.host());
    const F ahead = F(lead(k_in));
    const F e0 = diff(theta, F(out));
    F e = ahead - theta;
    e = e0 + e;
    F g = (F(noise.value()) + F(1.0f)) * F(0.5f);
    g = g + F(0.2f);
    if (full_gain) g = F(1.0f);
    F a = g * F(300.0f);
    a = a * e;
    a = a + F(v) * F(-30.0f);
    a = a / F(60.0f);
    F dv = a + a;
    if (!full_gain) {
        if (F(0.0f) < dv) {
            if (F(25.0f) < dv) dv = F(25.0f);
        } else if (dv < F(-25.0f)) {
            dv = F(-25.0f);
        }
    }
    F nv = F(v) + dv;
    if (nv < F(0.0f)) {
        if (nv < F(-250.0f)) nv = F(-250.0f);
    } else if (F(250.0f) < nv) {
        nv = F(250.0f);
    }
    v = nv.host();
    out = wrap360(F(out) + nv / F(60.0f)).host();
    return out;
}

float ZoomSpring::step(float want_in, float progress) {
    const F x0 = F(x), w = F(want_in);
    want = want_in;
    F pull = (w - x0) * F(30.0f);
    if (x0 < w) pull = pull * F(progress);
    F nv = F(v) + (pull + F(v) * F(-10.0f)) / F(60.0f);
    if (F(10.0f) < nv) nv = F(10.0f);
    if (nv < F(-30.0f)) nv = F(-30.0f);
    v = nv.host();
    x = (x0 + nv / F(60.0f)).host();
    return x;
}

CourseCameraAim::Out CourseCameraAim::step(const In& in) {
    const render::Vec3 to = in.aim - in.eye;
    const float yaw_raw = aim_yaw(to), pitch_raw = aim_pitch(to);
    Out o;
    if (!started_) {
        // The shot's first frame (DesignerCamera +0xDC): the zoom set, the filters reset. A car
        // shot's filters start turning from where the aim was a frame ago (target state +0x94:
        // the aim point without its lift, kept while the cameras follow the same car), plus
        // mode 1's yaw seed.
        started_ = true;
        const float k = (F(30.0f) / F(in.zoom)).host(); // 30 / the record's zoom
        float yaw_t = yaw_raw, pitch_t = pitch_raw;
        if (in.at_car) {
            if (!in.kind_400 && last_aim_) {
                const render::Vec3 back = *last_aim_ - in.eye;
                pitch_t = aim_pitch(back), yaw_t = aim_yaw(back);
            }
            if (in.yaw_offset) yaw_t = (F(yaw_t) + F(*in.yaw_offset)).host();
        }
        bob_.reset(in.seeds[0]);
        o.yaw = yaw_.reset(yaw_raw, yaw_t, k, 0, 1.0f, in.seeds[1]);
        o.pitch = pitch_.reset(pitch_raw, pitch_t, k, in.at_car ? 1 : 0, 1.0f, in.seeds[2]);
        o.zoom = in.wide ? *in.wide : in.zoom;
        zoom_.reset(o.zoom);
        o.target = in.eye + aim_direction(o.yaw, o.pitch) * render::length(to);
        prev_ = cur_ = o;
        return o;
    }
    o.zoom = zoom_.step(in.zoom, in.progress);
    const F k = F(30.0f) / F(o.zoom);
    if (in.at_car) {
        o.yaw = yaw_.step(yaw_raw, k.host(), 1.0f, false);
        o.pitch = pitch_.step(pitch_raw, k.host(), 1.0f, false);
        // The bob: a second spring, its odds raised by the yaw's speed, tips the pitch by up to
        // a third of min(k, 5) degrees as the camera pans.
        F pan = F(yaw_.v);
        if (F(30.0f) <= pan) pan = F(30.0f);
        if (pan <= F(-30.0f)) pan = F(-30.0f);
        bob_.step((pan / F(30.0f)).host());
        const F k5 = F(5.0f) < k ? F(5.0f) : k;
        F tip = F(bob_.value()) / F(3.0f);
        tip = tip * k5;
        tip = tip * pan;
        tip = tip / F(30.0f);
        o.pitch = (F(o.pitch) + tip).host();
    } else { // aimed at its target curves: no filter
        o.yaw = yaw_raw, o.pitch = pitch_raw;
    }
    o.target = in.eye + aim_direction(o.yaw, o.pitch) * render::length(to);
    prev_ = cur_, cur_ = o;
    return o;
}

CourseCameraAim::Out CourseCameraAim::advance(const In& in, double dt) {
    constexpr double kFrame = 1.0 / 60.0;
    if (!started_) {
        step(in);
        acc_ = 0;
    } else {
        acc_ += dt;
        for (int n = 0; acc_ >= kFrame && n < 12; ++n) {
            acc_ -= kFrame;
            // This frame's moment: acc_ seconds before now, within the last dt.
            const float t = dt > 0 ? float(std::clamp(1.0 - acc_ / dt, 0.0, 1.0)) : 1.0f;
            In at = in;
            at.eye = last_in_.eye + (in.eye - last_in_.eye) * t;
            at.aim = last_in_.aim + (in.aim - last_in_.aim) * t;
            at.zoom = last_in_.zoom + (in.zoom - last_in_.zoom) * t;
            at.progress = last_in_.progress + (in.progress - last_in_.progress) * t;
            step(at);
        }
        if (acc_ > kFrame) acc_ = 0;
    }
    last_in_ = in;
    return blend(float(acc_ * 60.0));
}

CourseCameraAim::Out CourseCameraAim::blend(float frac) const {
    const float t = std::clamp(frac, 0.0f, 1.0f);
    Out o = cur_;
    o.yaw = prev_.yaw + angle_diff(cur_.yaw, prev_.yaw) * t;
    // The pitch wraps too: just above level it is 359.x one frame and -0.x the next (the
    // filter's angle is kept in 0 .. 360, the bob's tip is added after). Blended straight, it
    // swung through 180 degrees for a frame (issue 402's flashes of sky or road).
    o.pitch = prev_.pitch + angle_diff(cur_.pitch, prev_.pitch) * t;
    o.zoom = prev_.zoom + (cur_.zoom - prev_.zoom) * t;
    return o;
}

} // namespace gt3r::race
