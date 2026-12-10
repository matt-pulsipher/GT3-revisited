#include "audio/voice_mixer.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace gt3r {

namespace {

constexpr s32 kEnvMax = 0x7FFF;
// Volume changes are slewed so register-style updates at frame rate do not
// produce zipper noise: full scale in ~5 ms (unless set_volume_ramp(false)). (The SPU2
// applies register writes at once; the game limits its own steps for engine notes.)
constexpr s32 kVolSlew = 0x3FFF / 256 + 1;
constexpr u8 kFlagEnd = 1, kFlagRepeat = 2, kFlagLoopStart = 4;

// VoiceId packs the slot index in the low 12 bits (up to 4096 voices, well above
// kSpareVoices + kMaxVoices) and the reuse generation in the upper 20 bits.
constexpr u32 kIndexBits = 12;
constexpr u32 kIndexMask = (1u << kIndexBits) - 1;
constexpr u32 kGenMask = (1u << (32 - kIndexBits)) - 1;
static_assert(VoiceMixer::kSpareVoices + VoiceMixer::kMaxVoices <= int(kIndexMask) + 1);

// 32-tap Kaiser-windowed sinc polyphase filter bank (beta = 7.0, ~75 dB stopband).
// Eight pitch bands scale the low-pass cutoff inversely with pitch ratio so voices
// pitched above 1x (up to the SPU2's 4x ceiling, 0x4000) are band-limited against
// aliasing while <=1x (including 44.1->48 kHz streams) stays flat through the passband.
constexpr int kSincTaps = 32;
constexpr int kSincPhaseBits = 7;
constexpr int kSincPhases = 1 << kSincPhaseBits; // 128 phases
constexpr int kSincSubBits = 12 - kSincPhaseBits; // 5-bit linear phase interpolation
constexpr int kSincSubScale = 1 << kSincSubBits;
constexpr double kSincBeta = 7.0;

struct SincBand {
    u16 max_pitch;
    double cutoff; // normalized to source Nyquist (1.0 = f_s / 2)
};

constexpr SincBand kSincBands[] = {
    {0x1000, 0.95},         // <= 1.00x (44.1->48 kHz streams & pitched-down voices)
    {0x1333, 0.92 / 1.20},  // <= 1.20x
    {0x1733, 0.92 / 1.45},  // <= 1.45x
    {0x1C00, 0.92 / 1.75},  // <= 1.75x
    {0x2266, 0.92 / 2.15},  // <= 2.15x
    {0x2A66, 0.92 / 2.65},  // <= 2.65x
    {0x3466, 0.92 / 3.275}, // <= 3.275x
    {0x4000, 0.92 / 4.00},  // <= 4.00x (hardware pitch ceiling)
};
constexpr int kSincBandCount = int(std::size(kSincBands));

double bessel_i0(double x) {
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 25; ++k) {
        const double r = 0.5 * x / k;
        term *= r * r;
        sum += term;
        if (term < 1e-15 * sum) break;
    }
    return sum;
}

struct SincTable {
    // [band][phase][tap], Q15 signed (each phase sums to 32768 for unity DC gain).
    // Includes phase == kSincPhases (frac == 1.0) so phase interpolation is branchless.
    s16 taps[kSincBandCount][kSincPhases + 1][kSincTaps];

