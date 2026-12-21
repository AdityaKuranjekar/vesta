// manifest: stub until T105
#include "vesta/storage/manifest.h"

namespace vesta::storage {

Result<Manifest> Manifest::load(fs::Fs&, const std::string&) { unimplemented("Manifest::load"); }
Status Manifest::publish(fs::Fs&, const std::string&, const Manifest&) {
  unimplemented("Manifest::publish");
}
Status format_store(fs::Fs&, const std::string&, std::array<std::byte, 16>) {
  unimplemented("format_store");
}

}  // namespace vesta::storage
