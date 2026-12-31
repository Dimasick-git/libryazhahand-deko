#include "../libtesla/include/pads.hpp"
#include <cstdio>

using namespace tsl;

namespace {
    constexpr u32 WIRED = HidNpadAttribute_IsWired, LEFT = HidNpadAttribute_IsLeftConnected, RIGHT = HidNpadAttribute_IsRightConnected;
    constexpr u64 MENU = HidNpadButton_ZL | HidNpadButton_ZR | HidNpadButton_Down;   // the combination that opens the menu
    enum { Console = 0, P1, P2, P3, P4 };

    int failed = 0;
    void check(bool ok, const char* scene, const char* what) {
        if (!ok) { ++failed; std::printf("FAILED  %s: %s\n", scene, what); }
    }

    void connect(int pad, u32 style, u32 halves) { g_fake[pad] = {}; g_fake[pad].style = style; g_fake[pad].attributes = HidNpadAttribute_IsConnected | halves; }
    void attach(u32 halves)  { connect(Console, HidNpadStyleTag_NpadHandheld, halves | WIRED); }
    void leftAlone(int pad)  { connect(pad, HidNpadStyleTag_NpadJoyLeft, LEFT); }
    void rightAlone(int pad) { connect(pad, HidNpadStyleTag_NpadJoyRight, RIGHT); }
    void joyPair(int pad)    { connect(pad, HidNpadStyleTag_NpadJoyDual, LEFT | RIGHT); }
    void pro(int pad)        { connect(pad, HidNpadStyleTag_NpadFullKey, 0); }
    void gone(int pad)       { g_fake[pad] = {}; }

    // A reader that has been running for a while
    struct Scene {
        const char* name;
        pads::Reader reader;
        explicit Scene(const char* name) : name(name) { for (auto& pad : g_fake) pad = {}; pads::configure(); }
        void pass(u64 ms = 20) { g_fakeNs += ms * 1'000'000; reader.update(); }
        void run() { pass(); pass(1000); }
        void press(int pad, u64 keys) { g_fake[pad].buttons = keys; pass(); }
        void expect(bool ok, const char* what) { check(ok, name, what); }
        // The key pressed on this controller reaches the window as `want`, once, and stays held
        void leads(int pad, u64 key, u64 want, const char* what) {
            press(pad, key);
            expect(reader.window().down == want && reader.window().held == want, what);
            expect(reader.window().pad == (want ? pad : -1), "the controller that pressed is the one to vibrate");
            pass();
            expect(reader.window().down == 0 && reader.window().held == want && reader.window().pad == -1, "a held button is not a new press");
            press(pad, 0);
            expect(reader.window().held == 0, "released");
        }
        bool opens(u64 combo = MENU) { const auto in = reader.game(combo); return (in.held & combo) == combo && (in.down & combo); }
    };
}

