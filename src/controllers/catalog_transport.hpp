#pragma once
#include "models/opds_import.hpp"
#include "controllers/catalog_profile.hpp"
#include "controllers/catalog_progress.hpp"

namespace Catalog {
int32_t expectedBytes();
bool usedGateway();
bool usedDns();
struct RetryCounts {
  unsigned attempted, recovered, exhausted;
  unsigned initialTimeout, peerReset, peerEof;
};
RetryCounts retryCounts();
using Progress = std::function<void(size_t)>;
// The PEM is a public trust anchor; caller owns the string through the transfer.
Opds::Transfer transport(const char *caPem, Opds::Cancel cancel, Progress progress,
                         const std::string &gateway = {}, const Profile *native = nullptr);
bool rejectedUntrustedIssuer();
const char *diagnostic(const char *step, const char *reason);
Opds::Storage storage();
void recoverPendingImports();
} // namespace Catalog
