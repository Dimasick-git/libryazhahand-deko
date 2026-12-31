#pragma once
// A stand-in for libnx on the PC: the names and values pads.hpp needs, and controllers that tests/pads.cpp sets by hand.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <shared_mutex>
#include <thread>

using u8 = std::uint8_t; using u32 = std::uint32_t; using u64 = std::uint64_t; using s32 = std::int32_t; using s64 = std::int64_t;
using Result = u32;
#define R_SUCCEEDED(rc) ((rc) == 0)

enum HidNpadIdType { HidNpadIdType_No1 = 0, HidNpadIdType_No2 = 1, HidNpadIdType_No3 = 2, HidNpadIdType_No4 = 3, HidNpadIdType_Handheld = 0x20 };

enum HidNpadStyleTag : u32 {
    HidNpadStyleTag_NpadFullKey = 1u << 0, HidNpadStyleTag_NpadHandheld = 1u << 1, HidNpadStyleTag_NpadJoyDual = 1u << 2,
    HidNpadStyleTag_NpadJoyLeft = 1u << 3, HidNpadStyleTag_NpadJoyRight = 1u << 4, HidNpadStyleTag_NpadGc = 1u << 5,
    HidNpadStyleTag_NpadSystemExt = 1u << 29, HidNpadStyleSet_NpadStandard = 0x1F,
};

enum : u32 {
    HidNpadAttribute_IsConnected = 1u << 0, HidNpadAttribute_IsWired = 1u << 1,
    HidNpadAttribute_IsLeftConnected = 1u << 2, HidNpadAttribute_IsRightConnected = 1u << 4,
};

enum HidNpadHandheldActivationMode { HidNpadHandheldActivationMode_Dual = 0, HidNpadHandheldActivationMode_Single = 1 };

enum HidNpadButton : u64 {
    HidNpadButton_A = 1u << 0, HidNpadButton_B = 1u << 1, HidNpadButton_X = 1u << 2, HidNpadButton_Y = 1u << 3,
    HidNpadButton_StickL = 1u << 4, HidNpadButton_StickR = 1u << 5, HidNpadButton_L = 1u << 6, HidNpadButton_R = 1u << 7,
    HidNpadButton_ZL = 1u << 8, HidNpadButton_ZR = 1u << 9, HidNpadButton_Plus = 1u << 10, HidNpadButton_Minus = 1u << 11,
    HidNpadButton_Left = 1u << 12, HidNpadButton_Up = 1u << 13, HidNpadButton_Right = 1u << 14, HidNpadButton_Down = 1u << 15,
    HidNpadButton_StickLLeft = 1u << 16, HidNpadButton_StickLUp = 1u << 17, HidNpadButton_StickLRight = 1u << 18, HidNpadButton_StickLDown = 1u << 19,
    HidNpadButton_StickRLeft = 1u << 20, HidNpadButton_StickRUp = 1u << 21, HidNpadButton_StickRRight = 1u << 22, HidNpadButton_StickRDown = 1u << 23,
    HidNpadButton_LeftSL = 1u << 24, HidNpadButton_LeftSR = 1u << 25, HidNpadButton_RightSL = 1u << 26, HidNpadButton_RightSR = 1u << 27,
    HidNpadButton_AnySL = HidNpadButton_LeftSL | HidNpadButton_RightSL, HidNpadButton_AnySR = HidNpadButton_LeftSR | HidNpadButton_RightSR,
};

struct HidAnalogStickState { s32 x, y; };
struct HidNpadCommonState { u64 buttons; HidAnalogStickState analog_stick_l, analog_stick_r; u32 attributes; };
struct PadState { u32 style_set, attributes; u64 buttons_cur, buttons_old; HidAnalogStickState sticks[2]; HidNpadIdType id; };

// The controllers of the test: 0 - the console, 1-8 - players
struct FakePad { u32 style = 0, attributes = 0; u64 buttons = 0; HidAnalogStickState left{}, right{}; };
inline FakePad g_fake[9];
inline u64 g_fakeNs = 1;
inline u32 g_fakePlayers = 0, g_fakeStyles = 0;
inline HidNpadHandheldActivationMode g_fakeMode = HidNpadHandheldActivationMode_Dual;

