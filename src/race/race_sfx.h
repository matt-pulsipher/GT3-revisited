#pragma once

// Race sound effects (volume 0..4 x the region's own volume, 14-bit cap): the named effects of sound/se.inf (banks gt3sys,
// gt3se01, gt3se02; the later discs' gt3pod), played through the VoiceMixer as one-shots (collisions,
// shifts). Looping effects whose volume and pitch follow the car (tire loops) use
// LoopEffect (audio/loop_effect.h).

#include "audio/voice_mixer.h"
#include "formats/sound/inst.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace gt3r {
class Vfs;
}

namespace gt3r::race {

class RaceSfx {
public:
    bool load(const Vfs& vfs);
    bool loaded() const { return !effects_.empty(); }

    // One-shot: volume 0..4 (scales the regions' own volume), pitch multiplier, pan -1..1.
    void play(VoiceMixer& mixer, const std::string& name, float volume = 1, float pitch = 1, float pan = 0);

    void stop_all(VoiceMixer& mixer);

    // The se.inf banks (index = bank number; null when missing) and the index,
    // for players that drive effects themselves (course ambience).
    const std::vector<std::shared_ptr<const sound::InstBank>>& banks() const { return banks_; }
    const std::vector<sound::SoundEffect>& index() const { return index_; }

private:
    struct Effect {
        int bank = 0;
        int first = 0, last = 0;
        float gain = 1;
    };
    std::vector<VoiceId> key_on(VoiceMixer& mixer, const Effect& e, float volume, float pitch, float pan);

    std::vector<std::shared_ptr<const sound::InstBank>> banks_;
    std::map<std::string, Effect> effects_;
    std::vector<sound::SoundEffect> index_;
    std::vector<VoiceId> oneshots_;
};

} // namespace gt3r::race