    SincTable() {
        const double half = kSincTaps * 0.5;
        const double inv_i0 = 1.0 / bessel_i0(kSincBeta);
        for (int b = 0; b < kSincBandCount; ++b) {
            const double fc = kSincBands[b].cutoff;
            for (int p = 0; p <= kSincPhases; ++p) {
                const double frac = double(p) / kSincPhases;
                const double center = half - 1.0 + frac;
                double raw[kSincTaps];
                double total = 0.0;
                for (int k = 0; k < kSincTaps; ++k) {
                    const double d = double(k) - center;
                    const double u = d / half;
                    const double w = std::abs(u) < 1.0
                                         ? bessel_i0(kSincBeta * std::sqrt(std::max(0.0, 1.0 - u * u))) * inv_i0
                                         : 0.0;
                    const double x = fc * d;
                    const double s = std::abs(x) < 1e-12 ? 1.0 : std::sin(std::numbers::pi * x) / (std::numbers::pi * x);
                    raw[k] = fc * s * w;
                    total += raw[k];
                }
                const double scale = 32768.0 / total;
                int sum_q = 0;
                int q[kSincTaps];
                for (int k = 0; k < kSincTaps; ++k) {
                    q[k] = int(std::lround(raw[k] * scale));
                    sum_q += q[k];
                }
                // Fold the tiny quantization residual onto the center tap for exact unity DC gain.
                q[kSincTaps / 2 - 1] += 32768 - sum_q;
                for (int k = 0; k < kSincTaps; ++k) taps[b][p][k] = s16(std::clamp(q[k], -32767, 32767));
            }
        }
    }
};

const SincTable& sinc_table() {
    static const SincTable table;
    return table;
}

// The SPU's 4-point Gaussian interpolation table (hardware constant, as
// documented in "psx-spx"; the SPU2 uses the same filter). Indexed by bits
// 4..11 of the pitch counter.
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
    voices_.resize(kAllVoices);
    for (auto& v : voices_) v.gen = 1;
    block_.reserve(kAllVoices);
    active_.reserve(kAllVoices);
    changes_.reserve(64);
}

VoiceMixer::Voice* VoiceMixer::find(VoiceId id) {
    const u32 idx = id.value & kIndexMask;
    if (!id.valid() || idx >= voices_.size()) return nullptr;
    Voice& v = voices_[idx];
    return (v.gen == (id.value >> kIndexBits) && v.phase != Phase::Off) ? &v : nullptr;
}

const VoiceMixer::Voice* VoiceMixer::find(VoiceId id) const { return const_cast<VoiceMixer*>(this)->find(id); }

