#pragma once

// PCSX2 texture packs (docs/MODDING.md "PCSX2 texture packs"): the pictures of a pack made for
// PCSX2's texture replacement, converted into a mod's textures/ folder (formats/texture_pack.h).
//
// PCSX2 names a picture by hashes of the console's video memory as the game leaves it to draw
// the texture (pcsx2_name). For a texture of the disc's sets that memory is what the set's
// uploads make, so the index names the disc's textures the same way and recognises a picture by
// its name alone. Pictures of what the game changes or composes while it runs have names no set
// gives; for those, PCSX2's dumps (textures/<serial>/dumps) hold each picture's original under
// the same name, and a dump is recognised by content: the game's textures as PCSX2 cuts them (the
// REGION_CLAMP part, Tex1::region; PCSX2's names carry its size only), with PCSX2's alpha
// (0x80 = opaque) widened the two ways the game's decode does, or opaque for textures whose
// alpha the game ignores. A recognised picture is saved under the texture's key; one that covers
// part of a texture is put into a picture of the whole texture, the rest from the game's own.

#include "formats/tex1.h"
#include "formats/texture_pack.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace gt3r::texture_pack {

// PCSX2's name for texture `i` of `set` (its dump's and replacement's file name without ".png"),
// from the GS memory `gs` the set's uploads leave: "<texels>[-<palette>][-r<w>x<h>]-<format>",
// each hash the XXH3 64-bit hash in lower-case hex without leading zeros (docs/MODDING.md
// "PCSX2 texture packs").
// - <texels>: the GS memory blocks under the texture, a row of blocks at a time, left to right.
//   For a texture smaller than a block, one whose width is cut by its region, and the formats
//   that share their words with other data (T8H, T4HL, T4HH): its texels, row by row, one byte
//   each for indexed formats (2 for CT16, 4 for CT32 / CT24). A region that cuts the height only
//   takes the rows of blocks under it.
// - <palette>: the 16 (4-bit) or 256 (8-bit) palette colors as the CLUT holds them (32 bits each,
//   16 for a CT16 palette), from CSA on; indexed formats only.
// - r<w>x<h>: an axis whose REGION_CLAMP cuts the texture (an axis left whole: 0).
// - <format>: TEX0's PSM | TW << 6 | TH << 10, as 8 hex digits.
// Checked against PCSX2's dumps for T4 and T8 textures with CT32 palettes. Empty name: a
// format or palette layout (CSM2) it is not made for here.
struct Pcsx2Name {
    std::string name;
    Tex1::Region part; // what its picture shows of the texture
};
Pcsx2Name pcsx2_name(const Tex1& set, const GsMemory& gs, size_t i);

// A replacement for the cropped picture used by a menu or HUD. Its layout keeps
// the disc picture's dimensions. Try before any display-specific palette edits.
std::optional<Tex1::Image> pcsx2_ui_picture(const Tex1& set, const GsMemory& gs, size_t i);

// Canonical PCSX2 name (without .png), including compatibility with packed legacy regions.
std::optional<std::string> pcsx2_lookup_name(std::string_view filename);
// The PNGs under `dir` (up to 16 folders deep) named the way PCSX2 names replacements: each one's canonical
// name (pcsx2_lookup_name) and path, sorted by path within each folder.
std::vector<std::pair<std::string, std::string>> pcsx2_pictures_in(const std::string& dir);
// A registered pack's pictures as its mod's folder keeps them, in this file, so that reading the mods folder need not
// list the pack again: a folder picked on Android is listed through its documents provider, which takes long for a
// pack of tens of thousands of pictures. Vfs::scan_mods uses it; Pcsx2Relister (vfs/pcsx2_relister.h) lists the
// pack again on a thread of its own and brings it up to date.
inline constexpr const char* kPcsx2ListingFile = "pcsx2-pictures.txt";
// The pictures (as pcsx2_pictures_in gives them) that the mod folder `root` keeps for the pack folder `dir`; nullopt
// when it keeps none for that folder, or the file is cut short.
std::optional<std::vector<std::pair<std::string, std::string>>> read_pcsx2_listing(const std::string& root,
                                                                                    const std::string& dir);
// Keeps `pictures` (pcsx2_pictures_in(dir)) in the mod folder `root`; none: removes the file.
bool write_pcsx2_listing(const std::string& root, const std::string& dir,
                         const std::vector<std::pair<std::string, std::string>>& pictures);
