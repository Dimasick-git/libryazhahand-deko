#pragma once
#include <switch.h>
#include <array>
#include <bit>

// Buttons and sticks of every controller: the console in handheld mode and eight players, with any mix of Joy-Con.
// tests/pads.cpp runs it on the PC with a stand-in for libnx.
namespace tsl::pads {

    // Eight players, and handheld mode with even one Joy-Con attached: by default the system waits for both and gives
    // nothing from a single one. NpadGc: GameCube controllers on the USB adapter (Dimasick-git/RyazhaTune#33).
    // hidExit drops it all, so this follows every hidInitialize.
    inline Result configure() {
        padConfigureInput(8, HidNpadStyleSet_NpadStandard | HidNpadStyleTag_NpadSystemExt | HidNpadStyleTag_NpadGc);
        return hidSetNpadHandheldActivationMode(HidNpadHandheldActivationMode_Single);
    }

    // The power button makes the library close hid and open it again, and libnx aborts whoever reads it in between
    // (2345-0008): the overlay is gone until the console is restarted. The library does it under this lock, and a thread
    // of its own holds HidOpen while it reads hid; heldByAny, heldByOne and touch already do.
    inline RwLock hidLock{};

    class HidOpen {
    public:
        HidOpen() { rwlockReadLock(&hidLock); }
        ~HidOpen() { rwlockReadUnlock(&hidLock); }
        HidOpen(const HidOpen&) = delete;
        HidOpen& operator=(const HidOpen&) = delete;
    };

    inline Result reopen() {
        rwlockWriteLock(&hidLock);
        hidExit();
        const Result rc = hidInitialize();
        if (R_SUCCEEDED(rc)) configure();
        rwlockWriteUnlock(&hidLock);
        return rc;
    }

    // Overlays are not applets: they share one set of settings, and any of them can change it for the rest. For a look now
    // and then; true if it had to be put back. (Opening an overlay with an older library next to this one changes nothing.)
    inline bool keep() {
        HidNpadHandheldActivationMode mode = HidNpadHandheldActivationMode_Single;
        if (hidGetNpadHandheldActivationMode(&mode) || mode == HidNpadHandheldActivationMode_Single) return false;
        configure();
        return true;
    }

    struct Input {
        u64 down = 0, held = 0;
        HidAnalogStickState left{}, right{};
        int pad = -1;                              // whose press `down` is: 0 - the console, 1-8 - a player, -1 - no press
    };

    // Everything that can be pressed, without the directions of the sticks
    inline constexpr u64 KEYS =
        HidNpadButton_A | HidNpadButton_B | HidNpadButton_X | HidNpadButton_Y | HidNpadButton_Up | HidNpadButton_Down |
        HidNpadButton_Left | HidNpadButton_Right | HidNpadButton_L | HidNpadButton_R | HidNpadButton_ZL | HidNpadButton_ZR |
        HidNpadButton_StickL | HidNpadButton_StickR | HidNpadButton_Plus | HidNpadButton_Minus | HidNpadButton_AnySL | HidNpadButton_AnySR;

    // A single Joy-Con on Bluetooth is held sideways, one attached to the console never is
    enum class Grip : u8 { Upright, LeftSideways, RightSideways };

