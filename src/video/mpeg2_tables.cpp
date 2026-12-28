#include "video/mpeg2_tables.h"

#include <cstring>
#include <initializer_list>
#include <stdexcept>
#include <string>

namespace gt3r::video {

namespace {

struct Code {
    const char* bits; // '0'/'1', spaces ignored; a trailing 's' is a sign bit (value negated when 1)
    int value;
};

// Parses a code string into (bits, length, has_sign).
struct ParsedCode {
    u32 code = 0;
    int len = 0;
    bool sign = false;
};

ParsedCode parse_code(const char* s) {
    ParsedCode p;
    for (; *s; ++s) {
        if (*s == ' ') continue;
        if (*s == 's') {
            p.sign = true;
            continue;
        }
        p.code = (p.code << 1) | u32(*s == '1');
        ++p.len;
    }
    return p;
}

void fill(std::vector<VlcEntry>& lut, int bits, u32 code, int len, int value) {
    if (len > bits) throw std::logic_error("VLC code longer than table");
    u32 first = code << (bits - len), count = 1u << (bits - len);
    for (u32 i = 0; i < count; ++i) {
        VlcEntry& e = lut[first + i];
        if (e.len) throw std::logic_error("overlapping VLC codes");
        e.value = s16(value);
        e.len = u8(len);
    }
}

VlcTable build(int bits, std::initializer_list<Code> codes) {
    VlcTable t;
    t.bits = bits;
    t.lut.resize(size_t(1) << bits);
    for (const Code& c : codes) {
        ParsedCode p = parse_code(c.bits);
        if (p.sign) {
            fill(t.lut, bits, p.code << 1, p.len + 1, c.value);
            fill(t.lut, bits, (p.code << 1) | 1, p.len + 1, -c.value);
        } else {
            fill(t.lut, bits, p.code, p.len, c.value);
        }
    }
    return t;
}

struct DctCode {
    const char* bits; // without the sign bit
    u8 run, level;
};

void dct_fill(DctTable& t, const DctCode& c) {
    ParsedCode p = parse_code(c.bits);
    DctEntry e{c.run, c.level, u8(p.len)};
    u32 v16 = p.code << (16 - p.len); // code left-aligned in 16 bits
    if (v16 >= 1024) {
        // Short table: indexed by the top 10 bits.
        if (p.len > 10) throw std::logic_error("DCT code too long for the short table");
        u32 first = p.code << (10 - p.len), count = 1u << (10 - p.len);
        for (u32 i = 0; i < count; ++i) {
            if (t.short_codes[first + i].len) throw std::logic_error("overlapping DCT codes");
            t.short_codes[first + i] = e;
        }
    } else {
        // Six leading zeros: long table, indexed by the whole 16-bit peek.
        u32 count = 1u << (16 - p.len);
        for (u32 i = 0; i < count; ++i) {
            if (t.long_codes[v16 + i].len) throw std::logic_error("overlapping DCT codes");
            t.long_codes[v16 + i] = e;
        }
    }
}

// Codes of 12 or more bits shared by B.14 and B.15 (table zero's own long codes, for run 0
// levels 8-15, run 1 level 5 and run 2 level 4, are in its list).
constexpr DctCode kDctCommonLong[] = {
    {"0000 0001 1100", 3, 3},    {"0000 0001 0010", 4, 3},    {"0000 0001 1110", 6, 2},
    {"0000 0001 0101", 7, 2},    {"0000 0001 0001", 8, 2},    {"0000 0001 1111", 17, 1},
    {"0000 0001 1010", 18, 1},   {"0000 0001 1001", 19, 1},   {"0000 0001 0111", 20, 1},
    {"0000 0001 0110", 21, 1},   {"0000 0000 1011 0", 1, 6},  {"0000 0000 1010 1", 1, 7},
    {"0000 0000 1010 0", 2, 5},  {"0000 0000 1001 1", 3, 4},  {"0000 0000 1001 0", 5, 3},
    {"0000 0000 1000 1", 9, 2},  {"0000 0000 1000 0", 10, 2}, {"0000 0000 1111 1", 22, 1},
    {"0000 0000 1111 0", 23, 1}, {"0000 0000 1110 1", 24, 1}, {"0000 0000 1110 0", 25, 1},
    {"0000 0000 1101 1", 26, 1}, {"0000 0000 0111 11", 0, 16}, {"0000 0000 0111 10", 0, 17},
    {"0000 0000 0111 01", 0, 18}, {"0000 0000 0111 00", 0, 19}, {"0000 0000 0110 11", 0, 20},
    {"0000 0000 0110 10", 0, 21}, {"0000 0000 0110 01", 0, 22}, {"0000 0000 0110 00", 0, 23},
    {"0000 0000 0101 11", 0, 24}, {"0000 0000 0101 10", 0, 25}, {"0000 0000 0101 01", 0, 26},
    {"0000 0000 0101 00", 0, 27}, {"0000 0000 0100 11", 0, 28}, {"0000 0000 0100 10", 0, 29},
    {"0000 0000 0100 01", 0, 30}, {"0000 0000 0100 00", 0, 31}, {"0000 0000 0011 000", 0, 32},
    {"0000 0000 0010 111", 0, 33}, {"0000 0000 0010 110", 0, 34}, {"0000 0000 0010 101", 0, 35},
    {"0000 0000 0010 100", 0, 36}, {"0000 0000 0010 011", 0, 37}, {"0000 0000 0010 010", 0, 38},
    {"0000 0000 0010 001", 0, 39}, {"0000 0000 0010 000", 0, 40}, {"0000 0000 0011 111", 1, 8},
    {"0000 0000 0011 110", 1, 9}, {"0000 0000 0011 101", 1, 10}, {"0000 0000 0011 100", 1, 11},
    {"0000 0000 0011 011", 1, 12}, {"0000 0000 0011 010", 1, 13}, {"0000 0000 0011 001", 1, 14},
    {"0000 0000 0001 0011", 1, 15}, {"0000 0000 0001 0010", 1, 16}, {"0000 0000 0001 0001", 1, 17},
    {"0000 0000 0001 0000", 1, 18}, {"0000 0000 0001 0100", 6, 3}, {"0000 0000 0001 1010", 11, 2},
    {"0000 0000 0001 1001", 12, 2}, {"0000 0000 0001 1000", 13, 2}, {"0000 0000 0001 0111", 14, 2},
    {"0000 0000 0001 0110", 15, 2}, {"0000 0000 0001 0101", 16, 2}, {"0000 0000 0001 1111", 27, 1},
    {"0000 0000 0001 1110", 28, 1}, {"0000 0000 0001 1101", 29, 1}, {"0000 0000 0001 1100", 30, 1},
    {"0000 0000 0001 1011", 31, 1},
};

DctTable build_dct_zero() {
    static constexpr DctCode kCodes[] = {
        {"10", kDctEob, 0},          {"11", 0, 1},               {"011", 1, 1},
        {"0100", 0, 2},              {"0101", 2, 1},             {"0010 1", 0, 3},
        {"0011 1", 3, 1},            {"0011 0", 4, 1},           {"0001 10", 1, 2},
        {"0001 11", 5, 1},           {"0001 01", 6, 1},          {"0001 00", 7, 1},
        {"0000 110", 0, 4},          {"0000 100", 2, 2},         {"0000 111", 8, 1},
        {"0000 101", 9, 1},          {"0000 01", kDctEscape, 0}, {"0010 0110", 0, 5},
        {"0010 0001", 0, 6},         {"0010 0101", 1, 3},        {"0010 0100", 3, 2},
        {"0010 0111", 10, 1},        {"0010 0011", 11, 1},       {"0010 0010", 12, 1},
        {"0010 0000", 13, 1},        {"0000 0010 10", 0, 7},     {"0000 0011 00", 1, 4},
        {"0000 0010 11", 2, 3},      {"0000 0011 11", 4, 2},     {"0000 0010 01", 5, 2},
        {"0000 0011 10", 14, 1},     {"0000 0011 01", 15, 1},    {"0000 0010 00", 16, 1},
        {"0000 0001 1101", 0, 8},    {"0000 0001 1000", 0, 9},   {"0000 0001 0011", 0, 10},
        {"0000 0001 0000", 0, 11},   {"0000 0001 1011", 1, 5},   {"0000 0001 0100", 2, 4},
        {"0000 0000 1101 0", 0, 12}, {"0000 0000 1100 1", 0, 13}, {"0000 0000 1100 0", 0, 14},
        {"0000 0000 1011 1", 0, 15},
    };
    DctTable t;
    for (const DctCode& c : kCodes) dct_fill(t, c);
    for (const DctCode& c : kDctCommonLong) dct_fill(t, c);
    return t;
}

DctTable build_dct_one() {
    static constexpr DctCode kCodes[] = {
        {"0110", kDctEob, 0},        {"10", 0, 1},               {"010", 1, 1},
        {"110", 0, 2},               {"0010 1", 2, 1},           {"0111", 0, 3},
        {"0011 1", 3, 1},            {"0001 10", 4, 1},          {"0011 0", 1, 2},
        {"0001 11", 5, 1},           {"0000 110", 6, 1},         {"0000 100", 7, 1},
        {"1110 0", 0, 4},            {"0000 111", 2, 2},         {"0000 101", 8, 1},
        {"1111 000", 9, 1},          {"0000 01", kDctEscape, 0}, {"1110 1", 0, 5},
        {"0001 01", 0, 6},           {"1111 001", 1, 3},         {"0010 0110", 3, 2},
        {"1111 010", 10, 1},         {"0010 0001", 11, 1},       {"0010 0101", 12, 1},
        {"0010 0100", 13, 1},        {"0001 00", 0, 7},          {"0010 0111", 1, 4},
        {"1111 1100", 2, 3},         {"1111 1101", 4, 2},        {"0000 0010 0", 5, 2},
        {"0000 0010 1", 14, 1},      {"0000 0011 1", 15, 1},     {"0000 0011 01", 16, 1},
        {"1111 011", 0, 8},          {"1111 100", 0, 9},         {"0010 0011", 0, 10},
        {"0010 0010", 0, 11},        {"0010 0000", 1, 5},        {"0000 0011 00", 2, 4},
        {"1111 1010", 0, 12},        {"1111 1011", 0, 13},       {"1111 1110", 0, 14},
        {"1111 1111", 0, 15},
    };
    DctTable t;
    for (const DctCode& c : kCodes) dct_fill(t, c);
    for (const DctCode& c : kDctCommonLong) dct_fill(t, c);
    return t;
}

} // namespace

const VlcTable& vlc_mb_address_increment() {
    static const VlcTable t = build(11, {
        {"1", 1},             {"011", 2},           {"010", 3},           {"0011", 4},
        {"0010", 5},          {"0001 1", 6},        {"0001 0", 7},        {"0000 111", 8},
        {"0000 110", 9},      {"0000 1011", 10},    {"0000 1010", 11},    {"0000 1001", 12},
        {"0000 1000", 13},    {"0000 0111", 14},    {"0000 0110", 15},    {"0000 0101 11", 16},
        {"0000 0101 10", 17}, {"0000 0101 01", 18}, {"0000 0101 00", 19}, {"0000 0100 11", 20},
        {"0000 0100 10", 21}, {"0000 0100 011", 22}, {"0000 0100 010", 23}, {"0000 0100 001", 24},
        {"0000 0100 000", 25}, {"0000 0011 111", 26}, {"0000 0011 110", 27}, {"0000 0011 101", 28},
        {"0000 0011 100", 29}, {"0000 0011 011", 30}, {"0000 0011 010", 31}, {"0000 0011 001", 32},
        {"0000 0011 000", 33}, {"0000 0001 000", kMbaEscape}, {"0000 0001 111", kMbaStuffing},
    });
    return t;
}

const VlcTable& vlc_mb_type_i() {
    static const VlcTable t = build(2, {
        {"1", kMbIntra},
        {"01", kMbIntra | kMbQuant},
    });
    return t;
}

const VlcTable& vlc_mb_type_p() {
    static const VlcTable t = build(6, {
        {"1", kMbMotionForward | kMbPattern},
        {"01", kMbPattern},
        {"001", kMbMotionForward},
        {"0001 1", kMbIntra},
        {"0001 0", kMbQuant | kMbMotionForward | kMbPattern},
        {"0000 1", kMbQuant | kMbPattern},
        {"0000 01", kMbQuant | kMbIntra},
    });
    return t;
}

const VlcTable& vlc_mb_type_b() {
    static const VlcTable t = build(6, {
        {"10", kMbMotionForward | kMbMotionBackward},
        {"11", kMbMotionForward | kMbMotionBackward | kMbPattern},
        {"010", kMbMotionBackward},
        {"011", kMbMotionBackward | kMbPattern},
        {"0010", kMbMotionForward},
        {"0011", kMbMotionForward | kMbPattern},
        {"0001 1", kMbIntra},
        {"0001 0", kMbQuant | kMbMotionForward | kMbMotionBackward | kMbPattern},
        {"0000 11", kMbQuant | kMbMotionForward | kMbPattern},
        {"0000 10", kMbQuant | kMbMotionBackward | kMbPattern},
        {"0000 01", kMbQuant | kMbIntra},
    });
    return t;
}

const VlcTable& vlc_coded_block_pattern() {
    static const VlcTable t = build(9, {
        {"111", 60},        {"1101", 4},        {"1100", 8},        {"1011", 16},       {"1010", 32},
        {"1001 1", 12},     {"1001 0", 48},     {"1000 1", 20},     {"1000 0", 40},     {"0111 1", 28},
        {"0111 0", 44},     {"0110 1", 52},     {"0110 0", 56},     {"0101 1", 1},      {"0101 0", 61},
        {"0100 1", 2},      {"0100 0", 62},     {"0011 11", 24},    {"0011 10", 36},    {"0011 01", 3},
        {"0011 00", 63},    {"0010 111", 5},    {"0010 110", 9},    {"0010 101", 17},   {"0010 100", 33},
        {"0010 011", 6},    {"0010 010", 10},   {"0010 001", 18},   {"0010 000", 34},   {"0001 1111", 7},
        {"0001 1110", 11},  {"0001 1101", 19},  {"0001 1100", 35},  {"0001 1011", 13},  {"0001 1010", 49},
        {"0001 1001", 21},  {"0001 1000", 41},  {"0001 0111", 14},  {"0001 0110", 50},  {"0001 0101", 22},
        {"0001 0100", 42},  {"0001 0011", 15},  {"0001 0010", 51},  {"0001 0001", 23},  {"0001 0000", 43},
        {"0000 1111", 25},  {"0000 1110", 37},  {"0000 1101", 26},  {"0000 1100", 38},  {"0000 1011", 29},
        {"0000 1010", 45},  {"0000 1001", 53},  {"0000 1000", 57},  {"0000 0111", 30},  {"0000 0110", 46},
        {"0000 0101", 54},  {"0000 0100", 58},  {"0000 0011 1", 31}, {"0000 0011 0", 47}, {"0000 0010 1", 55},
        {"0000 0010 0", 59}, {"0000 0001 1", 27}, {"0000 0001 0", 39}, {"0000 0000 1", 0},
    });
    return t;
}

const VlcTable& vlc_motion_code() {
    static const VlcTable t = build(11, {
        {"1", 0},              {"01s", 1},             {"001s", 2},            {"0001s", 3},
        {"0000 11s", 4},       {"0000 101s", 5},       {"0000 100s", 6},       {"0000 011s", 7},
        {"0000 0101 1s", 8},   {"0000 0101 0s", 9},    {"0000 0100 1s", 10},   {"0000 0100 01s", 11},
        {"0000 0100 00s", 12}, {"0000 0011 11s", 13},  {"0000 0011 10s", 14},  {"0000 0011 01s", 15},
        {"0000 0011 00s", 16},
    });
    return t;
}

const VlcTable& vlc_dc_size_luma() {
    static const VlcTable t = build(9, {
        {"100", 0},     {"00", 1},       {"01", 2},        {"101", 3},        {"110", 4},          {"1110", 5},
        {"1111 0", 6},  {"1111 10", 7},  {"1111 110", 8},  {"1111 1110", 9},  {"1111 1111 0", 10}, {"1111 1111 1", 11},
    });
    return t;
}

const VlcTable& vlc_dc_size_chroma() {
    static const VlcTable t = build(10, {
        {"00", 0},      {"01", 1},        {"10", 2},         {"110", 3},          {"1110", 4},           {"1111 0", 5},
        {"1111 10", 6}, {"1111 110", 7},  {"1111 1110", 8},  {"1111 1111 0", 9},  {"1111 1111 10", 10}, {"1111 1111 11", 11},
    });
    return t;
}

const DctTable& dct_table_zero() {
    static const DctTable t = build_dct_zero();
    return t;
}

const DctTable& dct_table_one() {
    static const DctTable t = build_dct_one();
    return t;
}

const u8 kZigzagScan[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

const u8 kAlternateScan[64] = {
    0,  8,  16, 24, 1,  9,  2,  10, 17, 25, 32, 40, 48, 56, 57, 49, 41, 33, 26, 18, 3,  11,
    4,  12, 19, 27, 34, 42, 50, 58, 35, 43, 51, 59, 20, 28, 5,  13, 6,  14, 21, 29, 36, 44,
    52, 60, 37, 45, 53, 61, 22, 30, 7,  15, 23, 31, 38, 46, 54, 62, 39, 47, 55, 63,
};

const u8 kDefaultIntraMatrix[64] = {
    8,  16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37, 19, 22, 26, 27, 29, 34,
    34, 38, 22, 22, 26, 27, 29, 34, 37, 40, 22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32,
    35, 40, 48, 58, 26, 27, 29, 34, 38, 46, 56, 69, 27, 29, 35, 38, 46, 56, 69, 83,
};

const u8 kNonLinearQuantScale[32] = {
    0,  1,  2,  3,  4,  5,  6,  7,  8,  10, 12, 14, 16, 18, 20, 22,
    24, 28, 32, 36, 40, 44, 48, 52, 56, 64, 72, 80, 88, 96, 104, 112,
};

} // namespace gt3r::video
