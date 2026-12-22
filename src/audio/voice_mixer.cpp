#include "audio/voice_mixer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>

namespace gt3r {

// The envelope's step, once a voice a sample: inlined into its callers' loops (run_envelope, render_voice; in this file).
#if defined(_MSC_VER)
#define GT3R_MIX_INLINE __forceinline
#else
#define GT3R_MIX_INLINE inline __attribute__((always_inline))
#endif

namespace {

constexpr s32 kEnvMax = 0x7FFF;
// Volume changes are slewed so register-style updates at frame rate do not
// produce zipper noise: full scale in ~5 ms (unless set_volume_ramp(false)). (The SPU2
// applies register writes at once; the game limits its own steps for engine notes.)
constexpr s32 kVolSlew = 0x3FFF / 256 + 1;
constexpr u8 kFlagEnd = 1, kFlagRepeat = 2, kFlagLoopStart = 4;

// The SPU's 4-point Gaussian interpolation table (hardware constant, as
// documented in "psx-spx"; the SPU2 uses the same filter). Indexed by bits
// 4..11 of the pitch counter.
// The sinc filter: 16 taps, 256 fractional positions, four cutoff bands.
// Band b serves voices whose pitch (source rate / 48 kHz) is at most
// kSincBandPitch[b]; its cutoff is 0.9 of the output Nyquist divided by that
// pitch, so a sample played faster than its rate is low-passed before it is
// resampled (no aliasing on high engine notes). Kaiser window, beta 6. Each
// row sums to 0x7FFF (unity at DC). Tap k weighs the window's sample k; the
// output falls t of the way from sample 7 to sample 8. 32 KB, built once.
constexpr int kSincTaps = 16, kSincPhases = 256, kSincBands = 4;
constexpr u16 kSincBandPitch[kSincBands] = {0x1000, 0x1800, 0x2400, 0x4000};
using SincTable = std::array<std::array<std::array<s16, kSincTaps>, kSincPhases>, kSincBands>;

double bessel_i0(double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 32; ++k) {
        term *= (x / (2 * k)) * (x / (2 * k));
        sum += term;
    }
    return sum;
}

const SincTable& sinc_table() {
    static const auto table = [] {
        auto t = std::make_unique<SincTable>();
        constexpr double kPi = 3.14159265358979323846, kBeta = 6.0;
        const double i0b = bessel_i0(kBeta);
        for (int b = 0; b < kSincBands; ++b) {
            const double fc = 0.9 * 4096.0 / kSincBandPitch[b];
            for (int ph = 0; ph < kSincPhases; ++ph) {
                const double frac = ph / double(kSincPhases);
                double w[kSincTaps], sum = 0;
                for (int k = 0; k < kSincTaps; ++k) {
                    const double x = (k - 7) - frac;
                    const double r = x / 8.5; // window half-width: just past the outermost tap
                    const double win = std::abs(r) < 1 ? bessel_i0(kBeta * std::sqrt(1 - r * r)) / i0b : 0;
                    const double sinc = x == 0 ? 1.0 : std::sin(kPi * fc * x) / (kPi * fc * x);
                    w[k] = sinc * win;
                    sum += w[k];
                }
                int total = 0;
                for (int k = 0; k < kSincTaps; ++k)
                    total += (*t)[b][ph][k] = s16(std::lround(w[k] / sum * 32767.0));
                (*t)[b][ph][frac < 0.5 ? 7 : 8] += s16(32767 - total); // rounding to the nearest tap
            }
        }
        return t;
    }();
    return *table;
}

int sinc_band(u16 hw_pitch) {
    int b = 0;
    while (b < kSincBands - 1 && hw_pitch > kSincBandPitch[b]) ++b;
    return b;
}

constexpr s16 kGauss[512] = {
    -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1,
    0, 0, 0, 0, 0, 0, 0, 1,
    1, 1, 1, 2, 2, 2, 3, 3,
    3, 4, 4, 5, 5, 6, 7, 7,
    8, 9, 9, 10, 11, 12, 13, 14,
    15, 16, 17, 18, 19, 21, 22, 24,
    25, 27, 28, 30, 32, 33, 35, 37,
    39, 41, 44, 46, 48, 51, 53, 56,
    58, 61, 64, 67, 70, 73, 77, 80,
    84, 87, 91, 95, 99, 103, 107, 111,
    116, 120, 125, 130, 135, 140, 145, 150,
    156, 161, 167, 173, 179, 186, 192, 199,
    205, 212, 219, 227, 234, 242, 250, 257,
    266, 274, 283, 291, 300, 309, 319, 328,
    338, 348, 358, 369, 379, 390, 401, 412,
    424, 436, 448, 460, 473, 485, 498, 512,
    525, 539, 553, 567, 582, 597, 612, 627,
    643, 659, 675, 692, 708, 726, 743, 761,
    779, 797, 816, 835, 854, 874, 894, 914,
    935, 956, 977, 999, 1020, 1043, 1066, 1089,
    1112, 1136, 1160, 1184, 1209, 1234, 1260, 1286,
    1312, 1339, 1366, 1394, 1422, 1450, 1479, 1508,
    1537, 1567, 1598, 1628, 1660, 1691, 1723, 1756,
    1789, 1822, 1856, 1890, 1924, 1959, 1995, 2031,
    2067, 2104, 2141, 2179, 2217, 2256, 2295, 2334,
    2374, 2415, 2456, 2497, 2539, 2582, 2624, 2668,
    2712, 2756, 2801, 2846, 2892, 2938, 2985, 3032,
    3079, 3128, 3176, 3225, 3275, 3325, 3376, 3427,
    3479, 3531, 3584, 3637, 3691, 3745, 3799, 3855,
    3910, 3967, 4023, 4081, 4138, 4197, 4255, 4315,
    4374, 4435, 4495, 4557, 4619, 4681, 4744, 4807,
    4871, 4935, 5000, 5065, 5131, 5197, 5264, 5332,
    5399, 5468, 5536, 5606, 5676, 5746, 5817, 5888,
    5959, 6032, 6104, 6177, 6251, 6325, 6400, 6475,
    6550, 6626, 6702, 6779, 6856, 6934, 7012, 7091,
    7170, 7249, 7329, 7409, 7490, 7571, 7652, 7734,
    7816, 7900, 7983, 8066, 8150, 8234, 8319, 8404,
    8489, 8575, 8661, 8748, 8834, 8922, 9009, 9097,
    9185, 9273, 9362, 9451, 9541, 9630, 9720, 9811,
    9901, 9992, 10083, 10174, 10266, 10358, 10450, 10542,
    10635, 10727, 10820, 10913, 11007, 11100, 11194, 11288,
    11382, 11476, 11571, 11665, 11760, 11855, 11950, 12045,
    12140, 12236, 12331, 12427, 12522, 12618, 12714, 12809,
    12905, 13001, 13097, 13193, 13289, 13385, 13481, 13577,
    13673, 13769, 13865, 13961, 14056, 14152, 14248, 14343,
    14439, 14534, 14630, 14725, 14820, 14915, 15010, 15104,
    15199, 15293, 15387, 15481, 15575, 15669, 15762, 15855,
    15948, 16041, 16133, 16226, 16317, 16409, 16500, 16592,
    16682, 16773, 16863, 16953, 17042, 17131, 17220, 17308,
    17396, 17484, 17571, 17658, 17744, 17830, 17916, 18001,
    18086, 18170, 18254, 18337, 18420, 18502, 18584, 18665,
    18746, 18826, 18905, 18985, 19063, 19141, 19219, 19295,
    19372, 19447, 19522, 19597, 19671, 19744, 19816, 19888,
    19959, 20030, 20100, 20169, 20238, 20306, 20373, 20439,
    20505, 20570, 20634, 20698, 20760, 20822, 20884, 20944,
    21004, 21063, 21121, 21178, 21235, 21290, 21345, 21399,
    21452, 21505, 21556, 21607, 21657, 21706, 21754, 21801,
    21848, 21893, 21938, 21982, 22025, 22066, 22107, 22148,
    22187, 22225, 22262, 22299, 22334, 22369, 22402, 22435,
    22467, 22498, 22527, 22556, 22584, 22611, 22637, 22662,
    22686, 22709, 22731, 22752, 22772, 22791, 22809, 22826,
    22842, 22857, 22872, 22885, 22897, 22908, 22918, 22927,
    22935, 22942, 22948, 22953, 22957, 22960, 22962, 22963,
};

} // namespace