    // The buttons as they lie under the thumbs: the rightmost is A, SL and SR are L and R. The only stick is the left one,
    // and the D-pad too, for those who turned the navigation with sticks off.
    constexpr u64 turned(u64 keys, Grip grip) {
        u64 out = 0;
        const auto map = [&](u64 from, u64 to) { if (keys & from) out |= to; };
        if (grip == Grip::LeftSideways) {
            map(HidNpadButton_Down, HidNpadButton_A);         map(HidNpadButton_Left, HidNpadButton_B);
            map(HidNpadButton_Right, HidNpadButton_X);        map(HidNpadButton_Up, HidNpadButton_Y);
            map(HidNpadButton_LeftSL, HidNpadButton_L);       map(HidNpadButton_LeftSR, HidNpadButton_R);
            map(HidNpadButton_Minus, HidNpadButton_Minus);    map(HidNpadButton_StickL, HidNpadButton_StickL);
            map(HidNpadButton_StickLRight, HidNpadButton_StickLUp | HidNpadButton_Up);
            map(HidNpadButton_StickLDown, HidNpadButton_StickLRight | HidNpadButton_Right);
            map(HidNpadButton_StickLLeft, HidNpadButton_StickLDown | HidNpadButton_Down);
            map(HidNpadButton_StickLUp, HidNpadButton_StickLLeft | HidNpadButton_Left);
        } else if (grip == Grip::RightSideways) {
            map(HidNpadButton_X, HidNpadButton_A);            map(HidNpadButton_A, HidNpadButton_B);
            map(HidNpadButton_Y, HidNpadButton_X);            map(HidNpadButton_B, HidNpadButton_Y);
            map(HidNpadButton_RightSL, HidNpadButton_L);      map(HidNpadButton_RightSR, HidNpadButton_R);
            map(HidNpadButton_Plus, HidNpadButton_Plus);      map(HidNpadButton_StickR, HidNpadButton_StickL);
            map(HidNpadButton_StickRLeft, HidNpadButton_StickLUp | HidNpadButton_Up);
            map(HidNpadButton_StickRUp, HidNpadButton_StickLRight | HidNpadButton_Right);
            map(HidNpadButton_StickRRight, HidNpadButton_StickLDown | HidNpadButton_Down);
            map(HidNpadButton_StickRDown, HidNpadButton_StickLLeft | HidNpadButton_Left);
        } else {
            out = keys;
        }
        return out;
    }

    class Reader {
    public:
        // Start over, after configure(): what is held at that moment stays held, but is not a press
        void reset() { *this = {}; }

        // One look at all controllers
        void update() {
            const u64 now = armTicksToNs(armGetSystemTick());
            if (!m_startNs) m_startNs = now;
            // Controllers that were there all along appear a little after configure()
            const bool starting = now - m_startNs < 500'000'000ULL;
            for (size_t i = 0; i < m_pads.size(); ++i) {
                const auto id = i ? static_cast<HidNpadIdType>(HidNpadIdType_No1 + i - 1) : HidNpadIdType_Handheld;
                PadState state;
                padInitialize(&state, id);
                padUpdate(&state);
                const u32 style = state.style_set & 0xFFFF;   // without System and SystemExt: those come with any controller
                const u32 halves = state.attributes & HALVES;
                u64 keys = state.buttons_cur;
                HidAnalogStickState left = state.sticks[0], right = state.sticks[1];
                Grip grip = Grip::Upright;
                HidNpadCommonState own{};
                if (style == HidNpadStyleTag_NpadJoyLeft) {
                    hidGetNpadStatesJoyLeft(id, &own, 1);
                    grip = Grip::LeftSideways;
                    left = { -own.analog_stick_l.y, own.analog_stick_l.x };
                } else if (style == HidNpadStyleTag_NpadJoyRight) {
                    hidGetNpadStatesJoyRight(id, &own, 1);
                    grip = Grip::RightSideways;
                    left = { own.analog_stick_r.y, -own.analog_stick_r.x };
                }
                if (grip != Grip::Upright) {
                    keys = own.buttons;
                    right = {};
                }
                Pad& pad = m_pads[i];
                const u32 link = state.style_set ? CONNECTED | style | halves << 16 : 0;
                if (link != pad.link) {
                    // Just connected, or a Joy-Con was attached or taken off. The hand was busy with the controller, not with
                    // the window: what it holds counts only after a release. At the start it is held, but not pressed.
                    pad.stale = starting ? 0 : keys;
                    pad.now = keys & ~pad.stale;
                    pad.link = link;
                }
                pad.before = pad.now;
                pad.stale &= keys;
                pad.now = keys & ~pad.stale;
                pad.grip = grip;
                pad.left = left;
                pad.right = right;
            }
        }

