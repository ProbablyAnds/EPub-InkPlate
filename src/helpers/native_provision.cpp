#include "helpers/native_provision.hpp"

#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
#include "controllers/catalog_profile.hpp"
#include "controllers/native_tunnel.hpp"
#include "driver/uart.h"
#include "esp_timer.h"
#include "reader_paths.hpp"
#include <cstdio>
#include <cstring>

namespace NativeProvision {
const char *activate(const char *run) {
#if RR_HAS_MICROLINK
  if (ReaderPaths::fixtureProfile || NativeTunnel::active())
    return "activation-state";
  // Bind promotion to the reader public key that transferred the qualification EPUBs.
  // The enclosing MATCH handshake has already verified the running ELF and the registered board.
  std::printf("\nRR1 %s native-activate READY -\n", run);
  std::fflush(stdout);
  char node[18]{};
  const auto deadline = esp_timer_get_time() + 5000000;
  size_t received = 0;
  while (received < 17 && esp_timer_get_time() < deadline) {
    int n = uart_read_bytes(UART_NUM_0, node + received, 17 - received, pdMS_TO_TICKS(50));
    if (n < 0)
      return "activation-frame";
    received += static_cast<size_t>(n);
  }
  if (received != 17 || node[16] != '\n' || std::strspn(node, "0123456789abcdef") != 16)
    return "activation-identity";
  node[16] = '\0';
  Catalog::Profile profile;
  profile.label = "Private catalog";
  profile.native = true;
  if (Catalog::receiveHomeProfile(profile, true))
    return "activation-profile";
  // An upgrade qualifies the existing owner identity on the new firmware.
  // Initial provisioning moves the separately qualified fixture identity into the owner slot.
  if (!NativeTunnel::matchesOwner(node) && !NativeTunnel::promoteFixture(node))
    return "activation-identity";
  if (!Catalog::saveNative(profile) || !Catalog::qualifyNativeImage() || !Catalog::selectNative(true))
    return "activation-save";
  const auto selected = Catalog::selectedProfile();
  if (!selected.native || selected.url != profile.url || selected.ca != profile.ca ||
      selected.peer != profile.peer || !Catalog::nativeQualified())
    return "activation-readback";
  std::printf("\nRR1 %s native-activate PASS -\n", run);
  std::fflush(stdout);
  return nullptr;
#else
  return "activation-unavailable";
#endif
}
}
#endif
