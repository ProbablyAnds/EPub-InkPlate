#pragma once

namespace NativeProvision {
// Called on UART0 only after the host and running reader verify the board and image.
const char *activate(const char *run);
}
