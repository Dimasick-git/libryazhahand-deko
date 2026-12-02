// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Dimasick-git (RCU)
//
// Апстримное стекло Ultrahand («Frosted Glass», захват кадра через VIC) в libryazhahand не переносится: стекло у
// нас своё, на видеочипе (libglass, USING_GLASS_DIRECTIVE). Код Ultrahand 2.6 обращается к ult::glass:: из
// рендера, обоев и анимации — здесь тот же интерфейс, но стекла нет никогда: всё «недоступно», кадров нет, общий
// блок памяти — обычный aligned_alloc/free. Флаги ult::useFrostedGlass и ult::useGlassLayer (полный цвет) всегда
// false. Единственное настоящее — request(): им апстрим ходит в службы и вне стекла (hidsys 503, vi 6000/6001).
#pragma once

#include <switch.h>
#include <atomic>
#include <cstdlib>

// Регионы апстримного стекла (панели Status Monitor и оверлеев с USING_GLASS_PANEL_DIRECTIVE) тоже выключены: код под
// ULT_GLASS_REGIONS опирается на стекло Ultrahand, которого здесь нет.
#define ULT_GLASS_REGIONS 0

namespace ult::glass {

    inline Result request(Service* srv, u32 cmd, const void* in, u32 inSize, void* out = nullptr, u32 outSize = 0,
                          void* buf = nullptr, size_t bufSize = 0, Handle* outHandle = nullptr) {
        SfDispatchParams p = {};
        if (buf) {
            p.buffer_attrs.attr0 = SfBufferAttr_HipcMapAlias | SfBufferAttr_Out;
            p.buffers[0] = { buf, bufSize };
        }
        if (outHandle) {
            p.out_handle_attrs.attr0 = SfOutHandleAttr_HipcCopy;
            p.out_handles = outHandle;
        }
        return serviceDispatchImpl(srv, cmd, in, inSize, out, outSize, p);
    }

    // Размеры полос стекла: в апстриме ими заданы буферы рендера стекла (код есть, но не выполняется).
    inline constexpr u32 kScale = 8;
    inline constexpr u32 kStripW = 448 / kScale;
    inline constexpr u32 kStripH = 720 / kScale;
    inline constexpr u32 kStripCells = kStripW * kStripH;
    inline constexpr u32 kStripCap = kStripCells;
    struct Strip { u8 rgb[kStripCap * 3]; };
    struct Geo { u32 x, y, w, h; };
    inline constexpr u32 regionKey(u32 cx, u32 cy, u32 cw, u32 ch) {
        return 0x80000000u | (cx << 24) | (cy << 16) | (cw << 8) | ch;
    }

    inline std::atomic<u32> s_regionKey{0};
    inline std::atomic<u64> s_regionNs{0};
    inline std::atomic<bool> s_running{false};
    inline std::atomic<bool> s_failed{true};
    inline std::atomic<bool> s_wantCapture{false};
    inline std::atomic<bool> s_needExclude{false};
    inline std::atomic<int> s_exclState{0};
    inline std::atomic<u32> s_stripX{0};
    inline std::atomic<u32> s_session{0};
    inline std::atomic<bool> s_holding{false};
    inline std::atomic<bool> s_drewLastSession{false};
    inline std::atomic<bool> s_gameInFront{false};
    inline std::atomic<u64> s_periodNs{0};
    inline std::atomic<bool> s_curLive{false};
    inline void (*s_onRelease)() = nullptr;
    inline const u16 kBlueNoise64[64 * 64] = {};   // шум сглаживания стекла — стекла нет, нули

    enum class PoolUser : u8 { None, Glass, Wallpaper };
    inline size_t s_drawBytes = 0;
    inline bool useSharedBlock = false;
    inline void* sharedAlloc(PoolUser, size_t bytes) { return aligned_alloc(64, (bytes + 63) & ~size_t(63)); }
    inline void sharedFree(void* p) { free(p); }

    inline bool gameOutOfFocus() { return false; }
    inline int frontApplet() { return -1; }
    inline void markUsed(u64) {}
    inline void markDrawn() {}
    inline bool inUse(u64) { return false; }
    inline void ensureRunning() {}
    inline bool reserve() { return false; }
    inline bool reserved() { return false; }
    inline void release() {}
    inline void shutdown() {}
    inline void stopForPowerOff() {}
    inline void newSession() {}
    inline void dropFrames() {}
    inline void refreshFrames() {}
    inline void noteSettingEdit() {}
    inline void wakeForShow(u64) {}
    inline void setWantCapture(bool) {}
    inline void screenChanged() {}
    inline void screenChanged(bool) {}
    inline bool hasFrame() { return false; }
    inline bool unavailable() { return true; }
    inline bool heldByOther() { return false; }
    inline bool heldNow() { return false; }
    inline void startHeldCheck() {}
    inline void stopHeldCheck() {}
    inline void requestHeldCheck() {}
    inline bool heldCheckFree() { return true; }
    inline u64 lastHomePressNs() { return 0; }
    inline bool hasStandIn() { return false; }
    inline bool fetch(u32&, Strip&, Strip&, bool&, u64&, u32&) { return false; }

#if USING_LIVE_LOGGING_DIRECTIVE
    namespace live {
        inline void log(const char*, ...) {}
        inline void flushLog() {}
    }
#endif

}  // namespace ult::glass
