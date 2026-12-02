#pragma once
#include <stdint.h>
#include <stddef.h>

// Data-only bridge. Implementations of the private renderer stay private.
namespace ryz_native_theme {
enum ColorSlot : uint32_t {
    Background, Panel, Text, MutedText, Header, Separator, Click, Selection,
    SelectionText, SliderFull, SliderEmpty, SliderKnob, SliderBorder,
    Cursor1, Cursor2, Cursor3, Cursor4, Cursor3Deep, Cursor4Deep,
    Border1, Border2, Border3, Border4, ToggleOn, ToggleOff, ToggleKnob,
    RadioRing, RadioInner, RadioSelected, Count
};
enum Flag : uint32_t { Switch2 = 1, GpuBlur = 2 };
struct Snapshot {
    uint32_t magic;
    uint32_t version;
    uint32_t bytes;
    uint32_t flags;
    uint64_t sequence;
    uint32_t colors[Count]; // RGBA8, byte order R,G,B,A; resolved by Ryzhand.
    uint32_t checksum;
};
constexpr uint32_t Magic = 0x31545952;
constexpr uint32_t Version = 1;
inline uint32_t checksum(const Snapshot& snapshot) {
    uint32_t hash = 2166136261u;
    const auto* p = reinterpret_cast<const unsigned char*>(&snapshot);
    for (size_t i=0; i<offsetof(Snapshot,checksum); ++i) hash = (hash ^ p[i]) * 16777619u;
    return hash;
}
inline bool valid(const Snapshot& s) {
    return s.magic==Magic && s.version==Version && s.bytes==sizeof(Snapshot) && s.checksum==checksum(s);
}
static_assert(sizeof(Snapshot)==144, "Theme bridge ABI changed");
}