VoiceMixer::VoiceMixer() {
    for (auto& v : voices_) v.gen = 1;
    changes_.reserve(64);
}

VoiceMixer::Voice* VoiceMixer::find(VoiceId id) {
    u32 idx = id.value & 0x1FF;
    if (!id.valid() || idx >= u32(kAllVoices)) return nullptr;
    Voice& v = voices_[idx];
    return (v.gen == (id.value >> 9) && v.phase != Phase::Off) ? &v : nullptr;
}

const VoiceMixer::Voice* VoiceMixer::find(VoiceId id) const { return const_cast<VoiceMixer*>(this)->find(id); }

VoiceId VoiceMixer::key_on(const VoiceParams& p) {
    if (!p.data || p.start + PsAdpcmDecoder::kFrameBytes > p.data->size()) return {};
    std::lock_guard lock(mutex_);
    // A free voice while fewer than the limit sound. Otherwise steal like the
    // game's allocator: only voices whose priority value is >= the request's,
    // preferring the highest value, then the oldest.
    int pick = -1, sounding = 0;
    for (int i = 0; i < kMaxVoices; ++i) {
        if (voices_[i].phase != Phase::Off) ++sounding;
        else if (pick < 0) pick = i;
    }
    if (sounding >= voice_limit_.load()) pick = -1;
    if (pick < 0) {
        int best_prio = -1;
        u64 best_age = ~0ull;
        for (int i = 0; i < kMaxVoices; ++i) {
            if (voices_[i].phase == Phase::Off) continue;
            const Voice& v = voices_[i];
            if (v.priority < p.priority) continue;
            if (v.priority > best_prio || (v.priority == best_prio && v.age < best_age))
                best_prio = v.priority, best_age = v.age, pick = i;
        }
    }
    if (pick < 0) return {};
    return key_on_at(pick, p);
}