VoiceId VoiceMixer::key_on(const VoiceParams& p) {
    if (!p.data || p.start + PsAdpcmDecoder::kFrameBytes > p.data->size()) return {};
    std::lock_guard lock(mutex_);
    // A free voice first; grow the pool if under the configured limit.
    // Otherwise steal like the game's allocator: only voices whose priority
    // value is >= the request's, preferring the highest value, then the oldest.
    const int limit = voice_limit_ > 0 ? voice_limit_ : kMaxVoices;
    const int max_end = kSpareVoices + limit;
    const int scan_end = std::min(int(voices_.size()), max_end);
    int pick = -1;
    for (int i = kSpareVoices; i < scan_end && pick < 0; ++i)
        if (voices_[i].phase == Phase::Off) pick = i;
    if (pick < 0 && int(voices_.size()) < max_end) {
        pick = int(voices_.size());
        voices_.emplace_back();
        voices_.back().gen = 1;
    }
    if (pick < 0) {
        int best_prio = -1;
        u64 best_age = ~0ull;
        for (int i = kSpareVoices; i < scan_end; ++i) {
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
    return key_on_at(spare, p);
}

VoiceId VoiceMixer::key_on_at(int pick, const VoiceParams& p) {
    Voice& v = voices_[pick];
    u32 gen = (v.gen + 1) & kGenMask;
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
    const VoiceId id{u32(pick) | (v.gen << kIndexBits)};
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
    case Kind::KeyOn: {
        const u32 idx = c.id.value & kIndexMask;
        if (idx >= voices_.size()) {
            const size_t old = voices_.size();
            voices_.resize(idx + 1);
            for (size_t i = old; i < voices_.size(); ++i) voices_[i].gen = 1;
        }
        voices_[idx] = c.voice;
        return;
    }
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

void VoiceMixer::set_voice_limit(int limit) {
    std::lock_guard lock(mutex_);
    voice_limit_ = limit <= 0 ? 0 : std::clamp(limit, 1, kMaxVoices);
}

int VoiceMixer::voice_limit() const {
    std::lock_guard lock(mutex_);
    return voice_limit_;
}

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

// Pulls the next decoded sample, following the frame flags the way the SPU
// does: a loop-start frame latches the loop address; after an end frame the
// voice jumps to the loop address if the repeat flag is set, else it stops.
s32 VoiceMixer::next_sample(Voice& v) {
    if (v.block_pos >= 28) {
        if (v.frame_flags & kFlagEnd) {
            if (v.frame_flags & kFlagRepeat) {
                v.addr = v.loop_addr;
            } else {
                v.ended = true;
                return 0;
            }
        }
        if (v.addr + PsAdpcmDecoder::kFrameBytes > v.data->size()) {
            v.ended = true;
            return 0;
        }
        const u8* f = v.data->data() + v.addr;
        if (f[1] & kFlagLoopStart) v.loop_addr = v.addr;
        v.frame_flags = v.dec.decode_frame(f, v.block);
        v.addr += PsAdpcmDecoder::kFrameBytes;
        v.block_pos = 0;
    }
    return v.block[v.block_pos++];
}

// One envelope step in the hardware's counter model. A rate (0..127) picks a
// step and a counter increment: rates below 44 move every sample by a step
// scaled up by 2^(11 - rate/4); higher rates move by the base step every
// 2^(rate/4 - 11) samples. A rate with every bit of its field set never
// moves. Exponential decrease scales the step by the level; exponential
// increase slows down above 0x6000. Returns false once the level has hit
// the end of its range in the direction of travel.
bool VoiceMixer::env_tick(Voice& v, int rate, int rate_mask, bool exponential, bool decrease) {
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
            step = s32((s64(step) * v.env) >> 15);
        } else if (v.env > 0x6000) {
            if (rate < 40) step >>= 2;
            else if (rate >= 44) inc >>= 2;
            else step >>= 1, inc >>= 1;
        }
    }
    v.env_counter += inc;
    if (v.env_counter & 0x8000) {
        v.env_counter = 0;
        v.env = std::clamp(v.env + step, 0, kEnvMax);
    }
    return decrease ? v.env > 0 : v.env < kEnvMax;
}

void VoiceMixer::step_envelope(Voice& v) {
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
        block_ = voices_;
        p.master = s32(master_ * 4096.0f);
        p.interp = interp_;
        p.bus_gain = bus_gain_;
        p.ramp = volume_ramp_;
        rendering_ = true;
    }
    active_.clear();
    for (u16 i = 0; i < block_.size(); ++i)
        if (block_[i].phase != Phase::Off) active_.push_back(i);
    render(out, frames, p);
    std::lock_guard lock(mutex_);
    voices_.swap(block_);
    rendering_ = false;
    for (const Change& c : changes_) apply(c);
    changes_.clear();
}

s32 VoiceMixer::interpolate_sinc(const Voice& v) {
    int band = 0;
    if (v.hw_pitch > 0x1000) {
        while (band + 1 < kSincBandCount && v.hw_pitch > kSincBands[band].max_pitch) ++band;
    }
    const u32 phase = (v.counter >> kSincSubBits) & (kSincPhases - 1);
    const s64 sub = s64(v.counter & (kSincSubScale - 1));
    const auto& table = sinc_table().taps[band];
    const s16* t0 = table[phase];
    const s16* t1 = table[phase + 1];
    s64 a0 = 0, a1 = 0;
    const int pos = v.hist_pos;
    const int tail = kHistSize - pos;
    for (int k = 0; k < tail; ++k) {
        const s32 s = v.hist[pos + k];
        a0 += s64(t0[k]) * s;
        a1 += s64(t1[k]) * s;
    }
    for (int k = 0; k < pos; ++k) {
        const s32 s = v.hist[k];
        a0 += s64(t0[tail + k]) * s;
        a1 += s64(t1[tail + k]) * s;
    }
    constexpr int kShift = 15 + kSincSubBits;
    const s64 val = (a0 * (kSincSubScale - sub) + a1 * sub + (s64(1) << (kShift - 1))) >> kShift;
    return s32(std::clamp<s64>(val, -32768, 32767));
}

