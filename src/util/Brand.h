// Product identity in one place (window titles, paths, installer-visible names).
// Internal identifiers (namespace fs, source file names) stay unchanged.
#pragma once

namespace fs::brand {
inline constexpr wchar_t kName[]          = L"Lossful Shrinking";
inline constexpr char    kNameA[]         = "Lossful Shrinking";
inline constexpr wchar_t kDataDir[]       = L"LossfulShrinking";      // %LOCALAPPDATA%\<this>
inline constexpr wchar_t kLegacyDataDir[] = L"FlowScale";             // migrated on first start
inline constexpr wchar_t kMutex[]         = L"LossfulShrinking.SingleInstance";
inline constexpr wchar_t kLogFile[]       = L"lossful-shrinking.log";
inline constexpr wchar_t kRunValue[]      = L"LossfulShrinking";      // HKCU\...\Run value name
inline constexpr wchar_t kRepoUrl[]       = L"https://github.com/Yourself101BRO/flowscale";
} // namespace fs::brand