VoiceId VoiceMixer::key_on_spare(int spare, const VoiceParams& p) {
    if (spare < 0 || spare >= kSpareVoices || !p.data || p.start + PsAdpcmDecoder::kFrameBytes > p.data->size()) return {};
    std::lock_guard lock(mutex_);
    return key_on_at(kMaxVoices + spare, p);
}

VoiceId VoiceMixer::key_on_at(int pick, const VoiceParams& p) {
    Voice& v = voices_[pick];
    u32 gen = (v.gen + 1) & 0x7FFFFF;
    v = Voice{};
    v.gen = gen ? gen : 1;
    v.phase = Phase::Attack;
    v.data = p.data;
    v.addr = v.loop_addr = p.start;
    v.hw_pitch = hardware_pitch(p.pitch);
    v.vol_l = v.target_l = p.vol_l;
    v.vol_r = v.target_r = p.vol_r;
    v.adsr1 = p.adsr1;
    v.adsr2 = p.adsr2;
    v.reverb = p.reverb;
    v.priority = p.priority;
    v.bus = u8(p.bus);
    v.age = ++clock_;
    const VoiceId id{u32(pick) | (v.gen << 9)};
    if (rendering_) {
        Change c(Change::Kind::KeyOn, id);
        c.voice = v;
        changes_.push_back(std::move(c));
    }
    return id;
}

u16 VoiceMixer::hardware_pitch(u16 game_pitch) { return u16(std::min<u32>((u32(game_pitch) * 0xEB3) >> 12, 0x4000)); }

void VoiceMixer::key_off(VoiceId id) {
    std::lock_guard lock(mutex_);
    change({Change::Kind::KeyOff, id});
}

void VoiceMixer::stop(VoiceId id) {
    std::lock_guard lock(mutex_);
    change({Change::Kind::Stop, id});
}

void VoiceMixer::stop_all() {
    std::lock_guard lock(mutex_);
    change({Change::Kind::StopAll});
}

void VoiceMixer::set_pitch(VoiceId id, u16 pitch) {
    std::lock_guard lock(mutex_);
    change({Change::Kind::Pitch, id, pitch});
}

void VoiceMixer::set_volume(VoiceId id, s16 l, s16 r) {
    std::lock_guard lock(mutex_);
    change({Change::Kind::Volume, id, 0, l, r});
}

void VoiceMixer::set_priority(VoiceId id, u8 priority) {
    std::lock_guard lock(mutex_);
    change({Change::Kind::Priority, id, priority});
}

// The table takes the change at once (the game's next calls see it). While a block renders
// from its own copy, the change is also kept and made again on the rendered voices after it.
// The reverb's are kept only: the block's reverb_ is the mixing thread's until it ends.
void VoiceMixer::change(Change c) {
    const bool reverb = c.kind == Change::Kind::Reverb || c.kind == Change::Kind::ReverbDepth;
    if (!rendering_ || !reverb) apply(c);
    if (rendering_) changes_.push_back(std::move(c));
}

void VoiceMixer::apply(const Change& c) {
    using Kind = Change::Kind;
    switch (c.kind) {
    case Kind::KeyOn: voices_[c.id.value & 0x1FF] = c.voice; return;
    case Kind::StopAll:
        for (auto& v : voices_) {
            v.phase = Phase::Off;
            v.data.reset();
        }
        return;
    case Kind::Reverb:
        if (c.value != reverb_.mode()) reverb_.set_mode(c.value);
        reverb_.set_depth(c.l, c.r);
        return;
    case Kind::ReverbDepth: reverb_.set_depth(c.l, c.r); return;
    default: break;
    }
    Voice* v = find(c.id);
    if (!v) return;
    switch (c.kind) {
    case Kind::KeyOff:
        if (v->phase != Phase::Release) v->env_counter = 0;
        v->phase = Phase::Release;
        break;
    case Kind::Stop:
        v->phase = Phase::Off;
        v->data.reset();
        break;
    case Kind::Pitch: v->hw_pitch = hardware_pitch(u16(c.value)); break;
    case Kind::Volume:
        v->target_l = c.l;
        v->target_r = c.r;
        break;
    case Kind::Priority: v->priority = u8(c.value); break;
    default: break;
    }
}

