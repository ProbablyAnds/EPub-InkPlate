#pragma once

namespace Catalog { struct Profile; }
namespace CatalogKeyQualification {
using ObserveStatus = void (*)(const char *, int);
// Requires a claimed fixture and its live, policy-checked catalog peer.
const char *check(const Catalog::Profile &profile, const char *run, ObserveStatus observe = nullptr);
}
