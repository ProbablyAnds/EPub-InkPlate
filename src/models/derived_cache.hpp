#pragma once
#include <cstdio>
#include <cerrno>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace DerivedCache {
inline bool publishCache(const std::string &pending,const std::string &name) {
  const auto prior = name + ".bak";
  struct stat st{};
  const bool exists = !stat(name.c_str(),&st);
  if (!exists && errno != ENOENT) return false;
  if (exists) {
    if (unlink(prior.c_str()) && errno != ENOENT) return false;
    if (rename(name.c_str(),prior.c_str())) return false;
  }
  if (rename(pending.c_str(),name.c_str())) {
    if (exists) rename(prior.c_str(),name.c_str());
    return false;
  }
  (void)unlink(prior.c_str()); // A leftover known backup remains available for recovery.
  return true;
}
}
