#pragma once

#include "video/mpeg2_decoder.h"

#include <map>

namespace gt3r::video {

// Most GT3 movies are "field-split": each 640x448 MPEG frame holds the two
// fields of an interlaced 60 Hz picture as two 640x224 halves (top half =
// first field, bottom half = second field, 1/60 s later). The PS2 displays
// them as interlaced fields; on a progressive display we show a full picture
// rebuilt for each field (deinterlace_fields; a frame that cannot be rebuilt:
// the half line-doubled, "bob"), giving 60 pictures per second. Other movies (the
// ending credits) are ordinary progressive frames. There is no flag in the
// stream, so the layout is detected from the picture content. Survey of all
// 51 files (gt3tool video-survey): 48 field-split (>= 94% of frames have a
// seam ratio > 3; the rest are busy or flat frames), 3 progressive
// (ending_long_full, ending_short_full, menu_bg2; <= 1.6% above 3). Concept
// discs: the openings (opening.pss, opening_GTCJP.pss) and car_gtc /
// status_gtc are progressive (<= 2.3% above 3); the rest are field-split but
// Tokyo-Geneva's ending_GTC, woven in part (docs/dev/MOVIES.md, the layout survey;
// MoviePlayer takes such frames apart).

// Discontinuity at the half-height seam: the mean difference of the rows
// across it divided by the mean difference of the neighbouring row pairs.
// Field-split frames join the bottom of one picture to the top of the next
// (large ratio); progressive frames are continuous there (~1). A one-line
// horizontal stripe lying on the seam row (the grid that opens the Concept
// openings) is skipped over: the smallest of the jumps row h/2-1 -> h/2,
// h/2-1 -> h/2+1 and h/2-2 -> h/2 is used. Returns 0 for flat rows.
double seam_ratio(const Frame& f);

// How much the lines of rows [y0, y1) alternate: the mean difference of neighbouring rows
// divided by that of rows two apart. A frame woven from two fields of a moving picture has its
// neighbouring rows from different moments, so they differ more than the rows of one field
// (ratio above 1, combing); in a progressive picture, or a still one, neighbouring rows are the
// closer (below 1). Columns [x0, x1) (all by default). Returns 0 for flat rows.
// `step`: where given, the mean difference of adjacent rows itself, in levels.
double weave_ratio(const Frame& f, int y0, int y1, int x0 = 0, int x1 = -1, double* step = nullptr);

// How alike the frame's halves are: the mean difference of row k and row k + h/2 (h the height),
// divided by that of row k and row k + h/4. A field-split frame's halves are one picture's two
// fields, so rows h/2 apart show the same place, while rows h/4 apart show different parts of the
// picture (far below 1), even where black bars around the middle hide the seam (seam_ratio); in a
// progressive picture both pairs are different parts of it (about 1). Returns 0 for flat rows.
double halves_ratio(const Frame& f);

// Decides once per movie: majority of the first kVotes non-flat frames, by
// seam_ratio() > kSeamThreshold. Until then, the majority so far.
class FieldLayoutDetector {
public:
    static constexpr int kVotes = 16;
    static constexpr double kSeamThreshold = 3.0;

