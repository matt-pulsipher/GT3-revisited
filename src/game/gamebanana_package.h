#pragma once

#include "net/gamebanana.h"
#include "vfs/vfs.h"

namespace gt3r::data { class CarDatabase; }
namespace gt3r::gb { struct Preview; }

namespace gt3r::game {
struct OnlineCar;
enum class PackageKind { Course, Car, Wheels, Livery };

// A browser install owns a whole ZIP. A lobby install owns only the checked package.
class GameBananaSources {
public:
    explicit GameBananaSources(const std::string& data);
    void installed(PackageKind, const std::string& hash, const std::string& label, gb::Source,
                   const data::CarDatabase&, const Vfs&);
    gb::Sources car(const OnlineCar&, const data::CarDatabase&, const Vfs&) const;
    gb::Source course(const Vfs&, const std::string& label, const std::string& hash) const;

private:
    gb::Source find(const std::string& folder, const std::string& hash, bool livery = false) const;
    std::string directory_;
    gb::Sources browser_;
    struct Download {
        std::string hash;
        gb::Source source;
    };
    std::map<std::string, Download> downloads_;
};

struct GameBananaRequest {
    PackageKind kind;
    gb::Source source;
    bool peer;
    struct Item {
        std::string label, hash;
        u32 size;
        bool operator==(const Item&) const = default;
    };
    std::vector<Item> items;
    bool operator==(const GameBananaRequest&) const = default;
};

// Worker only. Reuse the last unpacked ZIP when several offers share one file.
std::vector<Bytes> download_packages(gb::Job&, gb::Client&, const std::string& data, Volume&, const GameBananaRequest&,
                                     std::shared_ptr<gb::Preview>& archive, std::optional<ModInfo> local_car = {});
} // namespace gt3r::game
