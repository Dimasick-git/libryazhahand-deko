// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Dimasick-git (RCU)
// Фон под стекло. См. glass_backdrop.hpp.

#include "glass_backdrop.hpp"
#include "glass_capture.hpp"
#include "glass_present.hpp"

#include <atomic>
#include <cstdio>

namespace ryz::glass::backdrop {
namespace {

constexpr u64 PeriodNs = 8'000'000;        // полное чтение регистров DC — раз в ~8 мс: дисплей меняет буфер не чаще кадра
constexpr u64 WatchNs = 2'000'000;         // между ними — запрос защёлки окна сцены: отданный на показ кадр не проглядеть
constexpr u64 StatsNs = 10'000'000'000;    // счётчики взведённой копии — в журнал раз в столько, пока оверлей виден
constexpr unsigned StatsLines = 6;
constexpr u64 IdleNs = 300'000'000;        // оверлей не рисует дольше — спрятан, искать незачем
constexpr u64 FreshNs = 2'000'000'000;     // столько оверлей на экране без найденного кадра — фон убрать
// Закрепление чужого буфера держит память его процесса (glass_capture.hpp: releaseUnseen). Буфер не на экране дольше
// UnseenNs (игра вышла, сверху меню HOME, новый свопчейн) — закрепление снять; оверлей не рисует дольше IdleReleaseNs —
// снять все. Срок спрятанного длиннее IdleNs: у режимов монитора с частотой 1 Гц кадры идут раз в секунду.
constexpr u64 UnseenNs = 3'000'000'000;
constexpr u64 IdleReleaseNs = 2'000'000'000;
constexpr unsigned ReleaseLogs = 24;       // строк о снятых закреплениях — не больше за запуск
unsigned g_releaseLogs = 0;
// Найденные номера буферов сцены — между запусками: пул HOME создаётся на загрузке и держит один номер до
// перезагрузки, с подсказкой он находится сразу, без перебора чужих буферов.
constexpr char HintsPath[] = "sdmc:/config/ryazhahand/glass_ids.txt";
constexpr unsigned MaxHints = 8;
// Номер nvmap на запуске игры: «pid номер». Пишет sys-quick (живёт с загрузки и видит запуск), читают все окна: буферы
// игры создаются в начале её жизни, и поиск от этого номера вверх находит их за доли секунды, а общий обход сверху вниз
// идёт сквозь тысячи номеров окон и самой игры — секунды (журнал 05.12: пулы игр 300 МБ с номерами 1400–1760 при
// номерах окон до 20000 находились через 3–11 с).
constexpr char AppPath[] = "sdmc:/config/ryazhahand/glass_app.txt";
#if IS_OVERLAY_APPLET_DIRECTIVE
constexpr u64 AppPollNs = 250'000'000;     // запуск игры замечается не позже чем через столько
#endif

DirectCapture g_capture;
Thread g_thread{};
bool g_started = false;
std::atomic<bool> g_run{false};
std::atomic<u64> g_frameTick{0};
std::atomic<u64> g_shownTick{0};

// Последний найденный кадр: пишет поток, читает кадр оверлея.
Mutex g_mutex;
Frame g_frame{};
bool g_have = false;
u64 g_frameFoundTick = 0;

u64 nsSince(u64 tick) { return armTicksToNs(armGetSystemTick() - tick); }

uint32_t g_hints[MaxHints] = {};
unsigned g_hintCount = 0;

// Находки буфера сцены — в журнал не больше стольких раз за запуск.
constexpr unsigned FoundLogs = 6;
uint32_t g_loggedId = 0;
unsigned g_foundLogs = 0;

void loadHints() {
    g_hintCount = 0;
    if (FILE* f = std::fopen(HintsPath, "r")) {
        unsigned id = 0;
        while (g_hintCount < MaxHints && std::fscanf(f, "%u", &id) == 1)
            if (id) g_hints[g_hintCount++] = id;
        std::fclose(f);
    }
}

// Номер на запуске идущей сейчас игры (glass_app.txt); 0 — игры нет, файла нет или он о прошлой игре.
uint32_t appFloor() {
    u64 pid = 0;
    if (R_FAILED(pmdmntGetApplicationProcessId(&pid)) || !pid) return 0;
    unsigned long long filePid = 0;
    unsigned floor = 0;
    bool read = false;
    if (FILE* f = std::fopen(AppPath, "r")) {
        read = std::fscanf(f, "%llu %u", &filePid, &floor) == 2;
        std::fclose(f);
    }
    return read && filePid == pid ? floor : 0;
}

// Окно снова на экране (или поток только начал): подсказки и номер игры — заново, их могли записать другие окна.
void rearm() {
    loadHints();
    g_capture.rearm(g_hints, g_hintCount, appFloor());
}

#if IS_OVERLAY_APPLET_DIRECTIVE
// sys-quick: запуск игры — номер свежей метки nvmap в glass_app.txt. Игра, уже шедшая при старте sys-quick, — без
// номера: её буферы старше любой метки, поиск от неё вверх ничего бы не дал.
void watchApplication() {
    static u64 lastPoll = 0;
    static bool first = true;
    static u64 knownPid = 0;
    if (lastPoll && nsSince(lastPoll) < AppPollNs) return;
    lastPoll = armGetSystemTick();
    u64 pid = 0;
    if (R_FAILED(pmdmntGetApplicationProcessId(&pid))) pid = 0;
    if (first) {
        first = false;
        knownPid = pid;
        return;
    }
    if (pid == knownPid) return;
    knownPid = pid;
    if (!pid) return;
    const uint32_t floor = g_capture.markId();
    if (!floor) return;
    if (FILE* f = std::fopen(AppPath, "w")) {
        std::fprintf(f, "%llu %u\n", static_cast<unsigned long long>(pid), floor);
        std::fclose(f);
    }
    glass::log("glass: a game started (pid %llu): its display buffers are newer than nvmap id %u",
               static_cast<unsigned long long>(pid), floor);
}
#endif

// Новый найденный номер — в начало списка подсказок.
void remember(uint32_t id) {
    for (unsigned i = 0; i < g_hintCount; ++i)
        if (g_hints[i] == id) return;
    for (unsigned i = (g_hintCount < MaxHints ? g_hintCount : MaxHints - 1); i > 0; --i) g_hints[i] = g_hints[i - 1];
    g_hints[0] = id;
    if (g_hintCount < MaxHints) ++g_hintCount;
    if (FILE* f = std::fopen(HintsPath, "w")) {
        for (unsigned i = 0; i < g_hintCount; ++i) std::fprintf(f, "%u\n", g_hints[i]);
        std::fclose(f);
    }
}

void publish(const DirectFrame& f) {
    mutexLock(&g_mutex);
    g_frame = f;
    g_have = true;
    g_frameFoundTick = armGetSystemTick();
    mutexUnlock(&g_mutex);
}

// Счётчики взведённой копии с начала показа — в журнал.
void logStats(const char* when) {
    const DirectCapture::Stats s = g_capture.stats();
    if (!s.reads) return;
    const u64 reads = s.reads;
    glass::log("glass: armed copy %s: %u reads, latch requested %u%%, assembly ahead %u%%, armed before request %u, "
               "scene switched %u; address re-read failed: own window %u, scene window %u, armed %u, other buffer %u; "
               "moved to another found buffer %u",
               when, s.reads, unsigned(u64(s.requested) * 100 / reads), unsigned(u64(s.assemblyAhead) * 100 / reads),
               s.armedEarly, s.sceneSwitches, s.refreshOverlay, s.refreshScene, s.refreshArmed, s.refreshOther,
               s.refreshSwitch);
}

void logReleased(const char* why, unsigned n) {
    if (g_releaseLogs >= ReleaseLogs) return;
    ++g_releaseLogs;
    glass::log("glass: %u capture pins released (%s), pins open %u", n, why, g_capture.keptCount());
}

void run(void*) {
    unsigned misses = 0, statsLines = 0;
    u64 statsTick = armGetSystemTick();
    bool idleReleased = true;   // на старте закреплений нет
    bool active = true;         // подсказки на старте уже загружены (start)
    while (g_run.load(std::memory_order_acquire)) {
#if IS_OVERLAY_APPLET_DIRECTIVE
        watchApplication();
#endif
        // Оверлей спрятан или «Размытие GPU» выключено — регистры дисплея не читаем, буфер не ищем. Дольше IdleReleaseNs —
        // закрепления чужих буферов снять: спрятанный оверлей живёт и после выхода игры.
        const u64 sinceFrame = nsSince(g_frameTick.load(std::memory_order_acquire));
        if (!glass::enabled() || sinceFrame > IdleNs) {
            active = false;
            if (!idleReleased && (!glass::enabled() || sinceFrame > IdleReleaseNs)) {
                idleReleased = true;
                if (const unsigned n = g_capture.releaseAll()) logReleased("overlay hidden", n);
            }
            svcSleepThread(50'000'000);
            continue;
        }
        if (!active) {
            active = true;
            rearm();
        }
        idleReleased = false;
        DirectFrame frame;
        if (g_capture.acquire(frame)) {
            // Найденный буфер сцены — в журнал при первой находке и смене (поиск без подсказки идёт секундами: по журналу
            // видно, ждал ли оверлей буфер или кадр не брался по другой причине) и чем нашёлся.
            if (frame.id != g_loggedId && g_foundLogs < FoundLogs) {
                ++g_foundLogs;
                g_loggedId = frame.id;
                glass::log("glass: display buffer id %u (%u KB) found after %u misses (%s)", frame.id,
                           unsigned(frame.allocationBytes / 1024), misses, g_capture.foundBy());
            }
            misses = 0;
            publish(frame);
            remember(frame.id);
        } else if (++misses == 500) {
            const DirectCapture::Stats s = g_capture.stats();
            glass::log("glass: display buffer not found in 500 tries (no own window plane %u, no scene window %u so far)",
                       s.noOwnPlane, s.noScene);
        }
        // Буферы, которых нет на экране дольше UnseenNs, — закрепления снять: так память вышедшей игры возвращается, пока
        // оверлей на экране (HUD монитора остаётся и в меню HOME).
        if (const unsigned n = g_capture.releaseUnseen(UnseenNs)) logReleased("off screen for 3 s", n);
        if (statsLines < StatsLines && nsSince(statsTick) > StatsNs) {
            statsTick = armGetSystemTick();
            ++statsLines;
            logStats("so far");
        }
        for (u64 slept = 0; slept < PeriodNs && g_run.load(std::memory_order_acquire); slept += WatchNs) {
            svcSleepThread(WatchNs);
            g_capture.watch();
        }
    }
}

}  // namespace

bool start(uint32_t firstOwnId, uint32_t ownNvmapId, void* census, uint32_t overlayWidth, uint32_t overlayHeight) {
    if (g_started) return true;
    loadHints();
    if (!g_capture.initialize(firstOwnId, ownNvmapId, census, overlayWidth, overlayHeight, g_hints, g_hintCount)) {
        glass::log("glass: display capture unavailable");
        return false;
    }
    g_capture.rearm(g_hints, g_hintCount, appFloor());
    g_run.store(true, std::memory_order_release);
    // Оверлей вот-вот покажется: искать сразу, не дожидаясь первого кадра.
    g_frameTick.store(armGetSystemTick(), std::memory_order_release);
    g_shownTick.store(armGetSystemTick(), std::memory_order_release);
    // Ниже интерфейса: поиск буфера не должен отнимать у Tesla кадры.
    if (R_FAILED(threadCreate(&g_thread, run, nullptr, nullptr, 0x8000, 0x3c, -2)) || R_FAILED(threadStart(&g_thread))) {
        g_run.store(false, std::memory_order_release);
        g_capture.close();
        glass::log("glass: capture thread failed");
        return false;
    }
    g_started = true;
    return true;
}

void stop() {
    if (!g_started) return;
    g_run.store(false, std::memory_order_release);
    threadWaitForExit(&g_thread);
    threadClose(&g_thread);
    logStats("at exit");
    g_capture.close();
    g_started = false;
    mutexLock(&g_mutex);
    g_have = false;
    mutexUnlock(&g_mutex);
}

void frameShown() {
    const u64 now = armGetSystemTick();
    const u64 prev = g_frameTick.exchange(now, std::memory_order_acq_rel);
    if (!prev || armTicksToNs(now - prev) > IdleNs) g_shownTick.store(now, std::memory_order_release);
}

bool refresh(Frame& frame) {
    return g_started && g_capture.refreshAddress(frame);
}

uint32_t waitScanSafe(const Frame& frame) {
    return g_started ? g_capture.waitScanSafe(frame.scene.controller, frame.scene.index) : 0;
}

bool kept(uint32_t id) { return g_started && g_capture.isKept(id); }

unsigned keptCount() { return g_started ? g_capture.keptCount() : 0; }

bool latest(Frame& out) {
    mutexLock(&g_mutex);
    const bool have = g_have;
    const u64 found = g_frameFoundTick;
    if (have) out = g_frame;
    mutexUnlock(&g_mutex);
    if (!have) return false;
    // После повторного показа прежний кадр держится, пока поток не найдёт новый: буфер дисплея тот же или соседний.
    if (nsSince(found) > FreshNs && nsSince(g_shownTick.load(std::memory_order_acquire)) > FreshNs) return false;
    return true;
}

}  // namespace ryz::glass::backdrop
