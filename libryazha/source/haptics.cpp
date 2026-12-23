/********************************************************************************
 * File: haptics.cpp
 * Author: ppkantorski
 * Description:
 *   This source file provides implementations for the functions declared in
 *   haptics.hpp. These functions manage haptic feedback for the Ryzhand Overlay
 *   using libnx's vibration interfaces. The dedicated haptics thread calls the
 *   standalone (blocking) functions directly, so no timer state machine or
 *   atomic flags are needed here.
 *
 *   For the latest updates and contributions, visit the project's GitHub repository.
 *   (GitHub Repository: https://github.com/ppkantorski/Ultrahand-Overlay)
 *
 *   Note: Please be aware that this notice cannot be altered or removed. It is a part
 *   of the project's documentation and must remain intact.
 * 
 *  Licensed under both GPLv2 and CC-BY-4.0
 *  Copyright (c) 2025-2026 ppkantorski
 ********************************************************************************/

#include "haptics.hpp"
#include <atomic>
#include <initializer_list>

namespace ult {

    // ===== Internal state =====
    static std::atomic<int> lastPressPad{-1};      // 0 - the console, 1-8 - a player, -1 - nobody yet

    // The controller that vibrates now
    static int vibPad = 0;
    static u32 vibStyle = 0;
    static s32 vibCount = 0;                       // a single Joy-Con has one device, other controllers have two
    static HidVibrationDeviceHandle vibHandles[2];

    // ===== Constants =====
    static constexpr u64 RUMBLE_DURATION_NS = 30'000'000ULL;
    static constexpr u64 DOUBLE_CLICK_PULSE_DURATION_NS = 30'000'000ULL;
    static constexpr u64 DOUBLE_CLICK_GAP_NS = 100'000'000ULL;

    static constexpr HidVibrationValue defaultHapticsPreset = {
        .amp_low   = 0.80f,
        .freq_low  = 210.0f,
        .amp_high  = 0.00f,
        .freq_high = 210.0f
    };

    static constexpr HidVibrationValue handheldHapticsPreset = {
        .amp_low   = 0.650f,
        .freq_low  = 210.0f,
        .amp_high  = 0.00f,
        .freq_high = 210.0f
    };

    static constexpr HidVibrationValue vibrationStop{0};

    // ===== Internal helpers =====

    static HidNpadIdType padId(int pad) {
        return pad ? static_cast<HidNpadIdType>(HidNpadIdType_No1 + pad - 1) : HidNpadIdType_Handheld;
    }

    // Without System and SystemExt: those come with any controller
    static u32 padStyle(int pad) { return hidGetNpadStyleSet(padId(pad)) & 0xFFFF; }

    // The controller of the last press. Before the first one, or when it is gone: player 1, the console, anyone.
    static int choosePad(u32& style) {
        const int last = lastPressPad.load(std::memory_order_acquire);
        if (last >= 0 && (style = padStyle(last))) return last;
        for (const int pad : { 1, 0, 2, 3, 4, 5, 6, 7, 8 })
            if ((style = padStyle(pad))) return pad;
        return 0;
    }

    // Returns the appropriate preset based on the current controller mode.
    // Handheld mode uses handheldHapticsPreset; all others use defaultHapticsPreset.
    [[gnu::noinline]] static inline const HidVibrationValue& getHapticsPreset() {
        return vibPad == 0 ? handheldHapticsPreset : defaultHapticsPreset;
    }

    static u32 vibrationSends = 0;
    static Result lastVibrationRc = 0;

    // Вибрация уходит от имени системы (aruid 0), как у оверлеев в загрузчике: они не апплеты, aruid у них 0 и так.
    // Апплету (sys-quick — overlayDisp 0x100C) hid вибрацию от его aruid не исполняет: тот не в фокусе, команда молча
    // пропадает (hidSendVibrationValues шлёт aruid процесса).
    static inline Result sendVibrationValuesAsSystem(const HidVibrationDeviceHandle* handles,
                                                     const HidVibrationValue* values, s32 count) {
        const u64 aruid = 0;
        return serviceDispatchIn(hidGetServiceSession(), 206, aruid,
            .buffer_attrs = {
                SfBufferAttr_HipcPointer | SfBufferAttr_In,
                SfBufferAttr_HipcPointer | SfBufferAttr_In,
            },
            .buffers = {
                { handles, count * sizeof(HidVibrationDeviceHandle) },
                { values, count * sizeof(HidVibrationValue) },
            },
        );
    }

