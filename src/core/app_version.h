#pragma once

#include <QString>

namespace ccv2 {

inline constexpr const char *kAppDisplayName = "NeuroCommand (Neural Signal Command Center V6)";
inline constexpr const char *kAppVersion = "6.0.39";
inline constexpr const char *kAppBuildDate = "20261127";
inline constexpr const char *kAppVersionDisplay = "6.0.39-20261127";
inline constexpr const char *kReleasePageUrl =
    "https://github.com/QianLei31/NeuroCommand/releases/latest";
inline constexpr const char *kReleaseRepositoryUrl =
    "https://github.com/QianLei31/NeuroCommand";
inline constexpr const char *kReleaseApiUrl =
    "https://api.github.com/repos/QianLei31/NeuroCommand/releases/latest";

inline QString appVersionDisplay()
{
    return QString::fromLatin1(kAppVersionDisplay);
}

}  // namespace ccv2
