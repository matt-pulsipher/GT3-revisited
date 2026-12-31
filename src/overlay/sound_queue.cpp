#include "overlay/sound_queue.h"

#include "audio/music_file.h"
#include "base/log.h"
#include "formats/ps_adpcm.h"

#include <algorithm>
#include <map>

namespace gt3r::overlay {

DecodedSound decode_sound(const std::string& path) {
    const auto stream = open_music_file(path, false);
    if (!stream || !stream->channels() || !stream->sample_rate()) {
        LOG_WARN("Overlay sound %s: could not be read", path.c_str());
        return {};
    }
    const u32 channels = stream->channels(), rate = stream->sample_rate();
    std::vector<s16> mono, block(size_t(4096) * channels);
    const size_t most = size_t(rate) * kMaxSoundSeconds;
    while (mono.size() < most) {
        const size_t n = stream->read(block.data(), std::min<size_t>(4096, most - mono.size()));
        if (!n) break;
        for (size_t i = 0; i < n; ++i) {
            int sum = 0;
            for (u32 c = 0; c < channels; ++c) sum += block[i * channels + c];
            mono.push_back(s16(sum / int(channels)));
        }
    }
    if (mono.empty()) return {};
    DecodedSound out;
    out.adpcm = std::make_shared<const Bytes>(
        ps_adpcm_encode(mono.data(), mono.size(), [](size_t i, size_t n) -> u8 { return i + 1 == n ? 0x01 : 0; }));
    out.pitch = u16(std::clamp<u64>((u64(rate) * 0x1000 + 22050) / 44100, 1, 0x4000));
    return out;
}

SoundQueue::~SoundQueue() {
    clear();
    {
        const std::lock_guard lock(mutex_);
        quit_ = true;
    }
    work_.notify_all();
    if (worker_.joinable()) worker_.join();
}

size_t SoundQueue::room_locked(std::string_view mod, bool pending_only) const {
    size_t waiting = 0;
    for (const auto& p : phrases_)
        if (p.mod == mod && (!pending_only || p.started)) waiting += p.clips.size();
    return kMaxSoundsWaiting - std::min(waiting, kMaxSoundsWaiting);
}

size_t SoundQueue::room(std::string_view mod, bool pending_only) const {
    const std::lock_guard lock(mutex_);
    return room_locked(mod, pending_only);
}

bool SoundQueue::add(std::string_view mod, std::vector<SoundRequest> phrase) {
    const std::lock_guard lock(mutex_);
    if (phrase.empty() || phrase.size() > room_locked(mod)) return false;
    // A mod's n-th phrase goes ahead of the others' later ones (the one being said counts), never ahead of a
    // started phrase.
    std::map<std::string, size_t, std::less<>> turns;
    if (sounding() && (phrases_.empty() || !phrases_.front().started)) turns[voice_mod_] = 1;
    size_t turn = size_t(std::count_if(phrases_.begin(), phrases_.end(), [&](const Phrase& p) { return p.mod == mod; }));
    if (const auto it = turns.find(mod); it != turns.end()) turn += it->second;
    auto at = phrases_.begin();
    for (; at != phrases_.end(); ++at)
        if (turns[at->mod]++ > turn && !at->started) break;
    Phrase added{std::string(mod), {}, false};
    for (auto& request : phrase) added.clips.push_back({++serial_, std::move(request), false, {}});
    phrases_.insert(at, std::move(added));
    release_beyond_ahead();
    if (!worker_.joinable()) worker_ = std::thread([this] { decode(); });
    work_.notify_all();
    return true;
}

bool SoundQueue::busy(std::string_view mod, bool pending_only) const {
    const std::lock_guard lock(mutex_);
    return (sounding() && voice_mod_ == mod) ||
           std::any_of(phrases_.begin(), phrases_.end(), [&](const Phrase& p) { return p.mod == mod && (!pending_only || p.started); });
}

void SoundQueue::stop(std::string_view mod, bool pending_only) {
    const std::lock_guard lock(mutex_);
    std::erase_if(phrases_, [&](const Phrase& p) { return p.mod == mod && (!pending_only || !p.started); });
    if (!pending_only && mixer_ && voice_mod_ == mod) {
        mixer_->stop(voice_);
        voice_ = {};
    }
    work_.notify_all();
}

void SoundQueue::clear() {
    const std::lock_guard lock(mutex_);
    phrases_.clear();
    if (mixer_) mixer_->stop(voice_);
    voice_ = {};
}

void SoundQueue::update(VoiceMixer& mixer) {
    const std::lock_guard lock(mutex_);
    mixer_ = &mixer;
    while (!sounding() && !phrases_.empty() && phrases_.front().clips.front().ready) {
        Phrase& phrase = phrases_.front();
        const Clip clip = std::move(phrase.clips.front());
        phrase.clips.pop_front();
        phrase.started = true;
        voice_mod_ = phrase.mod;
        if (phrase.clips.empty()) phrases_.pop_front();
        work_.notify_all();
        if (!clip.sound.adpcm) continue;
        VoiceParams p;
        p.data = clip.sound.adpcm;
        p.pitch = clip.sound.pitch;
        p.vol_l = p.vol_r = s16(0x3FFF * std::clamp(clip.request.volume, 0.0f, 1.0f));
        voice_ = mixer.key_on(p);
        voice_file_ = clip.request.file;
    }
}

std::string SoundQueue::playing() const {
    const std::lock_guard lock(mutex_);
    return sounding() ? voice_file_ : std::string();
}

SoundQueue::Clip* SoundQueue::next_to_decode() {
    size_t ahead = 0;
    for (auto& p : phrases_)
        for (auto& c : p.clips) {
            if (ahead++ == kSoundsDecodedAhead) return nullptr;
            if (!c.ready) return &c;
        }
    return nullptr;
}

// A phrase that went in ahead of decoded files takes their place.
void SoundQueue::release_beyond_ahead() {
    size_t ahead = 0;
    for (auto& p : phrases_)
        for (auto& c : p.clips)
            if (ahead++ >= kSoundsDecodedAhead) c.ready = false, c.sound = {};
}

void SoundQueue::decode() {
    std::unique_lock lock(mutex_);
    while (!quit_) {
        Clip* next = next_to_decode();
        if (!next) {
            done_.notify_all();
            work_.wait(lock);
            continue;
        }
        const u64 serial = next->serial;
        const std::string file = next->request.file;
        decoding_ = true;
        lock.unlock();
        DecodedSound sound;
        try {
            sound = decoder_(file);
        } catch (const std::exception& e) {
            LOG_WARN("Overlay sound %s: %s", file.c_str(), e.what());
        }
        lock.lock();
        decoding_ = false;
        for (auto& p : phrases_)
            for (auto& c : p.clips)
                if (c.serial == serial) c.ready = true, c.sound = std::move(sound);
        release_beyond_ahead();
    }
}

void SoundQueue::wait_decoded() {
    std::unique_lock lock(mutex_);
    done_.wait(lock, [&] { return !decoding_ && !next_to_decode(); });
}

} // namespace gt3r::overlay