struct RwLock { std::shared_mutex mutex; };
inline void rwlockReadLock(RwLock* lock) { lock->mutex.lock_shared(); }
inline void rwlockReadUnlock(RwLock* lock) { lock->mutex.unlock_shared(); }
inline void rwlockWriteLock(RwLock* lock) { lock->mutex.lock(); }
inline void rwlockWriteUnlock(RwLock* lock) { lock->mutex.unlock(); }

// The real one aborts the program for a read of the closed hid, this one counts them
inline std::atomic<bool> g_fakeOpen{ true };
inline std::atomic<int> g_fakeReads{ 0 }, g_fakeAborts{ 0 };
inline void fakeRead() { ++g_fakeReads; if (!g_fakeOpen) ++g_fakeAborts; }
inline void hidExit() { g_fakeOpen = false; g_fakeMode = HidNpadHandheldActivationMode_Dual; g_fakePlayers = 0; }
inline Result hidInitialize() { for (int i = 0; i < 50; ++i) std::this_thread::yield(); g_fakeOpen = true; return 0; }

struct HidTouchScreenState { s32 count; };
inline s32 g_fakeFingers = 0;
inline size_t hidGetTouchScreenStates(HidTouchScreenState* out, size_t) { fakeRead(); out->count = g_fakeFingers; return 1; }

inline FakePad& fakePad(HidNpadIdType id) { return g_fake[id == HidNpadIdType_Handheld ? 0 : id + 1]; }
// As the system does it: a single attached Joy-Con is there only in the Single mode, a player only among the supported ones
inline bool fakeVisible(HidNpadIdType id) {
    const FakePad& pad = fakePad(id);
    if (!(pad.attributes & HidNpadAttribute_IsConnected) || !(pad.style & g_fakeStyles)) return false;
    if (id != HidNpadIdType_Handheld) return static_cast<u32>(id) < g_fakePlayers;
    const u32 both = HidNpadAttribute_IsLeftConnected | HidNpadAttribute_IsRightConnected;
    return g_fakeMode == HidNpadHandheldActivationMode_Single || (pad.attributes & both) == both;
}

// The mode stays as it was: checked on the console
inline void padConfigureInput(u32 players, u32 styles) { g_fakePlayers = players; g_fakeStyles = styles; }
inline Result hidSetNpadHandheldActivationMode(HidNpadHandheldActivationMode mode) { g_fakeMode = mode; return 0; }
inline Result hidGetNpadHandheldActivationMode(HidNpadHandheldActivationMode* mode) { *mode = g_fakeMode; return 0; }
inline void padInitialize(PadState* pad, HidNpadIdType id) { *pad = {}; pad->id = id; }
inline void padUpdate(PadState* pad) {
    fakeRead();
    const FakePad& from = fakePad(pad->id);
    const HidNpadIdType id = pad->id;
    *pad = {};
    pad->id = id;
    if (!fakeVisible(pad->id)) return;
    pad->style_set = from.style | HidNpadStyleTag_NpadSystemExt;
    pad->attributes = from.attributes;
    pad->buttons_cur = from.buttons;
    pad->sticks[0] = from.left;
    pad->sticks[1] = from.right;
}
inline size_t fakeStates(HidNpadIdType id, HidNpadCommonState* out) {
    fakeRead();
    const FakePad& from = fakePad(id);
    *out = { from.buttons, from.left, from.right, from.attributes };
    return 1;
}
inline size_t hidGetNpadStatesJoyLeft(HidNpadIdType id, HidNpadCommonState* out, size_t) { return fakeStates(id, out); }
inline size_t hidGetNpadStatesJoyRight(HidNpadIdType id, HidNpadCommonState* out, size_t) { return fakeStates(id, out); }
inline u64 armGetSystemTick() { return g_fakeNs; }
inline u64 armTicksToNs(u64 ticks) { return ticks; }