bool VoiceMixer::playing(VoiceId id) const {
    std::lock_guard lock(mutex_);
    return find(id) != nullptr;
}

bool VoiceMixer::releasing(VoiceId id) const {
    std::lock_guard lock(mutex_);
    const Voice* v = find(id);
    return v && v->phase == Phase::Release;
}

int VoiceMixer::active_voices() const {
    std::lock_guard lock(mutex_);
    return int(std::count_if(voices_.begin(), voices_.end(), [](const Voice& v) { return v.phase != Phase::Off; }));
}

int VoiceMixer::keyed_voices() const {
    std::lock_guard lock(mutex_);
    return int(std::count_if(voices_.begin(), voices_.begin() + kMaxVoices, [](const Voice& v) { return v.phase != Phase::Off; }));
}

float VoiceMixer::envelope(VoiceId id) const {
    std::lock_guard lock(mutex_);
    const Voice* v = find(id);
    return v ? float(v->env) / kEnvMax : 0.0f;
}

void VoiceMixer::set_master_volume(float v) {
    std::lock_guard lock(mutex_);
    master_ = std::clamp(v, 0.0f, 2.0f);
}

void VoiceMixer::set_bus_gain(VoiceBus bus, float gain) {
    std::lock_guard lock(mutex_);
    bus_gain_[size_t(bus)] = s32(std::lround(std::clamp(gain, 0.0f, 1.0f) * 65536.0f));
}

float VoiceMixer::bus_gain(VoiceBus bus) const {
    std::lock_guard lock(mutex_);
    return float(bus_gain_[size_t(bus)]) / 65536.0f;
}

void VoiceMixer::set_interpolation(Interpolation i) {
    std::lock_guard lock(mutex_);
    interp_ = i;
}

void VoiceMixer::set_voice_limit(int n) { voice_limit_ = std::clamp(n, kVoices, kMaxVoices); }

void VoiceMixer::set_reverb(int mode, s16 depth_l, s16 depth_r) {
    std::lock_guard lock(mutex_);
    reverb_mode_ = mode, reverb_depth_ = depth_l;
    change({Change::Kind::Reverb, {}, mode, depth_l, depth_r});
}

void VoiceMixer::set_reverb_depth(s16 depth_l, s16 depth_r) {
    std::lock_guard lock(mutex_);
    reverb_depth_ = depth_l;
    change({Change::Kind::ReverbDepth, {}, 0, depth_l, depth_r});
}

int VoiceMixer::reverb_mode() const {
    std::lock_guard lock(mutex_);
    return reverb_mode_;
}

s16 VoiceMixer::reverb_depth() const {
    std::lock_guard lock(mutex_);
    return reverb_depth_;
}

void VoiceMixer::set_tick_hook(std::function<void()> hook, u32 samples_per_tick) {
    std::lock_guard lock(hook_mutex_);
    hook_ = std::move(hook);
    samples_per_tick_ = hook_ ? std::max<u32>(1, samples_per_tick) : 0;
    until_tick_ = 0;
}

// Decodes the voice's next frame, following the frame flags the way the SPU
// does: a loop-start frame latches the loop address; after an end frame the
// voice jumps to the loop address if the repeat flag is set, else it stops
// (false, and the voice is marked ended).
bool VoiceMixer::next_frame(Voice& v) {
    if (v.frame_flags & kFlagEnd) {
        if (v.frame_flags & kFlagRepeat) {
            v.addr = v.loop_addr;
        } else {
            v.ended = true;
            return false;
        }
    }
    if (v.addr + PsAdpcmDecoder::kFrameBytes > v.data->size()) {
        v.ended = true;
        return false;
    }
    const u8* f = v.data->data() + v.addr;
    if (f[1] & kFlagLoopStart) v.loop_addr = v.addr;
    v.frame_flags = v.dec.decode_frame(f, v.block);
    v.addr += PsAdpcmDecoder::kFrameBytes;
    v.block_pos = 0;
    return true;
}

// The voice's next `want` decoded samples, in order, into `dst`. Returns how many it
// gave: fewer than `want` when the voice ended (the sample that found the end is not given).
size_t VoiceMixer::pull_samples(Voice& v, s16* dst, size_t want) {
    size_t got = 0;
    while (got < want) {
        if (v.block_pos >= 28 && !next_frame(v)) break;
        const size_t k = std::min(size_t(28 - v.block_pos), want - got);
        std::copy_n(v.block + v.block_pos, k, dst + got);
        v.block_pos += int(k);
        got += k;
    }
    return got;
}