void VoiceMixer::render(s16* out, size_t frames, const BlockParams& p) {
    const s32 master = p.master;
    const Interpolation interp = p.interp;
    const bool rev = reverb_.mode() != SpuReverb::Off;
    // Each bus sums its voices on its own and is scaled by its gain before the mix (a
    // gain of 1 leaves the sum unchanged), so the reverb return follows the gains too.
    auto scaled = [&p](const s32 (&sum)[2]) {
        return s32((s64(sum[0]) * p.bus_gain[0] + s64(sum[1]) * p.bus_gain[1]) >> 16);
    };
    for (size_t n = 0; n < frames; ++n) {
        s32 bus_l[2] = {}, bus_r[2] = {}, bus_wet_l[2] = {}, bus_wet_r[2] = {};
        for (u16 idx : active_) {
            Voice& v = block_[idx];
            if (v.phase == Phase::Off) continue;
            // Advance the source position by pitch/0x1000 samples.
            v.counter += v.hw_pitch;
            while (v.counter >= 0x1000 && !v.ended) {
                v.counter -= 0x1000;
                v.hist[v.hist_pos] = next_sample(v);
                v.hist_pos = u8((v.hist_pos + 1) & kHistMask);
            }
            if (v.ended) {
                v.phase = Phase::Off;
                v.data.reset();
                continue;
            }
            s32 sample;
            if (interp == Interpolation::Sinc) {
                sample = interpolate_sinc(v);
            } else {
                const s32 p0 = v.hist[(v.hist_pos - 4) & kHistMask];
                const s32 p1 = v.hist[(v.hist_pos - 3) & kHistMask];
                const s32 p2 = v.hist[(v.hist_pos - 2) & kHistMask];
                const s32 p3 = v.hist[(v.hist_pos - 1) & kHistMask];
                if (interp == Interpolation::Gaussian) {
                    // Four taps from the table, each product scaled down on its
                    // own as the hardware does.
                    const u32 i = (v.counter >> 4) & 0xFF;
                    sample = ((kGauss[0x0FF - i] * p0) >> 15) + ((kGauss[0x1FF - i] * p1) >> 15) +
                             ((kGauss[0x100 + i] * p2) >> 15) + ((kGauss[i] * p3) >> 15);
                } else {
                    // 4-point Catmull-Rom between hist[1] and hist[2].
                    s64 a = -p0 + 3 * p1 - 3 * p2 + p3;
                    s64 b = 2 * p0 - 5 * p1 + 4 * p2 - p3;
                    s64 c = -p0 + p2;
                    s64 t = s32(v.counter);
                    s64 val = (((a * t >> 12) * t >> 12) * t >> 12) + ((b * t >> 12) * t >> 12) + (c * t >> 12) +
                              2 * p1;
                    sample = s32(std::clamp<s64>(val / 2, -32768, 32767));
                }
            }

            step_envelope(v);
            s32 e = s32((s64(sample) * v.env) >> 15);

            // Slew volume towards the target (or take it at once).
            if (p.ramp) {
                v.vol_l += std::clamp(v.target_l - v.vol_l, -kVolSlew, kVolSlew);
                v.vol_r += std::clamp(v.target_r - v.vol_r, -kVolSlew, kVolSlew);
            } else {
                v.vol_l = v.target_l, v.vol_r = v.target_r;
            }
            s32 l = (e * v.vol_l) >> 14, r = (e * v.vol_r) >> 14;
            bus_l[v.bus] += l;
            bus_r[v.bus] += r;
            if (v.reverb) bus_wet_l[v.bus] += l, bus_wet_r[v.bus] += r;
            if (v.phase == Phase::Off) v.data.reset();
        }
        s32 acc_l = scaled(bus_l), acc_r = scaled(bus_r);
        if (rev) {
            const s32 wet_l = scaled(bus_wet_l), wet_r = scaled(bus_wet_r);
            s32 rl, rr;
            reverb_.process(wet_l, wet_r, rl, rr);
            acc_l += rl;
            acc_r += rr;
        }
        out[2 * n] = s16(std::clamp((acc_l * master) >> 12, -32768, 32767));
        out[2 * n + 1] = s16(std::clamp((acc_r * master) >> 12, -32768, 32767));
    }
}

} // namespace gt3r