int main() {
    {
        Scene s("1. both attached"); attach(LEFT | RIGHT); s.run();
        s.leads(Console, HidNpadButton_A, HidNpadButton_A, "A is A");
        s.leads(Console, HidNpadButton_Up, HidNpadButton_Up, "up is up");
        s.press(Console, HidNpadButton_ZL | HidNpadButton_ZR); s.expect(!s.opens(), "two keys of three don't open");
        s.press(Console, MENU); s.expect(s.opens(), "the combination opens");
        s.pass(); s.expect(!s.opens(), "once");
    }
    {
        Scene s("2. left attached, right on Bluetooth"); attach(LEFT); rightAlone(P1); s.run();
        s.leads(Console, HidNpadButton_Down, HidNpadButton_Down, "the attached one is upright");
        s.leads(P1, HidNpadButton_X, HidNpadButton_A, "the free one is sideways: the rightmost is A");
        s.leads(P1, HidNpadButton_A, HidNpadButton_B, "the lowest is B");
        s.leads(P1, HidNpadButton_Y, HidNpadButton_X, "the topmost is X");
        s.leads(P1, HidNpadButton_B, HidNpadButton_Y, "the leftmost is Y");
        g_fake[Console].buttons = HidNpadButton_ZL | HidNpadButton_Down; s.pass();
        s.press(P1, HidNpadButton_ZR); s.expect(s.opens(), "the combination works over both halves");
    }
    {
        Scene s("3. right attached, left on Bluetooth"); attach(RIGHT); leftAlone(P1); s.run();
        s.leads(Console, HidNpadButton_A, HidNpadButton_A, "the attached one is upright");
        s.leads(P1, HidNpadButton_Down, HidNpadButton_A, "the rightmost is A");
        s.leads(P1, HidNpadButton_Left, HidNpadButton_B, "the lowest is B");
        s.leads(P1, HidNpadButton_Right, HidNpadButton_X, "the topmost is X");
        s.leads(P1, HidNpadButton_Up, HidNpadButton_Y, "the leftmost is Y");
    }
    {
        Scene s("4. one attached, nothing else"); attach(LEFT); s.run();
        s.leads(Console, HidNpadButton_Right, HidNpadButton_Right, "left");
        attach(RIGHT); s.pass();
        s.leads(Console, HidNpadButton_B, HidNpadButton_B, "right");
    }
    {
        Scene s("5. a pair on Bluetooth"); joyPair(P1); s.run();
        s.leads(P1, HidNpadButton_A, HidNpadButton_A, "A is A");
        s.press(P1, MENU); s.expect(s.opens(), "the combination opens");
    }
    {
        Scene s("6. two on Bluetooth, each on its own"); leftAlone(P1); rightAlone(P2); s.run();
        s.leads(P1, HidNpadButton_Down, HidNpadButton_A, "left leads the window");
        s.leads(P2, HidNpadButton_X, HidNpadButton_A, "right leads the window");
        g_fake[P1].buttons = HidNpadButton_ZL | HidNpadButton_Down; s.pass();
        s.press(P2, HidNpadButton_ZR); s.expect(s.opens(), "the combination works over both");
    }
    {
        Scene s("7. one on Bluetooth, sideways"); leftAlone(P1); s.run();
        s.leads(P1, HidNpadButton_LeftSL, HidNpadButton_L, "SL is L");
        s.leads(P1, HidNpadButton_LeftSR, HidNpadButton_R, "SR is R");
        s.leads(P1, HidNpadButton_Minus, HidNpadButton_Minus, "minus");
        s.leads(P1, HidNpadButton_StickLRight, HidNpadButton_StickLUp | HidNpadButton_Up, "the stick is turned");
        s.leads(P1, HidNpadButton_L | HidNpadButton_ZL, 0, "L and ZL are under the palm: nothing");
        g_fake[P1].left = { 100, 30000 }; s.pass();                                       // pushed to its own top: to the left for the user
        s.expect(s.reader.window().left.x == -30000 && s.reader.window().left.y == 100, "the left stick");
        gone(P1); rightAlone(P1); s.pass();
        s.leads(P1, HidNpadButton_RightSL, HidNpadButton_L, "SL is L on the right one");
        s.leads(P1, HidNpadButton_RightSR, HidNpadButton_R, "SR is R on the right one");
        s.leads(P1, HidNpadButton_Plus, HidNpadButton_Plus, "plus");
        s.leads(P1, HidNpadButton_StickRUp, HidNpadButton_StickLRight | HidNpadButton_Right, "the stick is turned the other way");
        g_fake[P1].right = { 100, 30000 }; s.pass();
        s.expect(s.reader.window().left.x == 30000 && s.reader.window().left.y == -100, "the right stick becomes the left one");
        s.expect(s.reader.window().right.x == 0 && s.reader.window().right.y == 0, "and there is no right stick");
    }
    {
        Scene s("8. a Pro Controller and what is attached"); attach(LEFT | RIGHT); pro(P1); s.run();
        s.leads(P1, HidNpadButton_A, HidNpadButton_A, "the Pro leads the window");
        s.leads(Console, HidNpadButton_A, HidNpadButton_A, "the attached ones too");
        g_fake[Console].left = { 40, -30 }; g_fake[P1].left = { 0, 20000 }; s.pass();      // the attached stick is not at exact zero
        s.expect(s.reader.window().left.y == 20000, "the stick pushed further wins");
        s.expect(s.reader.game().left.y == 20000, "in the game as well");
    }
    {
        Scene s("9. the controller is the third player"); pro(P3); s.run();
        s.leads(P3, HidNpadButton_A, HidNpadButton_A, "leads the window");
        s.press(P3, MENU); s.expect(s.opens(), "opens the menu");
    }
    {
        Scene s("10. a Joy-Con is taken off and put back"); attach(LEFT | RIGHT); s.run();
        g_fake[Console].buttons = HidNpadButton_Down; s.pass();
        s.expect(s.reader.window().held == HidNpadButton_Down, "down is held");
        attach(RIGHT); s.pass();
        s.expect(s.reader.window().held == 0, "nothing sticks when the left one goes");
        leftAlone(P1); g_fake[P1].buttons = HidNpadButton_Down; s.pass();
        s.expect(s.reader.window().down == 0 && s.reader.window().held == 0, "the button held while it connects is not A");
        s.pass(200); s.expect(s.reader.window().held == 0, "nor later");
        s.press(P1, 0); s.leads(P1, HidNpadButton_Down, HidNpadButton_A, "after a release it is A");
        gone(P1); attach(LEFT | RIGHT); g_fake[Console].buttons = HidNpadButton_A; s.pass();
        s.expect(s.reader.window().down == 0 && s.reader.window().held == 0, "putting it back presses nothing");
        s.press(Console, 0); s.leads(Console, HidNpadButton_A, HidNpadButton_A, "and works right after");
    }
    {
        Scene s("11. after sleep"); attach(LEFT); s.run();
        g_fakeMode = HidNpadHandheldActivationMode_Dual; g_fakePlayers = 0; s.pass();      // hidExit dropped the configuration
        s.press(Console, HidNpadButton_A); s.expect(s.reader.window().held == 0, "without configure() a single one is silent");
        s.press(Console, 0);
        pads::configure(); s.reader.reset(); s.pass();
        s.leads(Console, HidNpadButton_Up, HidNpadButton_Up, "with it the attached one works again");
    }
    {
        Scene s("12. four players in one game"); for (int pad : { P1, P2, P3, P4 }) pro(pad); s.run();
        g_fake[P1].buttons = HidNpadButton_ZL; g_fake[P2].buttons = HidNpadButton_ZR; g_fake[P3].buttons = HidNpadButton_Down; s.pass();
        s.expect(!s.opens(), "a button from each doesn't open the menu");
        g_fake[P3].buttons = MENU; s.pass(); s.expect(s.opens(), "all from the third one does, while the first is playing");
        g_fake[P2].buttons = g_fake[P3].buttons = 0; s.press(P1, HidNpadButton_ZL | HidNpadButton_A);
        s.expect(s.reader.game(MENU).held == (HidNpadButton_ZL | HidNpadButton_A), "the first one goes before the others");
    }
    {
        Scene s("13. four Joy-Con of four people"); leftAlone(P1); rightAlone(P2); leftAlone(P3); rightAlone(P4); s.run();
        g_fake[P1].buttons = HidNpadButton_ZL | HidNpadButton_Down; s.pass();
        s.press(P2, HidNpadButton_ZR); s.expect(!s.opens(), "are not taken for pairs");
    }
    {
        Scene s("14. the overlay starts while the combination is held"); attach(LEFT | RIGHT);
        g_fake[Console].buttons = HidNpadButton_ZL | HidNpadButton_Down;
        g_fake[Console].attributes = 0; s.pass(5);                                          // the system hasn't answered yet
        attach(LEFT | RIGHT); g_fake[Console].buttons = HidNpadButton_ZL | HidNpadButton_Down; s.pass(5);
        s.expect(s.reader.window().down == 0, "nothing is pressed");
        s.expect(s.reader.window().held == (HidNpadButton_ZL | HidNpadButton_Down), "but it is held");
        s.press(Console, MENU); s.expect(s.opens(), "so the third key works at once");
    }
    {
        Scene s("15. a thread of its own, without a reader"); attach(LEFT); rightAlone(P1);
        g_fake[Console].buttons = HidNpadButton_ZL; g_fake[P1].buttons = HidNpadButton_X | HidNpadButton_ZR;
        s.expect(pads::heldByOne().held == (HidNpadButton_ZL | HidNpadButton_X | HidNpadButton_ZR), "one person: as printed");
        s.expect(pads::heldByAny().held == (HidNpadButton_ZL | HidNpadButton_A), "for a window: turned");
        s.expect(pads::heldByAny().down == 0 && pads::heldByOne().down == 0, "no presses");
    }
    {
        Scene s("16. left attached, the first player on a Pro, right on Bluetooth is the second"); attach(LEFT); pro(P1); rightAlone(P2);
        g_fake[Console].buttons = HidNpadButton_ZL; g_fake[P2].buttons = HidNpadButton_ZR;
        s.expect(pads::heldByOne().held == (HidNpadButton_ZL | HidNpadButton_ZR), "the halves are in the hands of one person");
    }
    {
        Scene s("17. another overlay changes the settings they share"); attach(LEFT); rightAlone(P3); s.run();
        s.expect(!pads::keep(), "nothing to put back");
        padConfigureInput(2, HidNpadStyleSet_NpadStandard | HidNpadStyleTag_NpadSystemExt);
        hidSetNpadHandheldActivationMode(HidNpadHandheldActivationMode_Dual); s.pass();
        s.press(Console, HidNpadButton_Down); s.expect(s.reader.window().held == 0, "the attached one is lost");
        s.press(Console, 0);
        s.expect(pads::keep(), "put back");
        s.expect(!pads::keep(), "once"); s.pass();
        s.leads(Console, HidNpadButton_Down, HidNpadButton_Down, "the attached one leads again");
        s.leads(P3, HidNpadButton_X, HidNpadButton_A, "and so does the third player");
    }
    {
        Scene s("18. the power button while a thread of its own reads"); attach(LEFT); s.run();
        std::atomic<bool> stop{ false };
        const int before = g_fakeReads;
        std::thread own([&] { HidTouchScreenState state{}; while (!stop) { pads::heldByOne(); pads::heldByAny(); pads::touch(state); } });
        while (g_fakeReads == before) std::this_thread::yield();
        for (int i = 0; i < 2000; ++i) { pads::reopen(); std::this_thread::yield(); }
        stop = true; own.join();
        s.expect(g_fakeAborts == 0, "nobody reads hid while it is closed");
        s.reader.reset(); s.pass();
        s.leads(Console, HidNpadButton_Up, HidNpadButton_Up, "the attached one works after it");
        HidTouchScreenState state{};
        s.expect(!pads::touch(state), "no finger");
        g_fakeFingers = 1; s.expect(pads::touch(state), "a finger");
        g_fakeFingers = 0;
    }
    std::printf(failed ? "%d failed\n" : "controllers: all right\n", failed);
    return failed != 0;
}