// One envelope step in the hardware's counter model. A rate (0..127) picks a
// step and a counter increment: rates below 44 move every sample by a step
// scaled up by 2^(11 - rate/4); higher rates move by the base step every
// 2^(rate/4 - 11) samples. A rate with every bit of its field set never
// moves. Exponential decrease scales the step by the level; exponential
// increase slows down above 0x6000. Returns false once the level has hit
// the end of its range in the direction of travel.
namespace {
// The step and counter increment of one envelope tick at level `env`.
GT3R_MIX_INLINE void env_rate(int rate, int rate_mask, bool exponential, bool decrease, s32 env, s32& step_out,
                              u32& inc_out) {
    s32 step = decrease ? -8 + (rate & 3) : 7 - (rate & 3);
    u32 inc = 0x8000;
    if (rate < 44) {
        step <<= 11 - (rate >> 2);
    } else if (rate >= 48) {
        int shift = (rate >> 2) - 11;
        inc = shift >= 16 ? 0 : 0x8000u >> shift;
        if ((rate & rate_mask) != rate_mask) inc = std::max<u32>(inc, 1);
    }
    if (exponential) {
        if (decrease) {
            step = s32((s64(step) * env) >> 15);
        } else if (env > 0x6000) {
            if (rate < 40) step >>= 2;
            else if (rate >= 44) inc >>= 2;
            else step >>= 1, inc >>= 1;
        }
    }
    step_out = step, inc_out = inc;
}
} // namespace

GT3R_MIX_INLINE bool VoiceMixer::env_tick(Voice& v, int rate, int rate_mask, bool exponential, bool decrease) {
    s32 step;
    u32 inc;
    env_rate(rate, rate_mask, exponential, decrease, v.env, step, inc);
    v.env_counter += inc;
    if (v.env_counter & 0x8000) {
        v.env_counter = 0;
        v.env = std::clamp(v.env + step, 0, kEnvMax);
    }
    return decrease ? v.env > 0 : v.env < kEnvMax;
}

GT3R_MIX_INLINE void VoiceMixer::step_envelope(Voice& v) {
    switch (v.phase) {
    case Phase::Attack:
        if (!env_tick(v, (v.adsr1 >> 8) & 0x7F, 0x7F, (v.adsr1 & 0x8000) != 0, false)) {
            v.phase = Phase::Decay;
            v.env_counter = 0;
        }
        break;
    case Phase::Decay: {
        // The level is compared before stepping, so sustain level 15
        // (0x8000, above the maximum) ends the decay at once at full level.
        s32 sustain = std::min(((v.adsr1 & 0xF) + 1) << 11, kEnvMax);
        if (v.env <= sustain) {
            v.phase = Phase::Sustain;
            v.env_counter = 0;
            break;
        }
        env_tick(v, ((v.adsr1 >> 4) & 0xF) << 2, 0xF << 2, true, true);
        break;
    }
    case Phase::Sustain:
        env_tick(v, (v.adsr2 >> 6) & 0x7F, 0x7F, (v.adsr2 & 0x8000) != 0, (v.adsr2 & 0x4000) != 0);
        break;
    case Phase::Release:
        if (!env_tick(v, (v.adsr2 & 0x1F) << 2, 0x1F << 2, (v.adsr2 & 0x20) != 0, true)) v.phase = Phase::Off;
        break;
    case Phase::Off: break;
    }
}

// Steps the envelope over up to `frames` frames, writing the level after each step to
// env[]; returns the frames stepped: all of them, or up to and including the one whose
// step ended the voice (Release reaching 0). A sustain that cannot move (its rate never
// ticks, or the level sits at the end it moves towards) is done in one go: only the
// counter moves, wrapping to 0 each time it reaches 0x8000, as tick by tick.
size_t VoiceMixer::run_envelope(Voice& v, s32* env, size_t frames) {
    if (v.phase == Phase::Sustain) {
        const bool decrease = (v.adsr2 & 0x4000) != 0;
        s32 step;
        u32 inc;
        env_rate((v.adsr2 >> 6) & 0x7F, 0x7F, (v.adsr2 & 0x8000) != 0, decrease, v.env, step, inc);
        if (inc == 0 || v.env == (decrease ? 0 : kEnvMax)) {
            if (inc) {
                const u64 c0 = v.env_counter, first = (0x8000 - c0 + inc - 1) / inc; // ticks to the first wrap
                if (frames < first) v.env_counter = u32(c0 + u64(frames) * inc);
                else v.env_counter = u32(((frames - first) % ((0x8000 + inc - 1) / inc)) * inc);
            }
            std::fill_n(env, frames, v.env);
            return frames;
        }
    }
    for (size_t n = 0; n < frames; ++n) {
        step_envelope(v);
        env[n] = v.env;
        if (v.phase == Phase::Off) return n + 1;
    }
    return frames;
}

void VoiceMixer::mix(s16* out, size_t frames) {
    std::lock_guard mixing(mix_mutex_);
    size_t done = 0;
    while (done < frames) {
        std::function<void()> hook;
        size_t n = frames - done;
        {
            std::lock_guard lock(hook_mutex_);
            if (hook_) {
                if (until_tick_ == 0) {
                    hook = hook_;
                    until_tick_ = samples_per_tick_;
                }
                n = std::min<size_t>(n, until_tick_);
                until_tick_ -= u32(n);
            }
        }
        if (hook) hook();
        render_block(out + 2 * done, n);
        done += n;
    }
}

