// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Dimasick-git (RCU)
#pragma once
#include "glass_frame.hpp"
#include <cstddef>
#include <switch.h>

namespace ryz::glass {

// Буфер, который показывает дисплей. Регистры DC (только чтение) дают адрес окна сцены в адресном пространстве SMMU
// дисплея; у VIC то же пространство (проверка по MC), поэтому буфер nvmap, закреплённый в канале VIC, получает тот же
// адрес — по нему и ищется номер. Один поток владеет всеми закреплениями.
class DirectCapture {
public:
    // firstOwnId..latestOwnId — свои буферы (не трогать; верх поиска — последний), census — страница 0x1000 под
    // метку поиска, overlayWidth/Height — буфер слоя оверлея (его окно задаёт место панели на выводе),
    // hints — номера, найденные в прошлые разы (первыми).
    bool initialize(uint32_t firstOwnId, uint32_t latestOwnId, void* censusStorage, uint32_t overlayWidth,
                    uint32_t overlayHeight, const uint32_t* hints, unsigned hintCount);
    // Поток захвата, когда окно снова на экране (и при старте): подсказки — первыми с начала списка. Сначала номера,
    // чьи закрепления сняли (releaseUnseen/releaseAll), потом hints (glass_ids.txt: их пишут все окна). appFloor — номер
    // nvmap на запуске игры (glass_app.txt, пишет sys-quick; 0 — неизвестен): от него поиск идёт ещё и вверх.
    void rearm(const uint32_t* hints, unsigned hintCount, uint32_t appFloor);
    // Номер свежей метки nvmap (номера общие на всю систему и только растут) — 0, если не вышло. Только поток захвата.
    uint32_t markId();
    bool acquire(DirectFrame&);
    // Чем нашёлся последний буфер: «hint», «seen», «neighbor», «up», «down» — для журнала.
    const char* foundBy() const { return foundBy_; }
    // Из потока кадра: адрес готового кадра окна сцены прямо сейчас, если он в том же буфере nvmap. Читает только
    // регистры окна (без SMC) — дёшево, каждый кадр.
    bool refreshAddress(DirectFrame&) const;
    // Из потока захвата между полными чтениями: запрос защёлки и взведённый адрес окна сцены последнего кадра (без
    // SMC), чтобы не проглядеть кадр, отданный на показ.
    void watch() const;
    // Из потока кадра, перед чтением адреса и захватом: если до конца активной части кадра дисплея осталось меньше
    // запаса на захват (или идёт гашение), дождаться начала следующего кадра. Возвращает время ожидания в микросекундах
    // (0 — ждать не пришлось).
    uint32_t waitScanSafe(unsigned controller, unsigned index) const;
    // Закрепление держит память чужого процесса: пока оно есть, nvservices не снимает отображение буфера, и после
    // выхода игры её память не возвращается пулу приложений — pm не запускает следующую игру. Поток захвата снимает
    // закрепления буферов, которых нет на экране дольше olderThanNs (игра вышла, сменила свопчейн, сверху меню HOME), и
    // все сразу, когда оверлей спрятан. Возвращают, сколько снято.
    unsigned releaseUnseen(uint64_t olderThanNs);
    unsigned releaseAll();
    // Из любого потока: сколько буферов закреплено и закреплён ли этот (по опубликованному списку).
    unsigned keptCount() const;
    bool isKept(uint32_t id) const;
    void close();
    // Счётчики для журнала (см. committedAddress).
    struct Stats {
        uint32_t reads = 0, requested = 0, assemblyAhead = 0, armedEarly = 0, sceneSwitches = 0;
        // Чтение адреса в потоке кадра не прошло: своё окно или окно сцены уже не то, взведённый адрес не прочёлся,
        // кадр в другом буфере nvmap (его найдёт поток захвата).
        uint32_t refreshOverlay = 0, refreshScene = 0, refreshArmed = 0, refreshOther = 0;
        // Кадр перешёл к другому уже найденному буферу свопчейна (игра листает отдельные буферы nvmap).
        uint32_t refreshSwitch = 0;
        // Поток захвата: окна своего размера на месте слоя нет / окна сцены нет.
        uint32_t noOwnPlane = 0, noScene = 0;
    };
    Stats stats() const;

private:
    struct Pin {
        NvMap map{};
        uint32_t address = 0;
        uint64_t seenTick = 0;   // когда кадр сцены последний раз был в этом буфере (matchKept)
    };
    static constexpr unsigned MaxKept = 4;     // найденные буферы сцены (свопчейн игры — 2-3 буфера)
    Pin kept_[MaxKept]{};
    unsigned keptNext_ = 0;
    // Найденные буферы — для потока кадра (refreshAddress): на листании свопчейна он переходит к уже найденному соседу,
    // не дожидаясь потока захвата. Пишет поток захвата (publishKept), читают оба — под DcReadGuard.
    struct Found {
        uint32_t id = 0, base = 0, size = 0;
    };
    Found found_[MaxKept]{};
    void publishKept();
    // Уже проверенные буферы: их адрес у дисплея стабилен, пока их кто-то держит, — второй раз не закреплять
    // (закрепление большого незакреплённого пула — тяжёлая работа службы видеочипа, игра бы подтормаживала).
    struct Seen {
        uint32_t id = 0, address = 0, size = 0;
    };
    static constexpr unsigned SeenSlots = 1024;
    Seen seen_[SeenSlots]{};
    unsigned seenNext_ = 0;
    void noteSeen(uint32_t id, uint32_t address, uint32_t size);
    unsigned bigBudget_ = 0;                   // больших закреплений ещё можно в этом вызове
    static constexpr unsigned MaxHints = 12;
    uint32_t hints_[MaxHints]{};
    unsigned hintCount_ = 0, hintNext_ = 0;
    // Номера найденных буферов, чьи закрепления сняты (буфер ушёл с экрана, окно спрятано): при повторном показе — первые.
    static constexpr unsigned MaxRecent = 8;
    uint32_t recent_[MaxRecent]{};
    unsigned recentCount_ = 0;
    // Поиск вверх от номера nvmap на запуске игры: её буферы создаются в начале её жизни, а сверху над ними — тысячи
    // номеров окон и самой игры. upNext_ — следующий номер (0 — не ищем).
    uint32_t floor_ = 0, upNext_ = 0;
    const char* foundBy_ = "";
    uint32_t firstOwn_ = 0;
    DcWindow lastOverlay_{};                   // окно оверлея с прошлого чтения: на листании его адрес бывает 0
    bool haveOverlay_ = false;
    // Своё окно и сцена в журнал — при первом выборе и при смене (не больше OwnLogs раз за запуск).
    int loggedOwn_ = -1, loggedScene_ = -1;
    unsigned ownLogs_ = 0;
    // Окно своего размера не на месте своего слоя (соседнее) — в журнал не больше FarLogs раз за запуск.
    static constexpr unsigned FarLogs = 3;
    unsigned farLogs_ = 0;
    uint64_t needBytes_ = 0;                   // меньше этого буфер не может держать окно сцены
    volatile uint32_t* dc_[2]{};
    volatile uint32_t* clocks_ = nullptr;
    uint32_t vic_ = ~0u;
    uint32_t overlayWidth_ = 0, overlayHeight_ = 0;
    uint32_t nextId_ = 0, ceiling_ = 0, misses_ = 0;
    uint32_t lastMatch_ = 0, neighbor_ = 0;    // соседи последнего найденного номера — первыми
    bool ready_ = false;
    void* censusStorage_ = nullptr;
    // Окно сцены последнего найденного кадра — его смотрит watch().
    unsigned watchController_ = 0, watchIndex_ = 0;
    uint32_t watchSignature_ = 0;
    bool watchValid_ = false;
    // Готовый кадр окна по взведённой копии адреса (см. committedAddress). Оба потока читают под общим замком
    // (DcReadGuard), поэтому состояние общее.
    struct Track {
        uint64_t last = 0;                     // взведённый адрес прошлого взгляда
        uint32_t signature = 0;
        bool lastFreshIdle = false;            // прошлый взгляд: новый адрес и защёлка не запрошена
    };
    mutable Track track_[2][3]{};
    mutable Stats stats_{};
    // Взведённая копия не читается (не похожа на адрес или ни разу не совпала со сборкой) — адрес из сборки.
    mutable bool armOff_ = false, armLogged_ = false, armSeen_ = false, armMatched_ = false;
    mutable uint32_t armZero_ = 0, armMismatch_ = 0;
    // Счётчик развёртки не сошёлся с расчётом активной части кадра много раз подряд — захват ждёт только конца гашения.
    mutable bool scanModelBad_ = false;
    mutable uint32_t scanMisses_ = 0;
    // Окно сцены прошлого найденного кадра — для счёта смен (журнал).
    DcWindow lastScene_{};
    bool haveScene_ = false;
    unsigned sceneLogs_ = 0;
    // Своего окна или сцены нет столько чтений подряд — окна дисплея в журнал (не чаще WindowDumps раз за запуск): по ним
    // видно, собрала ли система слой оверлея вместе с другими (окна своего размера нет) и чем не подошла сцена.
    unsigned blindReads_ = 0, windowDumps_ = 0;
    bool asidLogged_ = false;
    void noteBlind(const char* why, unsigned controller, uint32_t sw, uint32_t sh, const DcWindow (&windows)[3],
                   char* dump, std::size_t size);

    void noteScene(const DcWindow&);

    uint64_t armedAddress(const volatile uint32_t* regs, unsigned buffer, uint64_t assembly) const;
    uint64_t committedAddress(unsigned controller, unsigned index, uint64_t armed, uint64_t assembly,
                              uint32_t signature, const volatile uint32_t* regs) const;
    bool readFrame(DirectFrame&);
    bool matchKept(DirectFrame&);
    // Номер проверен: не он (Miss), он (Found) или большой пул, а бюджет больших закреплений этого вызова исчерпан
    // (Later) — его проверит следующий вызов, первым.
    enum class Probe : uint8_t { Miss, Found, Later };
    Probe tryId(uint32_t id, DirectFrame&);
    void release(Pin&);
    // Снять закрепление найденного буфера и запомнить его: адрес — в проверенные, номер — в первые подсказки.
    void forget(Pin&);
};

}  // namespace ryz::glass
