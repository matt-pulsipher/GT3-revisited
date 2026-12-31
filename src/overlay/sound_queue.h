#pragma once

// The sounds Lua overlays ask for (sound.play), one after another on a voice of the game's mixer. A phrase can be
// put together from several files: it is taken or refused whole and nothing comes between its files. Mods take
// turns, and each can only stop its own. One thread reads and decodes the next files before their turn.

#include "audio/voice_mixer.h"
#include "base/bytes.h"

#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace gt3r::overlay {

// A sound a script asked for: one of its mod's [sounds].
struct SoundRequest {
    std::string file; // host path
    float volume = 1;
};
inline constexpr size_t kMaxSoundsWaiting = 16; // files of one mod waiting for their turn
inline constexpr size_t kSoundsDecodedAhead = 2; // files held decoded, whatever waits
inline constexpr int kMaxSoundSeconds = 30;

struct DecodedSound {
    std::shared_ptr<const Bytes> adpcm; // null: could not be read
    u16 pitch = 0x1000;
};
// A MP3, Ogg Vorbis, WAV or FLAC file as one voice's data: mixed to mono, at most kMaxSoundSeconds.
DecodedSound decode_sound(const std::string& path);

class SoundQueue {
public:
    using Decoder = std::function<DecodedSound(const std::string&)>; // runs on the queue's thread

    explicit SoundQueue(Decoder decoder = decode_sound) : decoder_(std::move(decoder)) {}
    // Waits for the file being read, if any.
    ~SoundQueue();
    SoundQueue(const SoundQueue&) = delete;
    SoundQueue& operator=(const SoundQueue&) = delete;

    // Queues `phrase` for `mod`. False, with nothing queued, when it does not fit in room(mod).
    bool add(std::string_view mod, std::vector<SoundRequest> phrase);
    // pending_only previews the result of dropping unstarted phrases in room/busy, and commits it in stop.
    size_t room(std::string_view mod, bool pending_only = false) const;
    // Something of `mod` plays or waits.
    bool busy(std::string_view mod, bool pending_only = false) const;
    // Ends and drops what `mod` asked for.
    void stop(std::string_view mod, bool pending_only = false);
    // Ends and drops everything. Never waits for a file.
    void clear();
    // Each picture: the next sound starts once the one before it has ended.
    void update(VoiceMixer& mixer);
    // The file last started, empty once it has ended.
    std::string playing() const;
    // Until the files decoded ahead are ready (for tests).
    void wait_decoded();

private:
    struct Clip {
        u64 serial;
        SoundRequest request;
        bool ready = false;
        DecodedSound sound;
    };
    struct Phrase {
        std::string mod;
        std::deque<Clip> clips;
        bool started = false;
    };
    bool sounding() const { return mixer_ && mixer_->playing(voice_); }
    size_t room_locked(std::string_view mod, bool pending_only = false) const;
    Clip* next_to_decode();
    void release_beyond_ahead();
    void decode();

    const Decoder decoder_;
    mutable std::mutex mutex_;
    std::condition_variable work_, done_;
    std::thread worker_;
    bool quit_ = false, decoding_ = false;
    u64 serial_ = 0; // a result whose clip is gone is discarded
    std::deque<Phrase> phrases_; // in playing order
    VoiceMixer* mixer_ = nullptr;
    VoiceId voice_;
    std::string voice_mod_, voice_file_;
};

} // namespace gt3r::overlay