// One block: the voices as they are now, rendered without the lock; then the rendered voices
// and, after them, the changes made meanwhile (in their order).
void VoiceMixer::render_block(s16* out, size_t frames) {
    BlockParams p;
    {
        std::lock_guard lock(mutex_);
        // Only the sounding voices are copied, rendered and copied back.
        sounding_count_ = 0;
        for (int i = 0; i < kAllVoices; ++i)
            if (voices_[size_t(i)].phase != Phase::Off) {
                sounding_[size_t(sounding_count_++)] = u16(i);
                block_[size_t(i)] = voices_[size_t(i)];
            }
        p.master = s32(master_ * 4096.0f);
        p.interp = interp_;
        p.bus_gain = bus_gain_;
        p.ramp = volume_ramp_;
        rendering_ = true;
    }
    render(out, frames, p);
    std::lock_guard lock(mutex_);
    for (int k = 0; k < sounding_count_; ++k) {
        const size_t i = sounding_[size_t(k)];
        voices_[i] = std::move(block_[i]);
        block_[i].data.reset();
    }
    rendering_ = false;
    for (const Change& c : changes_) apply(c);
    changes_.clear();
}

namespace {
// kGauss as four taps per position, in the order they weigh the window's newest four
// samples (oldest first): one load per output sample instead of four.
struct GaussTaps {
    std::array<std::array<s16, 4>, 256> t{};
    constexpr GaussTaps() {
        for (int i = 0; i < 256; ++i) t[size_t(i)] = {kGauss[0x0FF - i], kGauss[0x1FF - i], kGauss[0x100 + i], kGauss[i]};
    }
};
constexpr GaussTaps kGaussTaps;

// True when every sinc row's absolute weights sum below 0x10000: a 16-tap sum of s16
// samples then stays inside s32 (|acc| < 0x10000 * 0x8000), so it may be summed in s32.
bool sinc_fits_s32() {
    static const bool fits = [] {
        const SincTable& t = sinc_table();
        for (const auto& band : t)
            for (const auto& row : band) {
                s32 total = 0;
                for (s16 w : row) total += w < 0 ? -s32(w) : s32(w);
                if (total >= 0x10000) return false;
            }
        return true;
    }();
    return fits;
}

// out[n] = the sum of taps[n][k] * near[n][k] >> 15 over the four k (each product scaled on its own).
void gauss_rows(size_t count, const s16 (*__restrict taps)[4], const s16 (*__restrict near)[4], s32* __restrict out) {
    for (size_t n = 0; n < count; ++n)
        out[n] = ((taps[n][0] * near[n][0]) >> 15) + ((taps[n][1] * near[n][1]) >> 15) +
                 ((taps[n][2] * near[n][2]) >> 15) + ((taps[n][3] * near[n][3]) >> 15);
}

// Adds a voice's frames to its bus sums: e = sample * envelope, then each side's
// volume, eased towards its target by at most kVolSlew a frame (n + 1 frames in,
// the volume is l0 + clamp(dl, -(n + 1) * kVolSlew, (n + 1) * kVolSlew), what easing
// frame by frame gives). Kept free of branches so the compiler vectorizes it.
template <bool kRamp, bool kWet>
void add_voice(size_t count, const s32* __restrict smp, const s32* __restrict env, s32 l0, s32 r0, s32 dl, s32 dr,
               s32* const sum[4]) {
    // The planes never overlap (VoiceMixer::render): said so, the loop needs no overlap checks to vectorize.
    s32* __restrict dry_l = sum[0];
    s32* __restrict dry_r = sum[1];
    s32* __restrict wet_l = sum[2];
    s32* __restrict wet_r = sum[3];
    for (size_t n = 0; n < count; ++n) {
        const s32 e = (smp[n] * env[n]) >> 15; // |smp| <= 0x8000 + a little, env <= 0x7FFF: inside s32
        s32 vl = l0, vr = r0;
        if constexpr (kRamp) {
            const s32 lim = s32(n + 1) * kVolSlew;
            vl += std::clamp(dl, -lim, lim);
            vr += std::clamp(dr, -lim, lim);
        }
        const s32 l = (e * vl) >> 14, r = (e * vr) >> 14;
        dry_l[n] += l;
        dry_r[n] += r;
        if constexpr (kWet) {
            wet_l[n] += l;
            wet_r[n] += r;
        }
    }
}
} // namespace