    void add(const Frame& f);
    bool field_split() const { return split_ * 2 > total_; }
    bool decided() const { return total_ >= kVotes; }

private:
    int split_ = 0, total_ = 0;
};

// Motion-adaptive deinterlacing of a field-split frame. Showing each field
// line-doubled ("bob") makes fine horizontal detail (text, thin edges) flicker
// between the two fields 60 times a second, which a CRT hid but a sharp
// progressive display shows as shaking. This rebuilds each field as a full
// picture: where the picture is still, the missing lines come from the
// neighbouring fields (as sharp as a woven frame); where it moves, from the
// field's own lines (as bob), so motion keeps its 60 pictures per second.
// The rule is the usual one of the "yadif" filter, without its edge search.
//
// `cur` is field-split (height a multiple of 4); `prev` and `next` are the
// frames around it (pass `cur` itself at the ends of a movie). `out` gets
// the two pictures stacked: rows [0, H) the first field's, [H, 2H) the
// second's, each the full frame size (chroma likewise).
//
// `keep_still_weave`, for woven movies (unweave_fields): a woven frame may hold a progressive
// picture, both fields of one moment, which an interlaced TV shows whole. A missing line keeps
// the frame's own other field where that does not comb with the field's lines above and below
// it, so such pictures stay whole and sharp (30 a second) while combing parts, fields of a moving
// picture, are rebuilt as above (60 a second).
void deinterlace_fields(const Frame& prev, const Frame& cur, const Frame& next, Frame& out,
                        bool keep_still_weave = false);
bool can_deinterlace(const Frame& f);


// How a movie's frames hold its picture.
enum class FieldLayout {
    Auto,        // found from the pictures (FieldLayoutDetector): field-split or progressive, a
                 // progressive movie's combed frames taken apart as woven ones (MoviePlayer)
    Stacked,     // field-split: the first field in the top half, the second in the bottom half
    Woven,       // the two fields interleaved: the first on the even lines, the second on the odd
    Progressive, // whole pictures, shown as they are
};

// What a movie's pictures show of its layout (gt3tool video-survey): every frame's seam and
// weave measures, and the step between the timestamps of consecutive pictures.
class LayoutSurvey {
public:
    // A frame with a part (one of its 4 x 4 tiles) whose rows alternate more than this
    // (weave_ratio) is combed: two fields of a moving picture woven together.
    static constexpr double kWeaveThreshold = 1.1;
    // Halves this much more alike than rows a quarter of the frame apart (halves_ratio) are twins:
    // a field-split frame's two fields.
    static constexpr double kTwinThreshold = 0.5;

    void add(const Frame& f);
    u32 frames() const { return frames_; }
    u32 measured() const { return frames_ - flat_; } // non-flat frames
    u32 seam_votes() const { return seam_; }         // seam_ratio above FieldLayoutDetector::kSeamThreshold
    u32 combed() const { return combed_; }            // weave_ratio above kWeaveThreshold in one of 4 x 4 tiles
    u32 twin_halves() const { return twins_; }       // halves_ratio below kTwinThreshold
    u32 stacked() const { return stacked_; }          // either of the two
    s64 first_combed() const { return first_combed_; } // the first combed frame's index, -1: none
    s64 pts_step() const;                             // the most common step (90 kHz), 0 without timestamps
    // Field-split when most frames have a seam or twin halves; else woven when at least a tenth are combed (a
    // woven movie's still scenes are not); else progressive.
    FieldLayout layout() const;

private:
    u32 frames_ = 0, flat_ = 0, seam_ = 0, combed_ = 0, twins_ = 0, stacked_ = 0;
    s64 first_combed_ = -1;
    s64 last_pts_ = -1;
    std::map<s64, u32> steps_;
};

// How combed the frame's most combed part is: the largest weave_ratio of its 4 x 4 tiles (a
// moving overlay or window in a still picture combs only there).
double frame_weave(const Frame& f);
// The frame holds two pictures woven together, in part at least: one of its 4 x 4 tiles has rows
// that alternate (weave_ratio above LayoutSurvey::kWeaveThreshold) by kCombStep levels or more from
// one row to the next on average. Fainter alternation, in a fade, a nearly flat sky or fine
// lettering, is the size of the picture's own detail: in GT3's and Concept's progressive movies
// such tiles step 0.5 to 1.8 levels, the woven overlay of Tokyo-Geneva's ending mostly 2 to 27
// (docs/dev/MOVIES.md).
constexpr double kCombStep = 2.0;
bool frame_combed(const Frame& f);

// A woven frame (first field on the even lines, second on the odd ones) as a field-split one,
// for deinterlace_fields(). Luma and chroma lines alike: a 4:2:0 frame's chroma line k goes with
// its luma lines 2k and 2k + 1, so a field's chroma comes from every other chroma line too.
// A frame can_deinterlace() refuses is copied as it is.
void unweave_fields(const Frame& in, Frame& out);

} // namespace gt3r::video
