/*
 * status_icons.hpp — the status row of the HOME menu (RyazhaHome) for overlays: what it shows and the shapes of its icons.
 *
 * The header widget and sys-quick draw the same row, so network, charge and battery look the same in HOME and in every
 * overlay. The shapes are our own. They are described in units of that row at 1280x720: 20 units tall, y counted down
 * from the top of the row.
 *
 * Copyright (c) 2026 Dimasick-git
 * SPDX-License-Identifier: GPL-2.0-only
 */

#pragma once

#include <switch.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>

namespace tsl::status {

constexpr s32 RowUnits = 20;
constexpr s32 WidestIcon = 28;

enum class Icon : u8 { Wifi, NoNetwork, Cable, Plane, Bolt, Cross, Count };
constexpr s32 IconUnits[] = {WidestIcon, WidestIcon, 23, 22, 11, 16};
static_assert(std::size(IconUnits) == static_cast<size_t>(Icon::Count));

// A length of the row at the given row height, in whole pixels.
constexpr s32 scaled(s32 units, s32 height) { return std::max((units * height + RowUnits / 2) / RowUnits, 1); }

struct State {
    u32 percent = 0;                      // 0 — not read yet
    PsmChargerType charger = PsmChargerType_Unconnected;
    Icon network = Icon::NoNetwork;
    u32 lit = 0;                          // Wi-Fi: bars, 0..3; cable: 1 — there is Internet
    bool plane = false;                   // airplane mode
};

// Same rules as in HOME. psm is expected to be open. nifm is opened only for the call: it has few sessions and games need them.
inline void poll(State& state) {
    u32 percent = 0;
    if (R_SUCCEEDED(psmGetBatteryChargePercentage(&percent))) state.percent = std::min<u32>(percent, 100);
    PsmChargerType charger = PsmChargerType_Unconnected;
    if (R_SUCCEEDED(psmGetChargerType(&charger))) state.charger = charger;

    if (R_FAILED(nifmInitialize(NifmServiceType_User))) return;
    bool wireless = true;
    state.plane = R_SUCCEEDED(nifmIsWirelessCommunicationEnabled(&wireless)) && !wireless;
    NifmInternetConnectionType type{};
    NifmInternetConnectionStatus status{};
    u32 bars = 0;
    if (R_FAILED(nifmGetInternetConnectionStatus(&type, &bars, &status))) {
        state.network = Icon::NoNetwork;
        state.lit = 0;
    } else if (type == NifmInternetConnectionType_Ethernet) {
        state.network = Icon::Cable;
        state.lit = status == NifmInternetConnectionStatus_Connected;
    } else {
        state.network = Icon::Wifi;
        state.lit = std::min<u32>(bars, 3);
    }
    nifmExit();
}

struct Point { float x, y; };

template <size_t N>
bool inPolygon(const Point (&p)[N], float x, float y) {
    bool in = false;
    for (size_t i = 0, j = N - 1; i < N; j = i++)
        if ((p[i].y > y) != (p[j].y > y) && x < (p[j].x - p[i].x) * (y - p[i].y) / (p[j].y - p[i].y) + p[i].x) in = !in;
    return in;
}

// A vertical band with a rounded top; x is counted from its axis.
inline bool inArch(float x, float y, float half, float top, float radius) {
    x = std::abs(x);
    if (x > half || y < top) return false;
    const float dx = x - (half - radius), dy = top + radius - y;
    return dx <= 0 || dy <= 0 || dx * dx + dy * dy <= radius * radius;
}

inline bool inside(Icon icon, float x, float y) {
    constexpr float Diagonal = 0.70710678f;
    switch (icon) {
        case Icon::Wifi:
        case Icon::NoNetwork: {
            // A fan of 45 degrees to each side above the point (14, 20): three filled bars, or its thin outline.
            const float u = std::abs(x - 14), v = RowUnits - y, r = std::sqrt(u * u + v * v);
            const float edge = (v - u) * Diagonal;
            if (edge < -0.001f || r > 20) return false;   // points right on the side count as inside on both sides
            if (icon == Icon::Wifi) return r <= 6.2f || (r >= 10.2f && r <= 13.05f) || r >= 17.2f;
            return (r >= 18.3f && edge >= 0.95f) || (edge <= 1.7f && (u + v) * Diagonal <= 14.85f);
        }
        case Icon::Cable:
            // A plug, a bend up, a bend down and a plug: the lower half is the upper one turned around (11.5, 10).
            if (y > 10) {
                x = 23 - x;
                y = RowUnits - y;
            }
            return (x >= 16 && y <= 4) || (x >= 18 && x <= 21) ||
                   (inArch(x - 7.5f, y, 5.5f, 0.13f, 3.3f) && !inArch(x - 7.5f, y, 2.5f, 2.6f, 1.9f));
        case Icon::Plane: {
            // Nose to the right, the lower half mirrors the upper one.
            static constexpr Point Half[] = {{0, 10}, {0, 5.6f}, {1, 5.6f}, {3.65f, 8.17f}, {8.7f, 8.17f}, {6.2f, 0}, {8.2f, 0},
                                             {9.75f, 0.9f}, {14.2f, 8.17f}, {19, 8.2f}, {20.3f, 8.55f}, {21.4f, 9.1f}, {21.95f, 10}};
            return inPolygon(Half, x, y < 10 ? y : RowUnits - y);
        }
        case Icon::Bolt: {
            static constexpr Point Outline[] = {{7.85f, 1}, {9.1f, 1}, {7.1f, 8.8f}, {11, 8.8f}, {11, 9.5f}, {4.24f, 19},
                                                {3, 19}, {4.8f, 11.15f}, {0.95f, 11.15f}, {0.95f, 10.5f}};
            return inPolygon(Outline, x, y);
        }
        case Icon::Cross: {
            const float a = std::abs(x - 8 + y - 10) * Diagonal, b = std::abs(x - 8 - y + 10) * Diagonal;
            return (a <= 0.86f && b <= 10.3f) || (b <= 0.86f && a <= 10.3f);
        }
        default: return false;
    }
}

// Pixels of an icon at one row height: coverage 0..15 in the low half of a byte, the number of the Wi-Fi bar in the high one.
struct Mask {
    s32 width = 0, height = 0;
    std::array<u8, WidestIcon * RowUnits> pixels{};
};

// Made when an icon is drawn for the first time or at another height (up to RowUnits).
inline const Mask& mask(Icon icon, s32 height) {
    static std::array<Mask, static_cast<size_t>(Icon::Count)> masks;
    Mask& m = masks[static_cast<size_t>(icon)];
    height = std::clamp(height, 1, RowUnits);
    if (m.height == height) return m;
    const s32 units = IconUnits[static_cast<size_t>(icon)];
    m.height = height;
    m.width = scaled(units, height);
    constexpr s32 Samples = 8;
    const float unit = static_cast<float>(RowUnits) / height;
    for (s32 row = 0; row < m.height; ++row) {
        for (s32 column = 0; column < m.width; ++column) {
            const auto x = [&](float at) { return (column + at - m.width * 0.5f) * unit + units * 0.5f; };
            const auto y = [&](float at) { return (row + at) * unit; };
            u32 hits = 0;
            for (s32 j = 0; j < Samples; ++j)
                for (s32 i = 0; i < Samples; ++i) hits += inside(icon, x((i + 0.5f) / Samples), y((j + 0.5f) / Samples));
            u32 bar = 0;
            if (icon == Icon::Wifi) {
                const float u = x(0.5f) - 14, v = RowUnits - y(0.5f), r = std::sqrt(u * u + v * v);
                bar = (r > 8.2f) + (r > 15.1f);
            }
            m.pixels[row * m.width + column] =
                static_cast<u8>(bar << 4 | (hits * 15 + Samples * Samples / 2) / (Samples * Samples));
        }
    }
    return m;
}

}  // namespace tsl::status