// One voice over up to kChunk frames, in passes that each run straight through:
// the envelope (it does not depend on the samples), the source samples the frames
// consume (decoded in runs), the interpolation of every frame, then the sums.
// Frame by frame this is: advance the position by pitch/0x1000 samples (decoding
// as it goes; a voice whose data ends stops on that frame, silent and before its
// envelope steps), interpolate, step the envelope, ease the volume, add; a voice
// whose envelope ends stops after adding that frame. The voice's state afterwards is
// what frame by frame leaves.
bool VoiceMixer::render_voice(Voice& v, size_t frames, const BlockParams& p, s32* const sum[4]) {
    s32* const env = scratch_.data();
    // (Spaced apart by more than a multiple of 4 KB, so loads from one are not held up by stores to another.)
    s32* const smp = env + kChunk + 40;
    s16* const src = reinterpret_cast<s16*>(smp + kChunk + 40); // window (16) + pulled samples + the end's 0
    s16(*const taps)[4] = reinterpret_cast<s16(*)[4]>(smp + 3 * kChunk + 144); // Gaussian: each frame's four
    s16(*const near)[4] = reinterpret_cast<s16(*)[4]>(smp + 5 * kChunk + 184); // weights and four samples

    const Phase phase0 = v.phase;
    const s32 env0 = v.env;
    const u32 env_counter0 = v.env_counter;
    size_t count = run_envelope(v, env, frames);
    const bool env_end = v.phase == Phase::Off;

    // The source: the 16-sample window as it is, then what the frames consume. Frame n has
    // consumed (c0 + (n + 1) * pitch) >> 12 samples; its window starts there.
    for (int t = 0; t < 16; ++t) src[t] = s16(v.hist[v.hist_pos + 1 + t]);
    const u32 pitch = v.hw_pitch, c0 = v.counter;
    const size_t want = size_t((u64(c0) + u64(count) * pitch) >> 12);
    const size_t got = pull_samples(v, src + 16, want);
    size_t pushed = want;
    const bool ended = got < want;
    if (ended) {
        // The pull that found the end still moved the position and entered a 0, on the
        // first frame that needed sample `got`; that frame and the rest are not rendered,
        // and the envelope stepped only for the frames before it.
        src[16 + got] = 0;
        pushed = got + 1;
        const size_t stop = size_t(((u64(got) + 1) * 0x1000 - c0 + pitch - 1) / pitch) - 1;
        v.phase = phase0, v.env = env0, v.env_counter = env_counter0;
        for (size_t n = 0; n < stop; ++n) step_envelope(v);
        v.counter = u32(u64(c0) + (u64(stop) + 1) * pitch - (u64(got) + 1) * 0x1000);
        count = stop;
    } else {
        v.counter = u32((u64(c0) + u64(count) * pitch) & 0xFFF);
    }
    v.hist_pos = u8((v.hist_pos + pushed) & 15);
    for (int t = 0; t < 16; ++t) {
        const int i = (v.hist_pos + 1 + t) & 15;
        v.hist[i] = v.hist[i + 16] = src[pushed + size_t(t)];
    }

    // Interpolation of each frame, between its window's samples at the fraction left
    // in its position (positions are relative to the window's start).
    u32 x = c0;
    switch (p.interp) {
    case Interpolation::Gaussian:
        // Four taps from the table, each product scaled down on its own as the hardware does.
        // Each frame's weights and samples are gathered first, so the arithmetic runs over
        // plain rows the compiler can vectorize.
        for (size_t n = 0; n < count; ++n) {
            x += pitch;
            std::memcpy(near[n], src + (x >> 12) + 12, sizeof near[n]);
            std::memcpy(taps[n], kGaussTaps.t[(x >> 4) & 0xFF].data(), sizeof taps[n]);
        }
        gauss_rows(count, taps, near, smp);
        break;
    case Interpolation::Cubic:
        // 4-point Catmull-Rom between hist[1] and hist[2].
        for (size_t n = 0; n < count; ++n) {
            x += pitch;
            const s16* w = src + (x >> 12) + 12;
            const s32 p0 = w[0], p1 = w[1], p2 = w[2], p3 = w[3];
            s64 a = -p0 + 3 * p1 - 3 * p2 + p3;
            s64 b = 2 * p0 - 5 * p1 + 4 * p2 - p3;
            s64 c = -p0 + p2;
            s64 t = s32(x & 0xFFF);
            s64 val = (((a * t >> 12) * t >> 12) * t >> 12) + ((b * t >> 12) * t >> 12) + (c * t >> 12) + 2 * p1;
            smp[n] = s32(std::clamp<s64>(val / 2, -32768, 32767));
        }
        break;
    case Interpolation::Sinc: {
        // Between win[7] and win[8], at the position's top 8 fraction bits, in the band of the voice's pitch.
        const auto& rows = sinc_table()[size_t(sinc_band(u16(pitch)))];
        if (sinc_fits_s32()) {
            for (size_t n = 0; n < count; ++n) {
                x += pitch;
                const s16* w = src + (x >> 12);
                const s16* k = rows[(x >> 4) & 0xFF].data();
                s32 acc = 0;
                for (int t = 0; t < kSincTaps; ++t) acc += s32(k[t]) * w[t];
                smp[n] = std::clamp(acc >> 15, -32768, 32767);
            }
        } else {
            for (size_t n = 0; n < count; ++n) {
                x += pitch;
                const s16* w = src + (x >> 12);
                const s16* k = rows[(x >> 4) & 0xFF].data();
                s64 acc = 0;
                for (int t = 0; t < kSincTaps; ++t) acc += s32(k[t]) * w[t];
                smp[n] = s32(std::clamp<s64>(acc >> 15, -32768, 32767));
            }
        }
        break;
    }
    }

    // The sums, the volume eased (or taken at once on the first frame).
    const s32 l0 = p.ramp ? v.vol_l : v.target_l, r0 = p.ramp ? v.vol_r : v.target_r;
    const s32 dl = v.target_l - l0, dr = v.target_r - r0;
    const bool ramp = dl != 0 || dr != 0;
    if (ramp && v.reverb) add_voice<true, true>(count, smp, env, l0, r0, dl, dr, sum);
    else if (ramp) add_voice<true, false>(count, smp, env, l0, r0, dl, dr, sum);
    else if (v.reverb) add_voice<false, true>(count, smp, env, l0, r0, dl, dr, sum);
    else add_voice<false, false>(count, smp, env, l0, r0, dl, dr, sum);
    if (count) {
        const s32 lim = s32(std::min<size_t>(count, 0x10000)) * kVolSlew;
        v.vol_l = l0 + std::clamp(dl, -lim, lim);
        v.vol_r = r0 + std::clamp(dr, -lim, lim);
    }

    if (ended || env_end) {
        v.phase = Phase::Off;
        v.data.reset();
        return false;
    }
    return true;
}

