#pragma once
#include <string>
const char *ribbitNetworkProbe(const char *url, const char *ca, const char *expected, const char *run, std::string &savedBasename,
                               void (*passed)(const char *) = nullptr);
const char *ribbitNetworkCleanup();
const char *ribbitNetworkReconnects(const char *url, const char *ca, void (*snapshot)(unsigned));
const char *ribbitDiscardFixtureDownload(const std::string &name, const std::string &digest);
