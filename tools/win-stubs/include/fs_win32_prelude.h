// Force-included by scripts/syntax-check.sh for the neural TU: pull in the C++
// standard library first (macOS libc++ misbehaves when _WIN32 is predefined),
// then define _WIN32 so onnxruntime headers take their Windows paths
// (ORTCHAR_T = wchar_t, ORT_API_CALL = __stdcall ...).
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>
#ifndef _WIN32
#define _WIN32 1
#endif
#ifndef __stdcall
#define __stdcall
#endif