    static inline void sendVibration(const HidVibrationValue* value) {
        if (!vibCount) return;
        const HidVibrationValue values[2] = { *value, *value };
        lastVibrationRc = sendVibrationValuesAsSystem(vibHandles, values, vibCount);
        ++vibrationSends;
    }

    static inline void sendVibration2x(const HidVibrationValue* value) {
        sendVibration(value);
        sendVibration(value);
    }

    // ===== Public API =====
    void initHaptics() {
        vibPad = choosePad(vibStyle);
        vibCount = 0;
        if (!vibStyle) return;
        const s32 count = vibStyle & (HidNpadStyleTag_NpadJoyLeft | HidNpadStyleTag_NpadJoyRight) ? 1 : 2;
        if (R_SUCCEEDED(hidInitializeVibrationDevices(vibHandles, count, padId(vibPad), static_cast<HidNpadStyleTag>(vibStyle))))
            vibCount = count;
    }

    void hapticsFrom(int pad) { lastPressPad.store(pad, std::memory_order_release); }

    void deinitHaptics() {
        sendVibration(&vibrationStop);
    }

    void checkAndReinitHaptics() {
        u32 style = 0;
        if (choosePad(style) == vibPad && style == vibStyle) return;
        sendVibration(&vibrationStop);             // a hold beat may still be playing on the previous one
        initHaptics();
    }

    // No controller known when a rumble is due: query again, briefly. Right after an overlay
    // process starts (e.g. Status Monitor relaunching itself to switch modes, with feedback on
    // its first frame) the npad styles can still read 0, and the rumble would be dropped while
    // the sound still plays. Waits at most ~50 ms and only in that case; this runs on the
    // haptics thread, so blocking is fine.
    static void ensureVibrationDevices() {
        for (u32 i = 0; !vibStyle && i < 10; ++i) {
            if (i) svcSleepThread(5'000'000ULL);
            initHaptics();
        }
    }

    void rumbleClickStandalone() {
        ensureVibrationDevices();
        const HidVibrationValue& preset = getHapticsPreset();
        sendVibration(&vibrationStop);
        //sendVibration(&preset);
        sendVibration2x(&preset);
        svcSleepThread(RUMBLE_DURATION_NS);
        sendVibration(&vibrationStop);
    }

    [[gnu::noinline]] void rumbleHoldBeat(int pct) {
        if (pct < 0) {
            sendVibration(&vibrationStop);
            return;
        }
        ensureVibrationDevices();
        HidVibrationValue v = getHapticsPreset();
        v.amp_low *= 0.55f + 0.0045f * pct; // 55% -> 100% of the click strength
        sendVibration(&v);
    }

    void rumbleDoubleClickStandalone() {
        ensureVibrationDevices();
        const HidVibrationValue& preset = getHapticsPreset();
        sendVibration(&vibrationStop);
        //sendVibration(&preset);
        sendVibration2x(&preset);
        svcSleepThread(DOUBLE_CLICK_PULSE_DURATION_NS);

        sendVibration(&vibrationStop);
        svcSleepThread(DOUBLE_CLICK_GAP_NS);

        //sendVibration(&preset);
        sendVibration2x(&preset);
        svcSleepThread(DOUBLE_CLICK_PULSE_DURATION_NS);

        sendVibration(&vibrationStop);
    }
}

// Для журнала окон (tesla.hpp, слабая ссылка): какой контроллер вибрирует, сколько вибраций ушло, ответ hid на последнюю.
extern "C" void ryzHapticsState(int* pad, u32* style, u32* sends, Result* lastRc) {
    *pad    = ult::vibPad;
    *style  = ult::vibStyle;
    *sends  = ult::vibrationSends;
    *lastRc = ult::lastVibrationRc;
}
