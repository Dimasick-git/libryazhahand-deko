// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Dimasick-git (RCU)
// Буфер, который показывает дисплей. См. glass_capture.hpp.

#include "glass_capture.hpp"
#include "glass_present.hpp"

#include <atomic>
#include <cstdio>

// libglass/deko3d (dk_memblock.cpp): номер nvmap -> свой дескриптор, без запроса kind (на него служба отвечает BadValue).
extern "C" Result ryzNvMapLoadRemote(NvMap* m, uint32_t id);

namespace ryz::glass {

bool layerCenter(float& x, float& y);   // glass_present.cpp: середина своего слоя на экране, 0..1

namespace {

constexpr uint32_t MinBytes = 0x10000;
constexpr uint32_t MaxBytes = 0x40000000;   // пулы памяти игр бывают в сотни МБ: свопчейн лежит в них со смещением
constexpr uint32_t BigBytes = 0x4000000;    // больше — закреплять не чаще одного за вызов
constexpr uint32_t IovmmHeap = 0x40000000;
constexpr unsigned IdsPerCall = 32;
constexpr unsigned NeighborSpan = 16;       // соседние номера: буферы одного свопчейна создаются подряд
constexpr unsigned CeilingEvery = 240;      // раз в столько промахов — свежий верх поиска
// Поиск вверх от номера на запуске игры: начать чуть ниже (номер берётся в течение четверти секунды после запуска) и
// пройти не дальше стольких номеров — дальше только обход сверху.
constexpr uint32_t UpMargin = 64;
constexpr uint32_t UpSpan = 16384;
constexpr unsigned BlindDumpAfter = 120;    // чтений подряд без своего окна или сцены (~1–3 с) — окна дисплея в журнал
constexpr unsigned WindowDumps = 2;

Mutex g_dcReadMutex;

// Регистры контроллера дисплея стекло только читает. Переключать DC_CMD_STATE_ACCESS (READ_MUX, слово 0x40), чтобы
// читать активный банк вместо сборки, нельзя: бит общий с системным драйвером дисплея, и его чтение-правка-запись окна в
// тот миг, когда бит переключён нами, откатывает ждущее обновление окна — слой мигает. Готовый кадр берётся из взведённой
// копии адреса (committedAddress). Чтение двойное (сверяется повторным чтением), а оба наших потока читают по очереди —
// снимок одного окна не перемешивается.
class DcReadGuard {
public:
    DcReadGuard() { mutexLock(&g_dcReadMutex); }
    ~DcReadGuard() { mutexUnlock(&g_dcReadMutex); }
    DcReadGuard(const DcReadGuard&) = delete;
    DcReadGuard& operator=(const DcReadGuard&) = delete;
};

// Чтение регистра MC через exosphere (smcReadWriteRegister с маской 0 — только чтение).
bool readSmc(uintptr_t address, uint32_t& value) {
    SecmonArgs args{};
    args.X[0] = 0xF0000002;
    args.X[1] = address;
    svcCallSecureMonitor(&args);
    if (args.X[0]) return false;
    value = uint32_t(args.X[1]);
    return true;
}

bool sceneFormat(uint32_t f) { return f == 12 || f == 13 || f == 37 || f == 38; }

// Окно для сверки: тот же слой, пока не сменились режим, формат и размер источника.
uint32_t windowSignature(const DcWindow& w) { return w.options ^ (w.format << 8) ^ (w.srcX << 16) ^ w.srcY; }

// Взведённая копия не читается: столько взглядов подряд она не похожа на адрес при живом адресе сборки, или столько
// взглядов она ни разу не совпала со сборкой (сборка и взведённая расходятся лишь между записью адреса и его взводом).
constexpr uint32_t ArmZeroLimit = 32;
constexpr uint32_t ArmMatchLimit = 2400;
// Защёлка окна срабатывает на границе кадра, в вертикальном гашении: взведённый буфер сцены выходит на экран, прежний
// уходит обратно приложению, и в него сразу рисуют (на OLED слой HOME собирается в двух буферах). Адрес читается и
// захват уходит на видеочип не ближе этой доли активной части к её концу — захват успевает раньше, чем буфер отдадут.
constexpr uint32_t ScanGuardDivisor = 5;
// Запас и гашение вместе — около 4 мс; дольше счётчик развёртки не ждать.
constexpr uint64_t ScanWaitMaxNs = 6'000'000;
// Строка без гашения на столько строк за расчётной активной частью — ещё не расхождение (граница считается по-разному).
constexpr int32_t ScanSlackLines = 2;
// Столько расхождений подряд — расчёт активной части не про этот дисплей, ждать только конца гашения.
constexpr uint32_t ScanMissLimit = 16;
constexpr uint64_t ScanSleepMinNs = 100'000, ScanSleepMaxNs = 4'000'000;
// Своё окно и сцена — в журнал не больше стольких раз за запуск.
constexpr unsigned OwnLogs = 6;

}  // namespace

// Взведённая копия адреса окна: START_ADDR — слово buffer, его взведённая копия (START_ADDR_NS) — словом следом,
// buffer+1 (TRM 24.5.4: у регистров с тремя копиями взведённая лежит по адресу на единицу больше). READ_MUX её чтение не
// трогает. Старшие биты (START_ADDR_HI, buffer+13) — из сборки: между кадрами они не меняются. 0 — копию взвели посреди
// чтения или она не читается.
uint64_t DirectCapture::armedAddress(const volatile uint32_t* regs, unsigned buffer, uint64_t assembly) const {
    if (armOff_) return assembly;
    const uint32_t lo = regs[buffer + 1];
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (lo != regs[buffer + 1]) return 0;
    if (!lo || (lo & 0xf)) {   // не адрес буфера: START_ADDR кратен 16
        if (assembly && !armSeen_ && ++armZero_ >= ArmZeroLimit) {
            armOff_ = true;
            glass::log("glass: armed address copy is not an address (0x%x), window address from the assembly copy", lo);
            return assembly;
        }
        return 0;
    }
    armSeen_ = true;
    armZero_ = 0;
    if (!armMatched_) {
        if (lo == uint32_t(assembly)) {
            armMatched_ = true;
        } else if (++armMismatch_ >= ArmMatchLimit) {
            armOff_ = true;
            glass::log("glass: armed address copy never matched the assembly copy (0x%x vs 0x%llx), assembly copy used",
                       lo, (unsigned long long)assembly);
            return assembly;
        }
    }
    return (assembly & ~0xffffffffull) | lo;
}

// Кадр окна сцены — по взведённой копии адреса, без READ_MUX. У адреса буфера окна три копии (TRM 24.5.4): сборка,
// взведённая и активная. Драйвер дисплея пишет адрес, взводит его (WIN_x_UPDATE) и просит защёлку (WIN_x_ACT_REQ: слово
// 0x41, бит 1 + номер окна); на ближайшей границе кадра взведённое становится активным. Взведённый кадр всегда дорисован:
//  - защёлка запрошена — он выйдет на экран следующим и пробудет на нём кадр;
//  - не запрошена — он уже на экране и уйдёт с него на границе после следующей защёлки.
// Опасно не какой кадр брать, а когда: буфер, ушедший с экрана, отдают обратно, и в него сразу рисуют. Захват поэтому
// уходит на видеочип сразу после чтения адреса и не у самой границы кадра (waitScanSafe). Кадр с прошлого взгляда не
// держим: если защёлка проскочила между двумя взглядами, его уже отдали, и стекло мерцало бы. Счётчики — только для журнала.
uint64_t DirectCapture::committedAddress(unsigned controller, unsigned index, uint64_t armed, uint64_t assembly,
                                         uint32_t signature, const volatile uint32_t* regs) const {
    Track& t = track_[controller & 1][index % 3];
    if (t.signature != signature) {   // другой слой в этом окне: прежняя история к нему не относится
        t = Track{};
        t.signature = signature;
    }
    const bool requested = regs[0x41] & (1u << (1 + index % 3));
    const bool fresh = armed != t.last;
    if (requested && !fresh && t.lastFreshIdle) ++stats_.armedEarly;
    ++stats_.reads;
    if (requested) ++stats_.requested;
    if (assembly != armed) ++stats_.assemblyAhead;
    t.last = armed;
    t.lastFreshIdle = fresh && !requested;
    return armed;
}

DirectCapture::Stats DirectCapture::stats() const {
    DcReadGuard guard;
    return stats_;
}

bool DirectCapture::initialize(uint32_t firstOwnId, uint32_t latestOwnId, void* censusStorage, uint32_t overlayWidth,
                               uint32_t overlayHeight, const uint32_t* hints, unsigned hintCount) {
    if (ready_) return true;
    firstOwn_ = firstOwnId;
    hintCount_ = 0;
    for (unsigned i = 0; i < hintCount && hintCount_ < MaxHints; ++i)
        if (hints[i]) hints_[hintCount_++] = hints[i];
    dc_[0] = dc_[1] = nullptr;
    ceiling_ = nextId_ = latestOwnId;
    censusStorage_ = censusStorage;
    overlayWidth_ = overlayWidth;
    overlayHeight_ = overlayHeight;
    if (!ceiling_) return false;
    // Часы (CAR): регистры выключенного контроллера дисплея читать нельзя — шина встанет.
    u64 clockMapping = 0, clockBytes = 0;
    const Result clockResult = svcQueryMemoryMapping(&clockMapping, &clockBytes, 0x60006000, 0x1000);
    if (R_FAILED(clockResult) || !clockMapping || clockBytes < 0x14) {
        glass::log("glass: clock registers not mapped (rc 0x%x)", clockResult);
        return false;
    }
    clocks_ = reinterpret_cast<volatile uint32_t*>(clockMapping);
    uint32_t smmu = 0;
    if (!readSmc(0x70019284, smmu)) {
        glass::log("glass: memory controller not readable");
        return false;
    }
    for (unsigned i = 0; i < 2; ++i) {
        u64 mapped = 0, bytes = 0;
        const Result rc = svcQueryMemoryMapping(&mapped, &bytes, i ? 0x54240000 : 0x54200000, 0x40000);
        if (R_SUCCEEDED(rc) && mapped && bytes >= 0x4800) dc_[i] = reinterpret_cast<volatile uint32_t*>(mapped);
    }
    if (!dc_[0] && !dc_[1]) {
        glass::log("glass: display registers not mapped (ovlloader without the display MapRange?)");
        return false;
    }
    Result rc = nvOpen(&vic_, "/dev/nvhost-vic");
    if (R_SUCCEEDED(rc)) rc = nvioctlChannel_SetNvmapFd(vic_, nvMapGetFd());
    if (R_FAILED(rc)) {
        glass::log("glass: VIC channel failed (rc 0x%x)", rc);
        close();
        return false;
    }
    misses_ = 0;
    ready_ = true;
    glass::log("glass: DC scanout capture, registers read-only, frame from the armed address copy, captured away from "
               "the frame boundary");
    return true;
}

// Окна включённого контроллера: сцена — самое заднее полноэкранное окно с настоящим источником (заглушки 2x2,
// растянутые на весь экран, — не сцена), оверлей — окно с источником размера буфера оверлея.
bool DirectCapture::readFrame(DirectFrame& result) {
    uint32_t vicCfg = 0;
    if (!clocks_ || !readSmc(0x70019284, vicCfg) || !(vicCfg & 0x80000000)) return false;
    bool sawNoOwnPlane = false, sawNoScene = false;
    // Промахи — в счётчики (журнал «display buffer not found»), под замком чтения: его же берёт stats().
    struct MissCount {
        DirectCapture& c;
        bool& noOwn;
        bool& noScene;
        bool found = false;
        ~MissCount() {
            if (found || (!noOwn && !noScene)) return;
            DcReadGuard guard;
            if (noOwn) ++c.stats_.noOwnPlane;
            if (noScene) ++c.stats_.noScene;
        }
    } missCount{ *this, sawNoOwnPlane, sawNoScene };
    char dump[512];
    dump[0] = '\0';
    for (unsigned controller = 0; controller < 2; ++controller) {
        auto* regs = dc_[controller];
        // Выключенный по часам контроллер не трогать; проверка каждый раз — док и сон меняют выбор.
        if (!regs || !(clocks_[4] & (1u << (controller ? 26 : 27)))) continue;
        // Адреса окон сравнимы с адресами закреплений в VIC, только если у дисплея и VIC одно пространство SMMU.
        uint32_t dcCfg = 0;
        if (!readSmc(controller ? 0x70019244 : 0x70019240, dcCfg)) continue;
        if ((dcCfg & 0x800000ff) != (vicCfg & 0x800000ff)) {
            if (!asidLogged_) {   // так стекла с этого вывода не будет (док?) — в журнал один раз
                asidLogged_ = true;
                glass::log("glass: DC %u is in another SMMU address space than VIC (0x%x, VIC 0x%x): no glass from it",
                           controller, dcCfg, vicCfg);
            }
            continue;
        }
        DcReadGuard guard;
        if (!(regs[0x032] & 0x60)) continue;
        const uint32_t active = regs[0x409];
        const uint32_t sw = active & 0x1fff, sh = (active >> 16) & 0x1fff;
        if (sw < 320 || sh < 180 || sw > 4096 || sh > 4096) continue;
        DirectFrame frame;
        frame.displayWidth = sw;
        frame.displayHeight = sh;
        // Сначала все окна, потом выбор: у полноэкранного оверлея (HUD 1280x720) источник того же размера, что у кадра
        // игры, — своё окно тогда самое переднее из совпавших по размеру, а сцена — из остальных.
        DcWindow windows[3];
        bool sceneLike[3] = {}, overlayLike[3] = {};
        for (unsigned i = 0; i < 3; ++i) {
            const unsigned control = 0xb80 + i * 0x200, buffer = 0xbc0 + i * 0x200;
            const uint32_t options = regs[control];
            if (!(options & 0x40000000)) continue;
            DcWindow w;
            w.controller = controller;
            w.index = i;
            w.options = options;
            w.format = regs[control + 3];
            const uint32_t position = regs[control + 4], extent = regs[control + 5], pre = regs[control + 6];
            w.x = position & 0x1fff;
            w.y = (position >> 16) & 0x1fff;
            w.extentX = extent & 0x1fff;
            w.extentY = (extent >> 16) & 0x1fff;
            w.srcX = (pre & 0x7fff) / 4;
            w.srcY = (pre >> 16) & 0x1fff;
            w.pitch = regs[control + 10] & 0xffff;
            w.depth = regs[control + 0x16] & 255;
            const uint32_t kind = regs[buffer + 11];
            w.blockHeight = (kind & 3) == 2 ? ((kind >> 4) & 7) + 1 : 0;
            w.address = uint64_t(regs[buffer]) | (uint64_t(regs[buffer + 13]) << 32);
            w.originX = int32_t(regs[buffer + 6] / 4);
            w.originY = int32_t(regs[buffer + 8]);
            // Строка вывода идёт вдоль x буфера, а с scan column — вдоль y. Направления — по осям буфера: H — по x,
            // V — по y (HOME в портативе: scan column, H, начало 1279,0 — строка вывода идёт по y вниз, строки — по x
            // от правого края).
            const int32_t sx = (options & 1) ? -1 : 1, sy = (options & 4) ? -1 : 1;
            if (options & 16) {
                w.stepX[1] = sy;
                w.stepY[0] = sx;
            } else {
                w.stepX[0] = sx;
                w.stepY[1] = sy;
            }
            const bool compressed = regs[buffer + 0x2f] & 1;
            const bool swapped = regs[control + 1] != 0;
            std::atomic_thread_fence(std::memory_order_seq_cst);
            // Окно перепрограммировали посреди чтения — пропустить этот раз.
            if (options != regs[control] || pre != regs[control + 6]) continue;
            windows[i] = w;
            // Окно оверлея: источник — буфер слоя (в любом повороте). Адрес ему не нужен: на листании своих буферов он
            // бывает 0 — без этой проверки окно терялось через раз, и стекло прыгало на запасной поворот.
            const bool overlaySize = (w.srcX == overlayWidth_ && w.srcY == overlayHeight_) ||
                                     (w.srcX == overlayHeight_ && w.srcY == overlayWidth_);
            overlayLike[i] = overlaySize && (w.format == 12 || w.format == 13) && w.extentX && w.extentY;
            if (uint32_t(w.address) != regs[buffer]) continue;
            if (compressed || swapped || ((kind & 3) != 0 && (kind & 3) != 2) || !w.address) continue;
            if (!w.srcX || !w.srcY || !w.extentX || !w.extentY) continue;
            if (!sceneFormat(w.format) || w.srcX < 64 || w.srcY < 64) continue;
            if (w.extentX < sw * 3 / 4 || w.extentY < sh * 3 / 4) continue;
            const uint64_t armed = armedAddress(regs, buffer, w.address);
            if (!armed) continue;
            if (!armLogged_) {
                armLogged_ = true;
                glass::log("glass: scene window %c of DC %u: assembly 0x%llx, armed 0x%llx, latch request %u",
                           char('A' + i), controller, (unsigned long long)w.address, (unsigned long long)armed,
                           unsigned((regs[0x41] >> (1 + i)) & 1));
            }
            windows[i].address = committedAddress(controller, i, armed, w.address, windowSignature(w), regs);
            if (!windows[i].address) continue;
            sceneLike[i] = true;
        }
        // Своё окно — то из окон размера буфера оверлея, что стоит на месте своего слоя: оверлеев рядом бывает два
        // (слева и справа), и самое переднее бывало чужим — стекло размывало то, что под соседним окном. При равном
        // месте — самое переднее (меньше depth — ближе к зрителю; слои оверлеев выше всех): у слоя на весь экран
        // (режимы монитора, кадр 1280x720) место то же, что у кадра игры или меню HOME с источником того же размера, и
        // ничью выигрывало окно с меньшим номером — чаще кадр игры; своим окном считалась игра, сценой — сам слой, и
        // фон не находился. Места слоя нет — самое переднее.
        constexpr float PlaceTie = 1.0f / 64.0f;
        // Дальше этого от места своего слоя окно своего размера — чужое (окна слева и справа расходятся на 0,65).
        constexpr float PlaceNear = 0.3f;
        int overlay = -1;
        unsigned overlayCandidates = 0;
        float layerX = 0.5f, layerY = 0.5f, best = 0.0f;
        const bool byPlace = layerCenter(layerX, layerY);
        for (unsigned i = 0; i < 3; ++i) {
            if (!overlayLike[i]) continue;
            ++overlayCandidates;
            const DcWindow& w = windows[i];
            float score = float(w.depth);
            if (byPlace) {
                const float cx = (float(w.x) + float(w.extentX) * 0.5f) / float(sw);
                const float cy = (float(w.y) + float(w.extentY) * 0.5f) / float(sh);
                // Книжная панель портатива: альбомный x идёт вдоль её высоты снизу вверх, y — вдоль ширины.
                const float lx = sw >= sh ? cx : 1.0f - cy, ly = sw >= sh ? cy : cx;
                const float dx = lx - layerX, dy = ly - layerY;
                score = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
            }
            bool better = overlay < 0;
            if (!better) {
                const DcWindow& o = windows[overlay];
                better = byPlace ? (score < best - PlaceTie || (score <= best + PlaceTie && w.depth < o.depth))
                                 : score < best;
            }
            if (better) {
                overlay = int(i);
                best = score;
            }
        }
        // Окно своего размера не на месте своего слоя — соседнее: своё ещё не вышло на экран (первые кадры после
        // запуска) или спрятано, а сосед того же размера (Ryzhand слева, панель sys-quick или оверлей справа) на экране.
        // Принять его за своё — значит размыть то, что под соседом. Своё окно подождать с прежним размытием.
        if (overlay >= 0 && byPlace && best > PlaceNear) {
            if (farLogs_ < FarLogs) {
                ++farLogs_;
                const DcWindow& w = windows[overlay];
                glass::log("glass: window %c of DC %u (%ux%u at %u,%u) has the overlay's size, but stands %.2f away from "
                           "the overlay's layer (%.2f,%.2f): a neighbour's window, not taken",
                           char('A' + overlay), controller, w.extentX, w.extentY, w.x, w.y, double(best),
                           double(layerX), double(layerY));
            }
            overlay = -1;
        }
        if (overlay >= 0) {
            frame.overlay = windows[overlay];
            frame.overlayFound = true;
        }
        // With HOME + another system layer the compositor may flatten our own
        // layer into its output. Without a separate overlay plane that output
        // can contain us; feeding it back into glass creates rapid flickering.
        // Keep the last GPU blur until a separate overlay plane is visible again.
        if (overlay < 0) {
            sawNoOwnPlane = true;
            noteBlind("no own window", controller, sw, sh, windows, dump, sizeof(dump));
            continue;
        }
        // Сцена — самая задняя из остальных (больше depth — дальше от зрителя), при равенстве — больше площадь.
        int sceneIndex = -1;
        bool haveScene = false;
        for (unsigned i = 0; i < 3; ++i) {
            if (!sceneLike[i] || int(i) == overlay) continue;
            const DcWindow& w = windows[i];
            if (!haveScene || w.depth > frame.scene.depth ||
                (w.depth == frame.scene.depth && w.extentX * w.extentY > frame.scene.extentX * frame.scene.extentY)) {
                frame.scene = w;
                sceneIndex = int(i);
            }
            haveScene = true;
        }
        if (!haveScene) {
            sawNoScene = true;
            noteBlind("no scene window", controller, sw, sh, windows, dump, sizeof(dump));
        }
        if (haveScene && ownLogs_ < OwnLogs &&
            (loggedOwn_ != int(controller * 3 + overlay) || loggedScene_ != int(controller * 3 + sceneIndex))) {
            ++ownLogs_;
            loggedOwn_ = int(controller * 3 + overlay);
            loggedScene_ = int(controller * 3 + sceneIndex);
            const DcWindow& o = windows[overlay];
            glass::log("glass: own window %c of DC %u (%ux%u at %u,%u, depth %u, %u of the buffer size), scene window %c "
                       "(%ux%u, depth %u)",
                       char('A' + overlay), controller, o.extentX, o.extentY, o.x, o.y, o.depth, overlayCandidates,
                       char('A' + sceneIndex), frame.scene.srcX, frame.scene.srcY, frame.scene.depth);
        }
        if (haveScene) {
            // Окно оверлея не прочиталось в этот раз — прежнее: слой не двигается, пока оверлей на экране.
            if (frame.overlayFound) {
                lastOverlay_ = frame.overlay;
                haveOverlay_ = true;
            } else if (haveOverlay_ && lastOverlay_.controller == controller) {
                frame.overlay = lastOverlay_;
                frame.overlayFound = true;
            }
            result = frame;
            missCount.found = true;
            blindReads_ = 0;
            return true;
        }
    }
    if (dump[0]) glass::log("glass: %s", dump);   // вне замка чтения DC: запись журнала идёт долго
    return false;
}

void DirectCapture::noteBlind(const char* why, unsigned controller, uint32_t sw, uint32_t sh,
                              const DcWindow (&windows)[3], char* dump, std::size_t size) {
    if (dump[0] || windowDumps_ >= WindowDumps || ++blindReads_ < BlindDumpAfter) return;
    blindReads_ = 0;
    ++windowDumps_;
    int n = std::snprintf(dump, size, "%s for %u reads; DC %u %ux%u:", why, BlindDumpAfter, controller, sw, sh);
    for (unsigned i = 0; i < 3 && n > 0 && std::size_t(n) < size; ++i) {
        const DcWindow& w = windows[i];
        if (!w.options) {
            n += std::snprintf(dump + n, size - std::size_t(n), " %c off;", char('A' + i));
            continue;
        }
        n += std::snprintf(dump + n, size - std::size_t(n), " %c fmt %u src %ux%u ext %ux%u at %u,%u depth %u%s%s;",
                           char('A' + i), w.format, w.srcX, w.srcY, w.extentX, w.extentY, w.x, w.y, w.depth,
                           w.blockHeight ? " block" : " pitch", w.address ? "" : " no address");
    }
}

void DirectCapture::release(Pin& pin) {
    if (!pin.map.has_init) return;
    const nvioctl_command_buffer_map arg{ pin.map.handle, pin.address };
    nvioctlChannel_UnmapCommandBuffer(vic_, &arg, 1, false);
    nvMapClose(&pin.map);
    pin = {};
}

void DirectCapture::publishKept() {
    DcReadGuard guard;
    for (unsigned i = 0; i < MaxKept; ++i) {
        const Pin& k = kept_[i];
        found_[i] = k.map.has_init ? Found{ k.map.id, k.address, uint32_t(k.map.size) } : Found{};
    }
}

bool DirectCapture::matchKept(DirectFrame& frame) {
    const uint64_t address = frame.scene.address;
    for (auto& p : kept_) {
        if (!p.map.has_init || address < p.address || address - p.address >= p.map.size) continue;
        DirectFrame f = frame;
        f.id = p.map.id;
        f.allocationBytes = p.map.size;
        f.offset = uint32_t(address - p.address);
        f.base = p.address;
        if (!validDirectFrame(f)) continue;
        frame = f;
        p.seenTick = armGetSystemTick();
        return true;
    }
    return false;
}

unsigned DirectCapture::releaseUnseen(uint64_t olderThanNs) {
    const uint64_t now = armGetSystemTick();
    unsigned n = 0;
    for (auto& p : kept_) {
        if (!p.map.has_init || armTicksToNs(now - p.seenTick) < olderThanNs) continue;
        forget(p);
        ++n;
    }
    if (n) publishKept();
    return n;
}

unsigned DirectCapture::releaseAll() {
    unsigned n = 0;
    for (auto& p : kept_) {
        if (!p.map.has_init) continue;
        forget(p);
        ++n;
    }
    if (n) publishKept();
    return n;
}

// Проверенный буфер: адрес у дисплея стабилен, пока буфер кто-то показывает (окно кадра, свопчейн игры), — следующая
// проверка того же номера не нужна, пока адрес кадра не в нём; адрес в нём — закрепить его первым.
void DirectCapture::noteSeen(uint32_t id, uint32_t address, uint32_t size) {
    for (auto& s : seen_)
        if (s.id == id) {
            s.address = address;
            s.size = size;
            return;
        }
    seen_[seenNext_++ % SeenSlots] = { id, address, size };
}

// Закрепление снято (буфер дольше 3 с не на экране или окно спрятано), но буфер обычно жив: меню HOME держит свой пул с
// загрузки, игра — свопчейн. Номер уходит в проверенные и в первые подсказки: окно, снова показанное через несколько
// секунд (sys-quick, спрятанное меню, HUD монитора), находит буфер сразу, а не общим обходом сверху вниз — это секунды
// без стекла.
void DirectCapture::forget(Pin& p) {
    if (!p.map.has_init) return;
    const uint32_t id = p.map.id, address = p.address, size = uint32_t(p.map.size);
    release(p);
    noteSeen(id, address, size);
    unsigned keep = 0;
    uint32_t next[MaxRecent];
    next[keep++] = id;
    for (unsigned i = 0; i < recentCount_ && keep < MaxRecent; ++i)
        if (recent_[i] != id) next[keep++] = recent_[i];
    for (unsigned i = 0; i < keep; ++i) recent_[i] = next[i];
    recentCount_ = keep;
}

uint32_t DirectCapture::markId() {
    if (!censusStorage_) return 0;
    NvMap marker{};
    if (R_FAILED(nvMapCreate(&marker, censusStorage_, 0x1000, 0x1000, NvKind_Pitch, true))) return 0;
    const uint32_t id = nvMapGetId(&marker);
    nvMapClose(&marker);
    return id;
}

void DirectCapture::rearm(const uint32_t* hints, unsigned hintCount, uint32_t appFloor) {
    unsigned n = 0;
    auto add = [&](uint32_t id) {
        if (!id || n >= MaxHints) return;
        for (unsigned i = 0; i < n; ++i)
            if (hints_[i] == id) return;
        hints_[n++] = id;
    };
    for (unsigned i = 0; i < recentCount_; ++i) add(recent_[i]);
    for (unsigned i = 0; i < hintCount; ++i) add(hints[i]);
    hintCount_ = n;
    hintNext_ = 0;
    if (appFloor != floor_) {
        floor_ = appFloor;
        upNext_ = appFloor ? (appFloor > UpMargin ? appFloor - UpMargin : 1) : 0;
        if (appFloor) glass::log("glass: the game's display buffers are searched up from nvmap id %u too", appFloor);
    }
}

unsigned DirectCapture::keptCount() const {
    DcReadGuard guard;
    unsigned n = 0;
    for (const Found& f : found_)
        if (f.id) ++n;
    return n;
}

bool DirectCapture::isKept(uint32_t id) const {
    if (!id) return false;
    DcReadGuard guard;
    for (const Found& f : found_)
        if (f.id == id) return true;
    return false;
}

// Номер nvmap: открыть, закрепить в канале VIC, сравнить адрес. Совпал — закрепление остаётся (буфер свопчейна
// понадобится снова), иначе снимается сразу: чужие закрепления занимают адресное пространство дисплея.
DirectCapture::Probe DirectCapture::tryId(uint32_t id, DirectFrame& frame) {
    for (const auto& k : kept_)
        if (k.map.has_init && k.map.id == id) return Probe::Miss;
    const uint64_t address = frame.scene.address;
    for (const auto& s : seen_) {
        if (s.id != id) continue;
        if (address < s.address || address >= uint64_t(s.address) + s.size) return Probe::Miss;
        break;
    }
    Pin p;
    if (R_FAILED(ryzNvMapLoadRemote(&p.map, id))) return Probe::Miss;
    if (p.map.size < MinBytes || p.map.size > MaxBytes || p.map.size < needBytes_) {
        nvMapClose(&p.map);
        return Probe::Miss;
    }
    // Закрепляются только буферы обычной кучи (IOVMM), как у кадров vi и игр: когда закреплялось всё подряд от 64 КБ,
    // nvservices падала (2162-0002) посреди поиска при запущенном приложении. Куча не прочиталась — тоже не трогать.
    u32 heapMask = 0;
    if (R_FAILED(nvioctlNvmap_Param(nvMapGetFd(), p.map.handle, NvMapParam_Heap, &heapMask)) || heapMask != IovmmHeap) {
        nvMapClose(&p.map);
        return Probe::Miss;
    }
    if (p.map.size > BigBytes) {
        // В этот вызов уже закрепляли большой пул — этот номер первым в следующем вызове, а не после полного обхода
        // всех номеров: у игр свопчейн лежит в пулах по 300 МБ.
        if (!bigBudget_) {
            nvMapClose(&p.map);
            return Probe::Later;
        }
        --bigBudget_;
    }
    nvioctl_command_buffer_map args{ p.map.handle, ~0u };
    const Result rc = nvioctlChannel_MapCommandBuffer(vic_, &args, 1, false);
    if (R_FAILED(rc) || !args.iova || args.iova == ~0u) {
        nvMapClose(&p.map);
        return Probe::Miss;
    }
    p.address = args.iova;
    if (address >= p.address && address < uint64_t(p.address) + p.map.size) {
        auto& slot = kept_[keptNext_++ % MaxKept];
        release(slot);
        slot = p;
        publishKept();
        if (!matchKept(frame)) return Probe::Miss;
        lastMatch_ = id;
        neighbor_ = 1;
        return Probe::Found;
    }
    noteSeen(id, p.address, uint32_t(p.map.size));
    release(p);
    return Probe::Miss;
}

bool DirectCapture::acquire(DirectFrame& frame) {
    if (!ready_ || !readFrame(frame)) return false;
    noteScene(frame.scene);
    watchController_ = frame.scene.controller;
    watchIndex_ = frame.scene.index;
    watchSignature_ = windowSignature(frame.scene);
    watchValid_ = true;
    if (matchKept(frame)) {
        foundBy_ = "kept";
        misses_ = 0;
        return true;
    }
    bigBudget_ = 1;
    needBytes_ = windowBytes(frame.scene);
    // Уже проверенные буферы — первыми, если адрес кадра в одном из них: дисплей листает 2-3 буфера (или кадры одного
    // пула), а после снятия закреплений (окно спрятали, буфер ушёл с экрана) проверенный буфер — тот же. Смотрятся они
    // на каждом вызове: неизменный кадр меню HOME после повторного показа иначе шёл бы общим обходом.
    const uint64_t address = frame.scene.address;
    for (const auto& s : seen_) {
        if (!s.id || !s.size || address < s.address || address >= uint64_t(s.address) + s.size) continue;
        const Probe r = tryId(s.id, frame);
        if (r == Probe::Found) {
            foundBy_ = "seen";
            misses_ = 0;
            return true;
        }
        if (r == Probe::Later) return false;
    }
    if (++misses_ % CeilingEvery == 0) {
        // Свежий верх поиска: номер новой своей метки (номера nvmap общие на всю систему и только растут).
        const uint32_t id = markId();
        if (id > ceiling_) ceiling_ = id;
    }
    for (unsigned n = 0; n < IdsPerCall; ++n) {
        uint32_t id;
        // Сначала номера, найденные раньше (снятые закрепления этого окна и glass_ids.txt всех окон: HOME — один и тот же
        // пул с загрузки), потом соседи последнего найденного (+1, -1, +2, -2, ...), потом — через раз — вверх от номера
        // на запуске игры и общий обход сверху вниз по кругу.
        enum { Hint, Neighbor, Up, Down } source;
        if (hintNext_ < hintCount_) {
            id = hints_[hintNext_++];
            source = Hint;
        } else if (neighbor_ && neighbor_ <= NeighborSpan * 2) {
            const uint32_t k = (neighbor_ + 1) / 2;
            id = (neighbor_ & 1) ? lastMatch_ + k : (lastMatch_ > k ? lastMatch_ - k : 0);
            ++neighbor_;
            source = Neighbor;
            if (!id) continue;
        } else if (upNext_ && (n & 1) == 0 && upNext_ <= ceiling_ && upNext_ < floor_ + UpSpan) {
            id = upNext_++;
            source = Up;
            if (firstOwn_ && id >= firstOwn_ && id <= firstOwn_ + 64) continue;   // свои блоки
        } else {
            if (!nextId_ || nextId_ > ceiling_) nextId_ = ceiling_;
            id = nextId_--;
            source = Down;
            if (firstOwn_ && id >= firstOwn_ && id <= firstOwn_ + 64) continue;   // свои блоки
        }
        const Probe r = tryId(id, frame);
        if (r == Probe::Found) {
            foundBy_ = source == Hint ? "hint" : source == Neighbor ? "neighbor" : source == Up ? "up" : "down";
            misses_ = 0;
            return true;
        }
        if (r == Probe::Later) {
            // Большой пул, а бюджет вызова исчерпан: тот же номер — первым в следующем вызове.
            switch (source) {
                case Hint: --hintNext_; break;
                case Neighbor: --neighbor_; break;
                case Up: --upNext_; break;
                case Down: ++nextId_; break;
            }
            break;
        }
    }
    return false;
}

bool DirectCapture::refreshAddress(DirectFrame& f) const {
    if (!ready_ || !f.id || f.scene.controller > 1 || f.scene.index > 2) return false;
    auto* regs = dc_[f.scene.controller];
    if (!regs || !clocks_ || !(clocks_[4] & (1u << (f.scene.controller ? 26 : 27)))) return false;
    DcReadGuard guard;
    // A DC window index is not a persistent surface identity. HOME can reuse
    // that index for a different plane between capture-thread publications.
    // Validate the whole mapping before following even an unchanged address.
    if (!f.overlayFound || f.overlay.controller != f.scene.controller || f.overlay.index > 2) {
        ++stats_.refreshOverlay;
        return false;
    }
    if (!windowMappingMatches(f.scene, regs)) {
        ++stats_.refreshScene;
        return false;
    }
    if (!windowMappingMatches(f.overlay, regs)) {
        ++stats_.refreshOverlay;
        return false;
    }
    const unsigned buffer = 0xbc0 + f.scene.index * 0x200;
    const uint64_t assembly = uint64_t(regs[buffer]) | (uint64_t(regs[buffer + 13]) << 32);
    const uint64_t armed = armedAddress(regs, buffer, assembly);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (!armed) {
        ++stats_.refreshArmed;
        return false;
    }
    if (!windowMappingMatches(f.scene, regs)) {
        ++stats_.refreshScene;
        return false;
    }
    if (!windowMappingMatches(f.overlay, regs)) {
        ++stats_.refreshOverlay;
        return false;
    }
    const uint64_t address =
        committedAddress(f.scene.controller, f.scene.index, armed, assembly, windowSignature(f.scene), regs);
    if (!address) {
        ++stats_.refreshArmed;
        return false;
    }
    if (address == f.scene.address) return true;
    // Другой буфер nvmap (свопчейн игры из отдельных буферов, листается каждый кадр): уже найденный потоком захвата —
    // сразу к нему; ещё не найденный — кадр без живого фона, его найдёт поток.
    if (address < f.base || address - f.base >= f.allocationBytes) {
        for (const Found& b : found_) {
            if (!b.id || address < b.base || address - b.base >= b.size) continue;
            DirectFrame g = f;
            g.id = b.id;
            g.base = b.base;
            g.allocationBytes = b.size;
            g.offset = uint32_t(address - b.base);
            g.scene.address = address;
            if (!validDirectFrame(g)) break;
            f = g;
            ++stats_.refreshSwitch;
            return true;
        }
        ++stats_.refreshOther;
        return false;
    }
    DirectFrame g = f;
    g.offset = uint32_t(address - f.base);
    g.scene.address = address;
    if (!validDirectFrame(g)) return false;
    f = g;
    return true;
}

void DirectCapture::watch() const {
    if (!ready_ || !watchValid_ || watchController_ > 1 || watchIndex_ > 2) return;
    auto* regs = dc_[watchController_];
    if (!regs || !clocks_ || !(clocks_[4] & (1u << (watchController_ ? 26 : 27)))) return;
    DcReadGuard guard;
    if (!(regs[0x032] & 0x60)) return;
    const unsigned control = 0xb80 + watchIndex_ * 0x200, buffer = 0xbc0 + watchIndex_ * 0x200;
    DcWindow w;
    w.options = regs[control];
    if (!(w.options & 0x40000000)) return;
    w.format = regs[control + 3];
    const uint32_t pre = regs[control + 6];
    w.srcX = (pre & 0x7fff) / 4;
    w.srcY = (pre >> 16) & 0x1fff;
    if (windowSignature(w) != watchSignature_) return;   // в окне уже другой слой — его найдёт полное чтение
    const uint64_t assembly = uint64_t(regs[buffer]) | (uint64_t(regs[buffer + 13]) << 32);
    const uint64_t armed = armedAddress(regs, buffer, assembly);
    if (armed) committedAddress(watchController_, watchIndex_, armed, assembly, watchSignature_, regs);
}

// Счётчик развёртки — DC_DISP_DISPLAY_DBG_TIMING (слово 0x4f6, только чтение): V_COUNT (биты 12:0) — строка от опорной
// точки кадра, V_BLANK (бит 15) — вертикальное гашение. Активная часть начинается через V_REF_TO_SYNC + V_SYNC_WIDTH +
// V_BACK_PORCH строк (слова 0x406..0x408, биты 28:16; задний порог — дополнительный код) и длится V_DISP_ACTIVE (0x409);
// последняя строка кадра — конец активной части + V_FRONT_PORCH (0x40a) − V_REF_TO_SYNC. Защёлка уже запрошена —
// взведённый кадр выйдет на экран на ближайшей границе и пробудет на нём целый кадр: ждать незачем.
uint32_t DirectCapture::waitScanSafe(unsigned controller, unsigned index) const {
    if (!ready_ || controller > 1 || index > 2) return 0;
    auto* regs = dc_[controller];
    if (!regs || !clocks_ || !(clocks_[4] & (1u << (controller ? 26 : 27)))) return 0;
    if ((regs[0x032] & 0x60) != 0x20) return 0;   // не непрерывный вывод — счётчик сам не идёт
    if (regs[0x41] & (1u << (1 + index))) return 0;
    const int32_t refToSync = int32_t((regs[0x406] >> 16) & 0x1fff), syncWidth = int32_t((regs[0x407] >> 16) & 0x1fff);
    int32_t backPorch = int32_t((regs[0x408] >> 16) & 0x1fff);
    if (backPorch & 0x1000) backPorch -= 0x2000;
    const int32_t activeLines = int32_t((regs[0x409] >> 16) & 0x1fff), frontPorch = int32_t((regs[0x40a] >> 16) & 0x1fff);
    const int32_t activeStart = refToSync + syncWidth + backPorch, activeEnd = activeStart + activeLines;
    const int32_t totalLines = activeEnd + frontPorch - refToSync + 1;
    if (activeStart < 0 || activeLines < 16 || totalLines <= activeEnd) return 0;
    const int32_t guard = activeLines / int32_t(ScanGuardDivisor);
    const uint64_t lineNs = 16'666'667ull / uint64_t(totalLines);   // 60 Гц; у других частот сон лишь неточнее
    const uint64_t start = armGetSystemTick();
    bool waited = false;
    for (;;) {
        const uint32_t timing = regs[0x4f6];
        const int32_t line = int32_t(timing & 0x1fff);
        if (!(timing & 0x8000)) {
            if (line < activeStart - ScanSlackLines || line > activeEnd + ScanSlackLines) {
                if (++scanMisses_ >= ScanMissLimit && !scanModelBad_) {
                    scanModelBad_ = true;
                    glass::log("glass: scan line %d outside the active part %d..%d %u times, waiting only for the blank "
                               "to end", line, activeStart, activeEnd, scanMisses_);
                }
                break;
            }
            scanMisses_ = 0;
            if (scanModelBad_ || line + guard < activeEnd) break;
        }
        if (armTicksToNs(armGetSystemTick() - start) > ScanWaitMaxNs) break;
        // До начала следующей активной части — одним сном (и проверка).
        const int32_t remaining = line < activeStart ? activeStart - line : totalLines - line + activeStart;
        uint64_t sleepNs = uint64_t(remaining > 0 ? remaining : 1) * lineNs;
        if (sleepNs < ScanSleepMinNs) sleepNs = ScanSleepMinNs;
        if (sleepNs > ScanSleepMaxNs) sleepNs = ScanSleepMaxNs;
        svcSleepThread(sleepNs);
        waited = true;
    }
    return waited ? uint32_t(armTicksToNs(armGetSystemTick() - start) / 1000) : 0;
}

// Сцена сменила окно или слой в нём: счёт для журнала и первые смены подробно — фон, скачущий между двумя слоями, стекло
// показало бы их чередованием.
void DirectCapture::noteScene(const DcWindow& w) {
    const bool changed = haveScene_ && (w.controller != lastScene_.controller || w.index != lastScene_.index ||
                                        windowSignature(w) != windowSignature(lastScene_));
    if (changed) {
        {
            DcReadGuard guard;
            ++stats_.sceneSwitches;
        }
        // Другая сцена (игра <-> меню HOME, другое окно дисплея) — подсказки снова с начала: её буфер обычно среди них.
        hintNext_ = 0;
        if (sceneLogs_ < 6) {
            ++sceneLogs_;
            glass::log("glass: scene moved: window %c of DC %u (%ux%u, depth %u) -> window %c of DC %u (%ux%u, depth %u)",
                       char('A' + lastScene_.index), lastScene_.controller, lastScene_.srcX, lastScene_.srcY,
                       lastScene_.depth, char('A' + w.index), w.controller, w.srcX, w.srcY, w.depth);
        }
    }
    lastScene_ = w;
    haveScene_ = true;
}

void DirectCapture::close() {
    watchValid_ = false;
    if (vic_ != ~0u) {
        for (auto& p : kept_) release(p);
        nvClose(vic_);
        vic_ = ~0u;
    }
    keptNext_ = 0;
    publishKept();
    ready_ = false;
}

}  // namespace ryz::glass