        // The window has the input: any controller leads it
        Input window() const {
            Input in;
            for (size_t i = 0; i < m_pads.size(); ++i) {
                const Pad& pad = m_pads[i];
                const u64 now = turned(pad.now, pad.grip), down = now & ~turned(pad.before, pad.grip);
                in.held |= now;
                in.down |= down;
                if (down) in.pad = static_cast<int>(i);
                most(in.left, pad.left);
                most(in.right, pad.right);
            }
            return in;
        }

        // The game has the input, or a combination is looked for: the buttons as they are printed, and all of them from one
        // person. Otherwise four people playing together would open the menu with a button each. One person is the console
        // with player 1 (as ever), any other controller, or the two halves of a pair, if there are no other halves around.
        // `first`, `second`: whoever pressed one of these goes before the rest.
        Input game(u64 first = 0, u64 second = 0) const {
            const auto pressed = [](const Input& in, u64 combo) { return combo && (in.held & combo) == combo && (in.down & combo); };
            const u32 pair = pairMask();
            u32 own = 0b11;
            if (own & pair) own |= pair;
            const Input main = gather(own);
            if (pressed(main, first) || pressed(main, second)) return main;
            const bool idle = !(main.held & KEYS);
            Input best = main;
            for (u32 i = 0; i < m_pads.size(); ++i) {
                const u32 bit = 1u << i;
                if ((own & bit) || !m_pads[i].link) continue;
                const Input in = gather(pair & bit ? pair : bit);
                if (pressed(in, first) || pressed(in, second)) return in;
                if (idle && std::popcount(in.held & KEYS) > std::popcount(best.held & KEYS)) best = in;
            }
            return best;
        }

    private:
        static constexpr u32 CONNECTED = 1u << 31;
        static constexpr u32 HALVES = HidNpadAttribute_IsLeftConnected | HidNpadAttribute_IsRightConnected;

        struct Pad {
            u64 now = 0, before = 0, stale = 0;       // stale: held since before the controller appeared
            HidAnalogStickState left{}, right{};
            u32 link = 0;                              // what is connected: the style and the halves; 0 - nothing
            Grip grip = Grip::Upright;
        };
        std::array<Pad, 9> m_pads{};                   // the console, then players 1-8
        u64 m_startNs = 0;

        // Of several sticks, the one pushed furthest: at rest they are rarely at exact zero
        static void most(HidAnalogStickState& out, const HidAnalogStickState& in) {
            const auto length = [](const HidAnalogStickState& s) { return static_cast<s64>(s.x) * s.x + static_cast<s64>(s.y) * s.y; };
            if (length(in) > length(out)) out = in;
        }

        Input gather(u32 mask) const {
            Input in;
            for (u32 i = 0; i < m_pads.size(); ++i) {
                if (!(mask & 1u << i)) continue;
                const Pad& pad = m_pads[i];
                in.held |= pad.now;
                in.down |= pad.now & ~pad.before;
                if (pad.now & ~pad.before) in.pad = static_cast<int>(i);
                most(in.left, pad.left);
                most(in.right, pad.right);
            }
            return in;
        }

        // The left and the right Joy-Con of different controllers (one attached, one on Bluetooth; or both on their own)
        u32 pairMask() const {
            u32 lefts = 0, rights = 0;
            for (u32 i = 0; i < m_pads.size(); ++i) {
                const u32 halves = m_pads[i].link >> 16 & HALVES;
                if (halves == HidNpadAttribute_IsLeftConnected) lefts |= 1u << i;
                if (halves == HidNpadAttribute_IsRightConnected) rights |= 1u << i;
            }
            return std::has_single_bit(lefts) && std::has_single_bit(rights) ? lefts | rights : 0;
        }
    };

    // For a thread that only wants to know what is held at the moment, not what was pressed: no Reader to keep
    inline Input heldByAny() { const HidOpen hid; Reader reader; reader.update(); return reader.window(); }
    inline Input heldByOne() { const HidOpen hid; Reader reader; reader.update(); return reader.game(); }

    // For the same thread: true while there is a finger on the screen
    inline bool touch(HidTouchScreenState& state) {
        const HidOpen hid;
        return hidGetTouchScreenStates(&state, 1) && state.count > 0;
    }
}
