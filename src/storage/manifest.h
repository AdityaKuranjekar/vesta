// manifest: internal configuration-aware store formatting
#pragma once

#include "vesta/storage/manifest.h"

namespace vesta::storage {

[[nodiscard]] Status format_store(fs::Fs& fs, const std::string& dir,
                                  std::array<std::byte, 16> uuid, const ManifestSettings& settings);

}