// Register a selected folder in place. Returns the mod id, or an empty id and an error.
std::string register_pcsx2_pack(const std::string& mods, const std::string& picked, const std::string& serial,
                               std::string& error);

// Whether replacement_for_set has a picture to try for the texture; with the same arguments, without reading one.
bool has_picture_for(const Pack& pack, const Tex1& set, size_t index, const GsMemory* gs, u64 native_key, const Tex0& tex0);
// Resolve one replacement from the already uploaded GS texture set. The base image is
// the whole decoded texture, used to calibrate alpha and retain pixels outside a region.
std::shared_ptr<const Image> replacement_for_set(const Pack& pack, const Tex1& set, size_t index, const GsMemory* gs,
                                                const u32* base, u64 native_key, const Tex0* effective_tex0 = nullptr);

class Pcsx2Index {
public:
    // The textures of game file `path` (contents `data`), as for_each_texture reads them.
    void add_file(const std::string& path, ByteSpan data);
    // One texture, of `path`: a game file or a part of one that the game names (a game whose files
    // have parts of their own reads them itself; Match::path is then that name).
    void add_texture(const std::string& path, const FileTexture& ft);
    size_t size() const { return by_part_.size(); }

    struct Match {
        u64 key = 0;
        std::string path, name;    // the game file and FileTexture::name
        u32 width = 0, height = 0; // the whole texture
        Tex1::Region part;         // what PCSX2 dumps of it
        int alpha = 0;             // how PCSX2's alpha a reads: 0 min(2a, 255), 1 (255a + 64) / 128, 2 opaque
    };
    // The texture a PCSX2 dump shows (its pixels as PCSX2 saved them), or nullopt.
    std::optional<Match> find(u32 width, u32 height, const std::vector<u32>& rgba) const;
    // The texture of PCSX2's name `name` (a picture's file name without ".png"), or nullopt.
    std::optional<Match> find_name(const std::string& name) const;
    size_t names() const { return by_name_.size(); }

private:
    void add(const std::string& path, const FileTexture& ft, const Tex1& set);
    void add_name(const FileTexture& ft, const Tex1& set, Match m);
    std::unordered_map<u64, Match> by_part_;          // key_of(the part's pixels) -> texture
    std::unordered_map<std::string, Match> by_name_;  // pcsx2_name -> texture
    std::unique_ptr<GsMemory> gs_;                    // the GS memory of the last set named
    u64 gs_set_ = 0;                                  // and a hash of that set's bytes
};

// A disc serial as PCSX2 names its folders: "PBPX_955.03" -> "PBPX-95503".
std::string pcsx2_serial(const std::string& serial);
// Where the game saves a disc's textures, in the user data folder: "texture-dump/<that serial>".
std::string dump_folder(const std::string& serial);

// PCSX2's alpha as the game's decode widens it (Match::alpha).
u32 widen_pcsx2_alpha(u32 rgba, int alpha);

struct Pcsx2Import {
    size_t pictures = 0; // PNGs in replacements/ (mipmap levels left out)
    size_t converted = 0;
    size_t named = 0;                    // of `converted`, recognized by their names
    std::vector<std::string> no_dump;    // a name none of the disc's textures has, and no dump of it
    std::vector<std::string> unmatched;  // the dump is none of this disc's textures (as decoded here)
    std::vector<std::string> failed;     // could not be read or written; not PNG (PCSX2 also takes DDS)
};

// Converts the pictures in `pack`/replacements (up to 16 folders deep; `pack` is PCSX2's textures/<serial>
// folder, with any dumps/ beside it) into `textures_dir`, "<PCSX2 name>-<key>.png" each. `read` gives a
// game file's contents (for pictures of part of a texture). `progress` gets (done, total).
Pcsx2Import import_pcsx2_pack(const std::string& pack, const Pcsx2Index& index, const std::string& textures_dir,
                              const std::function<std::optional<Bytes>(const std::string&)>& read,
                              const std::function<void(size_t, size_t)>& progress = {});
// The same, where `textures_of` calls `each` for every texture of a Match::path (the indexed names
// of a game whose files have parts, Pcsx2Index::add_texture).
using TexturesOf = std::function<void(const std::string& path, const std::function<void(const FileTexture&)>& each)>;
Pcsx2Import import_pcsx2_pack(const std::string& pack, const Pcsx2Index& index, const std::string& textures_dir,
                              const TexturesOf& textures_of, const std::function<void(size_t, size_t)>& progress = {});

} // namespace gt3r::texture_pack
