// Stable widget ids for the immediate-mode UI (FNV-1a of a name + index).
#pragma once
#include <cstdint>

namespace fs::ui {
constexpr uint32_t Id(const char* s, uint32_t n = 0) {
    uint32_t h = 2166136261u;
    for (; *s; ++s) { h ^= uint8_t(*s); h *= 16777619u; }
    h ^= n * 0x9E3779B9u;
    h *= 16777619u;
    return h | 1u;                       // never 0 (0 = "no widget")
}
// Sub-part of a widget (spin up/down, text-box clear button, ...).
constexpr uint32_t Sub(uint32_t id, uint32_t k) { return (id * 31u + k * 0x85EBCA6Bu) | 1u; }
} // namespace fs::ui