void VoiceMixer::render(s16* out, size_t frames, const BlockParams& p) {
    const s32 master = p.master;
    const bool rev = reverb_.mode() != SpuReverb::Off;
    // Each bus sums its voices on its own and is scaled by its gain before the mix (a
    // gain of 1 leaves the sum unchanged), so the reverb return follows the gains too.
    auto scaled = [&p](s32 bus0, s32 bus1) { return s32((s64(bus0) * p.bus_gain[0] + s64(bus1) * p.bus_gain[1]) >> 16); };
    // A voice at a time over the whole block, into the block's sums: eight planes of
    // `frames` (dry left, dry right, wet left, wet right; bus 0 then bus 1 in each). The
    // same sums as frame by frame (integer additions, in any order).
    constexpr size_t kSums = 8;
    const size_t stride = frames + 40; // planes apart by more than a multiple of 4 KB (see render_voice)
    if (sums_.size() < stride * kSums) sums_.resize(stride * kSums);
    std::fill_n(sums_.begin(), stride * kSums, 0);
    if (scratch_.empty()) scratch_.resize(8 * kChunk + 256); // env, samples, the source, the Gaussian's rows (s16)
    s32* const plane = sums_.data();
    for (int k = 0; k < sounding_count_; ++k) {
        Voice& v = block_[sounding_[size_t(k)]];
        if (v.phase == Phase::Off) continue;
        const size_t bus = v.bus;
        // A chunk consumes at most 4 * kChunk + 4 source samples at any pitch up to 0x4000.
        const size_t most = std::clamp<size_t>((size_t(4 * kChunk + 4) * 0x1000 - 0xFFF) / std::max<u32>(v.hw_pitch, 1), 1, kChunk);
        for (size_t done = 0; done < frames;) {
            const size_t n = std::min(most, frames - done);
            s32* const sum[4] = {plane + bus * stride + done, plane + (2 + bus) * stride + done,
                                 plane + (4 + bus) * stride + done, plane + (6 + bus) * stride + done};
            if (!render_voice(v, n, p, sum)) break;
            done += n;
        }
    }
    const s32* dry_l = plane;
    const s32* dry_r = plane + 2 * stride;
    const s32* wet_l = plane + 4 * stride;
    const s32* wet_r = plane + 6 * stride;
    for (size_t n = 0; n < frames; ++n) {
        s32 acc_l = scaled(dry_l[n], dry_l[stride + n]), acc_r = scaled(dry_r[n], dry_r[stride + n]);
        if (rev) {
            const s32 in_l = scaled(wet_l[n], wet_l[stride + n]), in_r = scaled(wet_r[n], wet_r[stride + n]);
            s32 rl, rr;
            reverb_.process(in_l, in_r, rl, rr);
            acc_l += rl;
            acc_r += rr;
        }
        out[2 * n] = s16(std::clamp((acc_l * master) >> 12, -32768, 32767));
        out[2 * n + 1] = s16(std::clamp((acc_r * master) >> 12, -32768, 32767));
    }
}

} // namespace gt3r
