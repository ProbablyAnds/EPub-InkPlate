#pragma once
#include <string>
const char *ribbitNetworkProbe(const char *url, const char *ca, const char *expected, std::string &savedBasename,
                               void (*passed)(const char *) = nullptr);
const char *ribbitNetworkCleanup();
const char *ribbitNetworkReconnects(const char *url, const char *ca, void (*snapshot)(unsigned));
