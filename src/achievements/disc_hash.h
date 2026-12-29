#pragma once

#include "base/reader.h"

namespace gt3r::ra {

// Hash the actual boot executable via rcheevos, using the open disc's
// uncompressed sectors. An unreadable disc returns an empty hash.
std::string disc_hash(Reader& disc);

} // namespace gt3r::ra
