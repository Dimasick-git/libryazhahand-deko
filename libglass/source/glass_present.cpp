// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Dimasick-git (RCU)
// Стекло: вывод кадра Tesla через видеочип. См. glass_present.hpp.

#include "glass_present.hpp"
#include "glass_backdrop.hpp"
#include "glass_heap.hpp"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cstring>

#include <switch.h>
#include <deko3d.hpp>

#include <global_vars.hpp>
#include <log_flag.hpp>
#include <ini_funcs.hpp>

#include "glass_shaders.hpp"

// libglass/deko3d (dk_memblock.cpp): чужой буфер nvmap по номеру — только для чтения шейдером; номер своего блока.
extern "C" DkMemBlock ryzDkImportNvMapId(DkDevice device, uint32_t id);
extern "C" uint32_t ryzDkMemBlockId(DkMemBlock object);

// libryazha (tsl_utils): буфер слоя этого оверлея — его задаёт оверлей до tsl::loop (Status-Monitor — по режиму).
namespace ult {
extern u16 DefaultFramebufferWidth;
extern u16 DefaultFramebufferHeight;
}

extern "C" u32 __nx_nv_transfermem_size;
extern "C" u32 __nx_nv_service_type;
extern "C" void ryzAfterAppExit(void);   // glass_heap.cpp: прибавка сверх кучи — обратно системе, если запас пуст

namespace ryz::glass {
namespace {

constexpr char LogPath[] = "sdmc:/config/ryazhahand/glass.log";
constexpr char OffPath[] = "sdmc:/config/ryazhahand/glass_off.flag";
// Проверка A/B на консоли: стекло HUD монитора не идёт за кадрами игры — темп захвата как у панелей (5 раз в секунду).
constexpr char FollowOffPath[] = "sdmc:/config/ryazhahand/glass_follow_off.flag";
constexpr char EconomyPath[] = "sdmc:/config/ryazhahand/glass_economy.flag";
constexpr u32 TransferMemoryBytes = 0x300000;       // с 512 КБ канал видеочипа не создаётся (0x235C)
constexpr u32 CommandBytes = 0x10000;
// Проба до перехвата окна: ответ видеочипа приходит за доли миллисекунды, секунда — с большим запасом.
constexpr s64 ProbeWaitNs = 1'000'000'000;
// Кадр: перенос интерфейса — доли миллисекунды. Три кадра подряд без ответа (или ошибка очереди) — окно обратно libnx.
constexpr s64 FrameWaitNs = 100'000'000;
constexpr unsigned MaxStalls = 3;
// Окно видеочип перехватывает, только если подготовка была быстрой: вне группы Applet каждое изменение каналов
// видеочипа во время игры ждёт ~11 с — тогда оверлей остаётся на libnx. С ovlloader-апплетом подготовка — 0.05–0.1 с.
constexpr u64 TakeoverMaxPrepareMs = 2000;
constexpr unsigned SwapImages = 2;
// Стекло: фон темы под размытием рисуется с этой альфой (из 15), шейдер кладёт его поверх кадра игры тонировкой:
// фон виден, текст на нём читается.
constexpr u8 GlassBackgroundAlpha = 6;
constexpr float GlassSaturation = 1.3f;            // размытие гасит цвет — вернуть
constexpr float PanelGlassBrightness = 0.35f;      // стекло под подложками и таблицами — темнее, текст не просвечивает
// Стекло: образ захвата (четверть панели) и ступени вдвое меньше; размытие — вниз до последней и обратно (dual Kawase).
// Образ захвата — четверть кадра оверлея: тексель — участок 4x4 пикселей, захват усредняет в нём 4 точки буфера.
// Половина кадра давала проходам размытия вчетверо больше пикселей.
constexpr unsigned BaseShift = 2;
constexpr unsigned BlurLevels = 5;   // образы: захват и до 4 ступеней вниз; сила берёт первые levels
// Сила «Размытия GPU» (ключ glass_strength, ползунок в меню): ступеней Kawase и шаг выборки на ступени, в текселях
// источника. Радиус растёт примерно в 1,3 раза на отметку; 0 — выкл, 5 — по умолчанию (3 образа, шаг 1). Образ захвата
// вдвое меньше прежнего — ступеней на одну меньше при том же радиусе.
struct BlurStrength {
    u8 levels;
    float spread;
};
constexpr BlurStrength Strengths[] = {
    { 0, 0.0f },  { 1, 1.0f }, { 2, 0.85f }, { 2, 1.25f }, { 3, 0.85f },
    { 3, 1.0f },  { 3, 1.3f }, { 4, 0.85f }, { 4, 1.15f },
};
constexpr u8 StrengthCount = sizeof(Strengths) / sizeof(Strengths[0]);
constexpr u8 DefaultStrength = 5;
// Первый кадр: оверлей не показывается без стекла. Подготовка видеочипа — 0.05–0.1 с, буфер дисплея по подсказке —
// миллисекунды; дольше этих сроков первый кадр не ждёт.
constexpr u64 HoldPrepareNs = 700'000'000;
constexpr u64 HoldBackdropNs = 150'000'000;
constexpr u32 UniformBytes = DK_UNIFORM_BUF_ALIGNMENT;
constexpr u32 PresentUniformBytes = UniformBytes;   // композит: стекло (shaders/present.frag, Params)
constexpr u32 CaptureCommandBytes = 0x4000;         // список захвата фона — одна отрисовка, пишется при смене буфера
constexpr u32 RegionCommandBytes = 0x2000;          // списки композита в области стекла — по одному на образ свопчейна

u64 g_t0 = 0;
u64 g_prepareMs = 0;
u32 g_firstPrepareWaitMs = 0;    // первый кадр процесса ждал подготовку видеочипа, мс (журнал окон)
u32 g_firstBackdropWaitMs = 0;   // первый кадр через видеочип ждал буфер дисплея, мс
u32 g_defaultTransferMemory = 0;
std::atomic<bool> g_enabled{true};   // переключатель «Размытие GPU»: выключено на лету — кадры без стекла
std::atomic<u8> g_strength{DefaultStrength};   // сила при включённом стекле, 1..8 (0 — это g_enabled = false)
float g_layerRect[4] = { 0.0f, 0.0f, 1.0f / 1280.0f, 1.0f / 720.0f };
Mutex g_logMutex;

u64 nowMs() { return armTicksToNs(armGetSystemTick() - g_t0) / 1'000'000; }

u32 alignUp(u32 v, u32 a) { return (v + a - 1) & ~(a - 1); }

// Образы стекла: захват — четверть буфера оверлея, дальше ступени вдвое меньше.
std::size_t blurBytesFor(u32 width, u32 height) {
    return std::size_t(width >> BaseShift) * (height >> BaseShift) * 4 * 4 / 3 + 0x40000;
}

// Сколько памяти видеочипу нужно под буфер оверлея width x height: transfer memory, буфер интерфейса RGBA4, два образа
// свопчейна RGBA8, стекло и мелочь (очередь, команды, код, дескрипторы). Панель 448x720 — ~7.7 МБ, полноэкранный
// HUD 1280x720 — ~15 МБ. Не хватит — deko3d на нехватке памяти роняет процесс.
std::size_t gpuBytesFor(u32 width, u32 height) {
    const std::size_t ui = std::size_t(alignUp(width * 2, 64)) * alignUp(height, 128);
    const std::size_t swap = std::size_t(alignUp(width * 4, 64)) * alignUp(height, 128) * SwapImages;
    return TransferMemoryBytes + ui + swap + blurBytesFor(width, height) + 0x100000;
}

// Объекты deko3d и вся их память — из запаса видеочипа (glass_heap.hpp), не из кучи оверлея.
DkResult arenaAlloc(void*, size_t alignment, size_t size, void** out) {
    *out = heap::alloc(size, alignment);
    return *out ? DkResult_Success : DkResult_OutOfMemory;
}

void arenaFree(void*, void* mem) { heap::release(mem); }

// Параметры композита (shaders/present.frag, Params).
struct Params {
    float panel[4];
    float misc[4];
    float glass[4];
};
static_assert(sizeof(Params) <= PresentUniformBytes, "Params не влезает в блок композита");

// Область стекла этого кадра — пиксели кадра оверлея (x0, y0, x1, y1): ставит ryzGlassSetRegion между ryzGpuBegin и
// ryzGpuEnd (HUD монитора — рамка HUD); не поставили — весь кадр. Захват и ступени размытия считаются только в ней.
s32 g_region[4] = {};
bool g_regionSet = false;
constexpr s32 RegionPad = 8;      // запас вокруг области в пикселях кадра (композит берёт соседей линейно)
constexpr s32 RegionAlign = 16;   // область выравнивается наружу: HUD не дрожит — список захвата не переписывается
constexpr s32 LevelMargin = 6;    // запас на каждой ступени размытия: проходы читают соседей на ширину размытия
// Композит в области: запас вокруг рамки HUD шире, чем у захвата, — под свечение текста и сглаженные края рамки.
constexpr s32 CompositePad = 24;
// Захват фона — каждый новый кадр сцены, до частоты экрана: размытие идёт вровень с игрой и меню HOME. Тот же кадр
// сцены заново не захватывается. Экономия (glass_economy.flag) — для тяжёлых игр, где каждый захват отнимает у игры
// время видеочипа: без игры — до ~30 захватов в секунду, в игре — 10, пока оверлеем пользуются, и 5 без ввода дольше 2 с
// и в режимах монитора без своей рамки; между захватами — прошлое размытие, окно в игре без ввода — ~20 кадров в
// секунду (tesla.hpp). HUD монитора со своей рамкой идёт за кадрами игры и в экономии (ryzGlassFollowFrame).
constexpr u64 CaptureMinIntervalNs = 33'000'000;
constexpr u64 GameCaptureIntervalNs = 100'000'000;
constexpr u64 GameIdleCaptureIntervalNs = 200'000'000;
std::atomic<bool> g_inGame{false};   // темп от главного цикла Tesla (ryzGlassSetPace)
std::atomic<bool> g_active{true};
std::atomic<bool> g_plain{false};    // кадры без фона игры (ryzGlassSetPlain)
std::atomic<bool> g_follow{false};   // режим монитора (ryzGlassSetFollow); за игрой — только кадры с рамкой HUD
bool g_followOff = false;            // glass_follow_off.flag при запуске
bool g_economy = false;              // glass_economy.flag при запуске
// Кадр рисовал только в области стекла (ryzGlassSetOutsideClear): за ней интерфейс прозрачен. Сбрасывает ryzGpuBegin.
bool g_outsideClear = false;

u64 captureIntervalNs(bool followGame) {
    if (followGame || !g_economy) return 0;   // каждый новый кадр сцены; тот же кадр не захватывается и так
    if (!g_inGame.load(std::memory_order_relaxed)) return CaptureMinIntervalNs;
    return g_active.load(std::memory_order_relaxed) ? GameCaptureIntervalNs : GameIdleCaptureIntervalNs;
}

// Метки времени видеочипа (16 байт: значение, время в нс): начало и конец захвата, начало и конец композита по образу
// свопчейна.
constexpr u32 ReportCaptureStart = 0, ReportCaptureEnd = 16, ReportPresentBase = 32;

// Параметры захвата фона (shaders/capture.frag, Params).
struct CaptureParams {
    float rowX[4];
    float rowY[4];
    s32 region[4];
    u32 surface[4];
    u32 kind[4];
};

struct State {
    bool configured = false;
    dk::Device device;
    dk::Queue queue;
    dk::MemBlock uiMem, swapMem, cmdMem, codeMem, descMem, backdropMem, paramMem, captureMem, captureParamMem, blurParamMem;
    dk::Shader vert, frag, srcFrag, downFrag, upFrag;
    dk::CmdBuf cmd, captureCmd;
    dk::Image uiImage;
    dk::Image blurImages[BlurLevels];   // 0 — захват и итог размытия, дальше ступени вдвое меньше
    u32 blurW[BlurLevels] = {}, blurH[BlurLevels] = {};
    dk::Image swapImages[SwapImages];
    dk::Swapchain swapchain;
    DkCmdList lists[SwapImages] = {};
    dk::Fence done;
    bool inFlight = false;
    bool lost = false;
    unsigned stalls = 0;
    u32 uiBytes = 0;
    unsigned frames = 0;
    // Фон: кадр дисплея этого кадра оверлея, импорт его буфера и список захвата под этот буфер.
    backdrop::Frame frame{};
    bool haveFrame = false;
    bool cachedBlur = false;
    bool captureThisFrame = false;
    bool capturePaused = false;
    bool blurOn = false;   // «Размытие GPU» на этот кадр: решает ryzGpuBegin, ryzGpuEnd следует ему
    unsigned captureChanges = 0;
    unsigned liveFrames = 0, keptFrames = 0;   // кадры с живым фоном и с прежним размытием — для журнала
    // Кадры без живого фона по причинам (журнал): нет найденного кадра, адрес не перечитался в начале кадра, буфер не
    // импортировался, адрес не перечитался перед захватом в конце кадра.
    unsigned missNoFrame = 0, missRefresh = 0, missSource = 0, missEnd = 0;
    unsigned scanWaits = 0, scanWaitMaxUs = 0; // кадры, где захват ждал начала кадра дисплея, и самое долгое ожидание
    // Импортированные буферы дисплея по номеру nvmap: свопчейн игры — 2-3 отдельных буфера, листается каждый кадр, и
    // импорт на каждой смене стоил бы кадра. source — активный (из sources), под него записан captureList.
    static constexpr unsigned MaxSources = 4;
    struct Source {
        u32 id = 0;
        DkMemBlock block = nullptr;
    } sources[MaxSources];
    unsigned sourceNext = 0;
    DkMemBlock source = nullptr;
    u32 sourceId = 0;
    DkCmdList captureList = 0;
    u8 recordedStrength = 0;   // под какую силу записан список захвата
    s32 recordedRegion[4] = {};   // под какую область (пиксели кадра) записан список захвата
    // Прошлый захват: буфер, адрес кадра сцены, сила и область — тот же кадр сцены не захватывается заново.
    bool capturedValid = false;
    u32 capturedId = 0;
    u64 capturedAddress = 0;
    u8 capturedStrength = 0;
    s32 capturedRegion[4] = {};
    unsigned unchangedFrames = 0;   // кадры, где захват не понадобился (журнал)
    u64 lastCaptureTick = 0;        // когда ушёл прошлый захват
    unsigned throttledFrames = 0;   // кадры с прошлым размытием из-за частоты захвата (журнал)
    // Замер видеочипа (журнал): метки времени прошлого кадра, сумма и наибольшее время композита и захвата.
    dk::MemBlock reportMem;
    int lastSlot = -1;          // образ свопчейна прошлого кадра
    bool lastCaptured = false;  // прошлый кадр отправил захват
    u64 presentSumNs = 0, presentMaxNs = 0, captureSumNs = 0, captureMaxNs = 0;
    unsigned presentTimed = 0, captureTimed = 0, captures = 0;
    u64 firstFrameTick = 0;
    void* census = nullptr;
    // Композит только в области стекла (HUD монитора): за ней интерфейс прозрачен, и в образе свопчейна там уже пусто —
    // видеочип не перекрашивает весь кадр 1280x720 ради панели в его углу. Списки — свои, под область; образ свопчейна
    // пуст вне slotRegion, если прошлый композит в него был по всему кадру при той же области (slotClean).
    dk::MemBlock regionCmdMem;
    dk::CmdBuf regionCmd;
    DkCmdList regionLists[SwapImages] = {};
    bool regionListsValid = false;
    s32 regionListsFor[4] = {};
    bool slotClean[SwapImages] = {};
    s32 slotRegion[SwapImages][4] = {};
    bool lastRegion = false;            // прошлый композит — только в области (замер)
    u64 regionSumNs = 0;
    unsigned regionTimed = 0;
    // Последний кадр интерфейса: рисовал только в области (композит в ней) и где она; нарисован под стекло (фон темы
    // полупрозрачный). По ним — кадры стекла между кадрами интерфейса.
    bool uiRegionOn = false;
    s32 uiRegion[4] = {};
    bool uiGlass = false;
    // Кадры стекла (ryzGlassFollowFrame): новый кадр игры — его захват и композит прежнего интерфейса. followBusy —
    // развёртки, где видеочип ещё не закончил прошлый кадр (журнал).
    unsigned followFrames = 0, followBusy = 0;
} g;

// Подготовка видеочипа — в фоне, оверлей в это время работает через libnx. Окно фон не трогает — его отдаёт
// Renderer между кадрами (ryzGpuAttach).
struct InitJob {
    Thread thread{};
    bool started = false, joined = false;
    u32 width = 0, height = 0;
    std::atomic<int> result{0};   // 0 — идёт, 1 — готово, -1 — отказ
    bool attached = false, failed = false;
    u64 startTick = 0;
} g_job;

void destroy() {
    backdrop::stop();
    g.haveFrame = g.cachedBlur = g.captureThisFrame = false;
    for (auto& l : g.lists) l = 0;
    g.captureList = 0;
    for (auto& l : g.regionLists) l = 0;
    g.regionListsValid = false;
    if (g.swapchain) g.swapchain.destroy();
    if (g.regionCmd) g.regionCmd.destroy();
    if (g.captureCmd) g.captureCmd.destroy();
    if (g.cmd) g.cmd.destroy();
    if (g.queue) g.queue.destroy();   // ожидание внутри ограничено (libglass/deko3d: Queue::~Queue)
    for (auto& s : g.sources) {
        if (s.block) dkMemBlockDestroy(s.block);
        s = {};
    }
    g.sourceNext = 0;
    g.source = nullptr;
    g.sourceId = 0;
    if (g.census) {
        heap::release(g.census);
        g.census = nullptr;
    }
    if (g.cmdMem) g.cmdMem.destroy();
    if (g.regionCmdMem) g.regionCmdMem.destroy();
    if (g.reportMem) g.reportMem.destroy();
    if (g.captureMem) g.captureMem.destroy();
    if (g.descMem) g.descMem.destroy();
    if (g.paramMem) g.paramMem.destroy();
    if (g.captureParamMem) g.captureParamMem.destroy();
    if (g.blurParamMem) g.blurParamMem.destroy();
    if (g.backdropMem) g.backdropMem.destroy();
    if (g.codeMem) g.codeMem.destroy();
    if (g.swapMem) g.swapMem.destroy();
    if (g.uiMem) g.uiMem.destroy();
    if (g.device) g.device.destroy();
}

// Проба до перехвата окна: видеочип выполняет команды этого процесса (list пустой) и рисует ими (list — кадр в
// образ свопчейна, без вывода). Не ответил — окно остаётся у libnx.
bool probe(const char* what, DkCmdList list) {
    if (list) g.queue.submitCommands(list);
    // flush, acquireImage и presentImage очереди в состоянии ошибки deko3d не возвращает, а роняет процесс
    // (diagAbort 2359-0001, падал загрузчик оверлеев) — до них проверять самим.
    if (g.queue.isInErrorState()) {
        log("probe %s: queue in error state", what);
        return false;
    }
    dk::Fence fence;
    g.queue.signalFence(fence, true);
    g.queue.flush();
    const DkResult r = fence.wait(ProbeWaitNs);
    const bool error = g.queue.isInErrorState();
    if (r != DkResult_Success || error) log("probe %s: %s", what, error ? "queue in error state" : "no answer");
    return r == DkResult_Success && !error;
}

// Список композита в образ свопчейна slot: свежий интерфейс и фон -> полноэкранный треугольник; видеочип красит только
// пиксели в прямоугольнике (x, y, w, h). Есть ли фон — в параметрах, их процессор пишет перед кадром.
DkCmdList recordComposite(dk::CmdBuf& cmd, unsigned slot, u32 width, u32 height, u32 x, u32 y, u32 w, u32 h) {
    const DkGpuAddr descAddr = g.descMem.getGpuAddr();
    const dk::ImageView target{g.swapImages[slot]};
    // Процессор писал в буфер интерфейса, видеочип — в фон: дождаться захвата и сбросить кэш текстур.
    cmd.barrier(DkBarrier_Fragments, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
    cmd.reportCounter(DkCounter_TimestampPipelineTop, g.reportMem.getGpuAddr() + ReportPresentBase + slot * 32);
    cmd.bindRenderTargets(&target);
    cmd.setViewports(0, { { 0.0f, 0.0f, float(width), float(height), 0.0f, 1.0f } });
    cmd.setScissors(0, { { x, y, w, h } });
    cmd.bindShaders(DkStageFlag_GraphicsMask, { &g.vert, &g.frag });
    cmd.bindImageDescriptorSet(descAddr, 1 + BlurLevels);
    cmd.bindSamplerDescriptorSet(descAddr + 0x100, 2);
    cmd.bindTextures(DkStage_Fragment, 0, { dkMakeTextureHandle(0, 0), dkMakeTextureHandle(1, 1) });
    cmd.bindUniformBuffer(DkStage_Fragment, 0, g.paramMem.getGpuAddr(), PresentUniformBytes);
    cmd.bindRasterizerState(dk::RasterizerState{}.setCullMode(DkFace_None));
    cmd.bindColorState(dk::ColorState{});
    cmd.bindColorWriteState(dk::ColorWriteState{});
    cmd.bindDepthStencilState(dk::DepthStencilState{}.setDepthTestEnable(false));
    cmd.draw(DkPrimitive_Triangles, 3, 1, 0, 0);
    cmd.reportCounter(DkCounter_Timestamp, g.reportMem.getGpuAddr() + ReportPresentBase + slot * 32 + 16);
    return cmd.finishList();
}

bool prepare(u32 width, u32 height) {
    // nvdrv, nvmap, fence и канал видеочипа поднимает сам deko3d (Device::initialize).
    g.device = dk::DeviceMaker{}.setCbAlloc(arenaAlloc).setCbFree(arenaFree).create();
    if (!g.device) return false;

    // Буфер интерфейса: та же блочная раскладка, что у кадра libnx (блок 16 GOB) — Tesla рисует в него как прежде.
    dk::ImageLayout uiLayout;
    dk::ImageLayoutMaker{g.device}
        .setFlags(DkImageFlags_CustomTileSize)
        .setFormat(DkImageFormat_RGBA4_Unorm)
        .setDimensions(width, height)
        .setTileSize(DkTileSize_SixteenGobs)
        .initialize(uiLayout);
    const u32 expected = alignUp(width * 2, 64) * alignUp(height, 128);
    if (uiLayout.getSize() != expected) {
        log("ui layout %llu bytes, tesla %u: frames via libnx", (unsigned long long)uiLayout.getSize(), expected);
        return false;
    }
    g.uiBytes = expected;
    // Хватит ли запаса: deko3d на нехватке памяти не возвращает ошибку, а роняет процесс.
    const std::size_t need = gpuBytesFor(width, height) - TransferMemoryBytes;
    if (need > heap::available()) {
        log("GPU memory: %u KiB free, %ux%u needs %u KiB: frames via libnx", unsigned(heap::available() >> 10), width,
            height, unsigned(need >> 10));
        return false;
    }

    dk::ImageLayout swapLayout;
    dk::ImageLayoutMaker{g.device}
        .setFlags(DkImageFlags_UsagePresent | DkImageFlags_UsageRender)
        .setFormat(DkImageFormat_RGBA8_Unorm)
        .setDimensions(width, height)
        .initialize(swapLayout);
    const u32 swapBytes = alignUp(swapLayout.getSize(), swapLayout.getAlignment());

    g.uiMem = dk::MemBlockMaker{g.device, alignUp(g.uiBytes, DK_MEMBLOCK_ALIGNMENT)}
        .setFlags(DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image)
        .create();
    g.swapMem = dk::MemBlockMaker{g.device, alignUp(swapBytes * SwapImages, DK_MEMBLOCK_ALIGNMENT)}
        .setFlags(DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image)
        .create();
    g.cmdMem = dk::MemBlockMaker{g.device, CommandBytes}
        .setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)
        .create();
    if (!g.uiMem || !g.swapMem || !g.cmdMem || !g.uiMem.getCpuAddr()) return false;
    std::memset(g.uiMem.getCpuAddr(), 0, g.uiBytes);
    g.uiMem.flushCpuCache(0, g.uiBytes);

    g.uiImage.initialize(uiLayout, g.uiMem, 0);
    for (unsigned i = 0; i < SwapImages; ++i) g.swapImages[i].initialize(swapLayout, g.swapMem, i * swapBytes);

    g.queue = dk::QueueMaker{g.device}
        .setFlags(DkQueueFlags_Graphics | DkQueueFlags_LowPrio | DkQueueFlags_DisableZcull)
        .create();
    if (!g.queue) return false;

    // Шейдеры: код — в своём блоке (выравнивание 0x100, последние 0x400 байт блока не используются).
    const u32 fragOffset = alignUp(glass_present_vert_dksh_size, DK_SHADER_CODE_ALIGNMENT);
    const u32 srcOffset = alignUp(fragOffset + glass_present_frag_dksh_size, DK_SHADER_CODE_ALIGNMENT);
    const u32 downOffset = alignUp(srcOffset + glass_capture_frag_dksh_size, DK_SHADER_CODE_ALIGNMENT);
    const u32 upOffset = alignUp(downOffset + glass_blur_down_frag_dksh_size, DK_SHADER_CODE_ALIGNMENT);
    const u32 codeBytes = alignUp(upOffset + glass_blur_up_frag_dksh_size + DK_SHADER_CODE_UNUSABLE_SIZE, DK_MEMBLOCK_ALIGNMENT);
    g.codeMem = dk::MemBlockMaker{g.device, codeBytes}
        .setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code)
        .create();
    if (!g.codeMem) return false;
    auto* code = static_cast<u8*>(g.codeMem.getCpuAddr());
    std::memcpy(code, glass_present_vert_dksh, glass_present_vert_dksh_size);
    std::memcpy(code + fragOffset, glass_present_frag_dksh, glass_present_frag_dksh_size);
    std::memcpy(code + srcOffset, glass_capture_frag_dksh, glass_capture_frag_dksh_size);
    std::memcpy(code + downOffset, glass_blur_down_frag_dksh, glass_blur_down_frag_dksh_size);
    std::memcpy(code + upOffset, glass_blur_up_frag_dksh, glass_blur_up_frag_dksh_size);
    dk::ShaderMaker{g.codeMem, 0}.initialize(g.vert);
    dk::ShaderMaker{g.codeMem, fragOffset}.initialize(g.frag);
    dk::ShaderMaker{g.codeMem, srcOffset}.initialize(g.srcFrag);
    dk::ShaderMaker{g.codeMem, downOffset}.initialize(g.downFrag);
    dk::ShaderMaker{g.codeMem, upOffset}.initialize(g.upFrag);
    if (!g.vert.isValid() || !g.frag.isValid() || !g.srcFrag.isValid() || !g.downFrag.isValid() || !g.upFrag.isValid())
        return false;

    // Фон под стекло: образ в половину панели RGBA8 — его рисует видеочип из буфера дисплея (список захвата) и там же
    // размывает ступенями; композит читает итог с линейной фильтрацией. Параметры композита и захвата — некэшируемые
    // блоки, процессор пишет их перед кадром.
    dk::ImageLayout blurLayouts[BlurLevels];
    u32 blurOffsets[BlurLevels] = {}, blurBytes = 0;
    for (unsigned i = 0; i < BlurLevels; ++i) {
        g.blurW[i] = ((width >> BaseShift) + (1u << i) - 1) >> i;
        g.blurH[i] = ((height >> BaseShift) + (1u << i) - 1) >> i;
        dk::ImageLayoutMaker{g.device}
            .setFlags(DkImageFlags_UsageRender)
            .setFormat(DkImageFormat_RGBA8_Unorm)
            .setDimensions(g.blurW[i], g.blurH[i])
            .initialize(blurLayouts[i]);
        blurBytes = alignUp(blurBytes, u32(blurLayouts[i].getAlignment()));
        blurOffsets[i] = blurBytes;
        blurBytes += u32(blurLayouts[i].getSize());
    }
    g.backdropMem = dk::MemBlockMaker{g.device, alignUp(blurBytes, DK_MEMBLOCK_ALIGNMENT)}
        .setFlags(DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image)
        .create();
    g.paramMem = dk::MemBlockMaker{g.device, DK_MEMBLOCK_ALIGNMENT}
        .setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)
        .create();
    g.captureParamMem = dk::MemBlockMaker{g.device, DK_MEMBLOCK_ALIGNMENT}
        .setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)
        .create();
    g.captureMem = dk::MemBlockMaker{g.device, CaptureCommandBytes}
        .setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)
        .create();
    g.blurParamMem = dk::MemBlockMaker{g.device, DK_MEMBLOCK_ALIGNMENT}
        .setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)
        .create();
    g.reportMem = dk::MemBlockMaker{g.device, DK_MEMBLOCK_ALIGNMENT}
        .setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached)
        .create();
    if (!g.backdropMem || !g.paramMem || !g.captureParamMem || !g.captureMem || !g.blurParamMem || !g.reportMem)
        return false;
    std::memset(g.reportMem.getCpuAddr(), 0, DK_MEMBLOCK_ALIGNMENT);
    // До первого кадра дисплея фона нет: композит выводит интерфейс как есть.
    std::memset(g.paramMem.getCpuAddr(), 0, PresentUniformBytes);
    std::memset(g.captureParamMem.getCpuAddr(), 0, UniformBytes);
    for (unsigned i = 0; i < BlurLevels; ++i) g.blurImages[i].initialize(blurLayouts[i], g.backdropMem, blurOffsets[i]);
    g.recordedRegion[0] = g.recordedRegion[1] = 0;
    g.recordedRegion[2] = s32(width);
    g.recordedRegion[3] = s32(height);

    // Дескрипторы: образ 0 — интерфейс, 1.. — ступени стекла (1 — итог); сэмплеры 0 — ближайший (texelFetch берёт
    // пиксель как есть), 1 — линейный с прижимом к краю (стекло).
    g.descMem = dk::MemBlockMaker{g.device, DK_MEMBLOCK_ALIGNMENT}
        .setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)
        .create();
    if (!g.descMem) return false;
    auto* desc = static_cast<u8*>(g.descMem.getCpuAddr());
    dk::ImageDescriptor imageDesc[1 + BlurLevels];
    imageDesc[0].initialize(dk::ImageView{g.uiImage});
    for (unsigned i = 0; i < BlurLevels; ++i) imageDesc[1 + i].initialize(dk::ImageView{g.blurImages[i]});
    dk::SamplerDescriptor samplerDesc[2];
    samplerDesc[0].initialize(dk::Sampler{});
    samplerDesc[1].initialize(dk::Sampler{}
        .setFilter(DkFilter_Linear, DkFilter_Linear)
        .setWrapMode(DkWrapMode_ClampToEdge, DkWrapMode_ClampToEdge, DkWrapMode_ClampToEdge));
    std::memcpy(desc, imageDesc, sizeof(imageDesc));
    std::memcpy(desc + 0x100, samplerDesc, sizeof(samplerDesc));

    // По списку композита на образ свопчейна, записаны один раз — по всему кадру. Сам фон рисует список захвата
    // (recordCapture). Списки композита в области стекла — в своём блоке, пишутся при смене области (recordRegionLists).
    g.cmd = dk::CmdBufMaker{g.device}.create();
    g.captureCmd = dk::CmdBufMaker{g.device}.create();
    g.regionCmd = dk::CmdBufMaker{g.device}.create();
    g.regionCmdMem = dk::MemBlockMaker{g.device, RegionCommandBytes}
        .setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)
        .create();
    if (!g.cmd || !g.captureCmd || !g.regionCmd || !g.regionCmdMem) return false;
    g.cmd.addMemory(g.cmdMem, 0, CommandBytes);
    for (unsigned i = 0; i < SwapImages; ++i) g.lists[i] = recordComposite(g.cmd, i, width, height, 0, 0, width, height);
    // Страница под метку поиска буфера дисплея (DirectCapture создаёт на ней свой nvmap, чтобы узнать свежий номер).
    g.census = heap::alloc(0x1000, 0x1000);
    if (!g.census) return false;
    // Видеочип отвечает и рисует — только тогда окно можно отдавать ему.
    return probe("fence", 0) && probe("draw", g.lists[0]);
}

void initThread(void*) {
    const u64 start = nowMs();
    const bool ok = prepare(g_job.width, g_job.height);
    g_prepareMs = nowMs() - start;
    if (!ok || g_prepareMs > TakeoverMaxPrepareMs)
        log("GPU preparation %s after %llu ms: frames via libnx", ok ? "too slow" : "failed",
            (unsigned long long)g_prepareMs);
    // Буфер дисплея ищется сразу, ещё до перехвата окна: к первому кадру через видеочип фон уже найден, и оверлей
    // появляется сразу со стеклом. Верх поиска — номер своего последнего блока (создан только что). При выключенном
    // «Размытии GPU» не ищется: захват начнётся, когда стекло включат и окно перейдёт к видеочипу (ryzGpuAttach).
    if (ok && g_prepareMs <= TakeoverMaxPrepareMs && g_enabled.load(std::memory_order_relaxed))
        backdrop::start(ryzDkMemBlockId(g.uiMem), ryzDkMemBlockId(g.descMem), g.census, g_job.width, g_job.height);
    g_job.result.store(ok ? 1 : -1, std::memory_order_release);
}

void join() {
    if (g_job.started && !g_job.joined) {
        threadWaitForExit(&g_job.thread);
        threadClose(&g_job.thread);
        g_job.joined = true;
    }
}

// Видеочип перестал отвечать: окно отпустить, Tesla снова создаст буфер libnx. Объекты видеочипа живут до выхода.
void lose(const char* why) {
    log("frame %u: %s — frames back to libnx", g.frames, why);
    g.lost = true;
    g.inFlight = false;
    backdrop::stop();
    if (g.swapchain) g.swapchain.destroy();
}

// Проход стекла в образ ступени level: полноэкранный треугольник, вход — образ ступени source (или буфер дисплея).
void blurPass(unsigned level, const dk::Shader& shader, int source) {
    const dk::ImageView target{g.blurImages[level]};
    g.captureCmd.bindRenderTargets(&target);
    g.captureCmd.setViewports(0, { { 0.0f, 0.0f, float(g.blurW[level]), float(g.blurH[level]), 0.0f, 1.0f } });
    // Только область стекла: пиксель ступени — 2^(level+BaseShift) пикселей кадра, плюс запас на ширину размытия.
    const s32 div = s32((1u << BaseShift) << level);
    const s32* r = g.recordedRegion;
    const s32 x0 = std::max<s32>(0, r[0] / div - LevelMargin), y0 = std::max<s32>(0, r[1] / div - LevelMargin);
    const s32 x1 = std::min<s32>(s32(g.blurW[level]), (r[2] + div - 1) / div + LevelMargin);
    const s32 y1 = std::min<s32>(s32(g.blurH[level]), (r[3] + div - 1) / div + LevelMargin);
    g.captureCmd.setScissors(0, { { u32(x0), u32(y0), u32(std::max<s32>(1, x1 - x0)), u32(std::max<s32>(1, y1 - y0)) } });
    g.captureCmd.bindShaders(DkStageFlag_GraphicsMask, { &g.vert, &shader });
    if (source >= 0) g.captureCmd.bindTextures(DkStage_Fragment, 0, { dkMakeTextureHandle(1 + source, 1) });
    g.captureCmd.draw(DkPrimitive_Triangles, 3, 1, 0, 0);
    // Следующий проход читает этот образ.
    g.captureCmd.barrier(DkBarrier_Fragments, DkInvalidateFlags_Image);
}

// Список стекла под импортированный буфер дисплея: образ захвата <- буфер (storage), затем размытие ступенями вниз до
// последней и обратно вверх в образ захвата. Пишется заново только при смене буфера (номер nvmap): видеочип прошлый кадр
// к этому моменту закончил (ryzGpuBegin).
void recordCapture() {
    g.captureCmd.clear();
    g.captureCmd.addMemory(g.captureMem, 0, CaptureCommandBytes);
    const DkGpuAddr descAddr = g.descMem.getGpuAddr();
    g.captureCmd.barrier(DkBarrier_Fragments, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
    g.captureCmd.reportCounter(DkCounter_TimestampPipelineTop, g.reportMem.getGpuAddr() + ReportCaptureStart);
    g.captureCmd.bindImageDescriptorSet(descAddr, 1 + BlurLevels);
    g.captureCmd.bindSamplerDescriptorSet(descAddr + 0x100, 2);
    g.captureCmd.bindStorageBuffer(DkStage_Fragment, 0, dkMemBlockGetGpuAddr(g.source), dkMemBlockGetSize(g.source));
    g.captureCmd.bindUniformBuffer(DkStage_Fragment, 0, g.captureParamMem.getGpuAddr(), UniformBytes);
    // Сила: шаг выборки ступеням — push-константой в самом списке (каждый запуск списка кладёт его заново).
    const u8 strength = g_strength.load(std::memory_order_relaxed);
    const BlurStrength& s = Strengths[strength < StrengthCount ? strength : DefaultStrength];
    const float blur[4] = { s.spread, 0.0f, 0.0f, 0.0f };
    g.captureCmd.bindUniformBuffer(DkStage_Fragment, 1, g.blurParamMem.getGpuAddr(), UniformBytes);
    g.captureCmd.pushConstants(g.blurParamMem.getGpuAddr(), UniformBytes, 0, sizeof(blur), blur);
    g.captureCmd.bindRasterizerState(dk::RasterizerState{}.setCullMode(DkFace_None));
    g.captureCmd.bindColorState(dk::ColorState{});
    g.captureCmd.bindColorWriteState(dk::ColorWriteState{});
    g.captureCmd.bindDepthStencilState(dk::DepthStencilState{}.setDepthTestEnable(false));
    blurPass(0, g.srcFrag, -1);
    const unsigned levels = s.levels < 1 ? 1u : s.levels > BlurLevels ? BlurLevels : s.levels;
    for (unsigned i = 1; i < levels; ++i) blurPass(i, g.downFrag, int(i - 1));
    for (unsigned i = levels - 1; i-- > 0;) blurPass(i, g.upFrag, int(i + 1));
    g.captureCmd.reportCounter(DkCounter_Timestamp, g.reportMem.getGpuAddr() + ReportCaptureEnd);
    g.recordedStrength = strength;
    g.captureList = g.captureCmd.finishList();
}

// Метки времени прошлого кадра (его метка конца пришла: видеочип закончил и композит, и отправленный до него захват).
void readGpuTimes() {
    const volatile u64* r = static_cast<const volatile u64*>(g.reportMem.getCpuAddr());
    const auto span = [r](u32 start, u32 end) -> u64 {
        const u64 a = r[start / 8 + 1], b = r[end / 8 + 1];
        return (a && b > a && b - a < 1'000'000'000ULL) ? b - a : 0;
    };
    if (g.lastSlot >= 0) {
        const u32 base = ReportPresentBase + u32(g.lastSlot) * 32;
        if (const u64 ns = span(base, base + 16)) {
            g.presentSumNs += ns;
            if (ns > g.presentMaxNs) g.presentMaxNs = ns;
            ++g.presentTimed;
            if (g.lastRegion) {
                g.regionSumNs += ns;
                ++g.regionTimed;
            }
        }
    }
    if (g.lastCaptured) {
        if (const u64 ns = span(ReportCaptureStart, ReportCaptureEnd)) {
            g.captureSumNs += ns;
            if (ns > g.captureMaxNs) g.captureMaxNs = ns;
            ++g.captureTimed;
        }
        g.lastCaptured = false;
    }
}

// Замер для журнала: время видеочипа на кадр (композит, отдельно — только в области HUD; захват с размытием — на каждый
// захват), кадров (из них кадров стекла за игрой) и захватов в секунду с первого кадра.
void logGpuTimes(const char* when) {
    const u64 ms = g.firstFrameTick ? armTicksToNs(armGetSystemTick() - g.firstFrameTick) / 1'000'000ULL : 0;
    const u64 span = ms ? ms : 1;
    log("glass: GPU %s: composite avg %u us (max %u; in the HUD frame only: avg %u us of %u), capture and blur avg %u us "
        "(max %u) of %u timed; %u frames (%u following the game) and %u captures in %u ms (%u fps, %u captures a second)",
        when, unsigned(g.presentTimed ? g.presentSumNs / g.presentTimed / 1000 : 0), unsigned(g.presentMaxNs / 1000),
        unsigned(g.regionTimed ? g.regionSumNs / g.regionTimed / 1000 : 0), g.regionTimed,
        unsigned(g.captureTimed ? g.captureSumNs / g.captureTimed / 1000 : 0), unsigned(g.captureMaxNs / 1000),
        g.captureTimed, g.frames, g.followFrames, g.captures, unsigned(ms), unsigned(u64(g.frames) * 1000 / span),
        unsigned(u64(g.captures) * 1000 / span));
}

// Буфер дисплея этого кадра — импортирован и под него записан список захвата. false — фона в этом кадре нет.
bool ensureSource(const backdrop::Frame& f) {
    if (!f.id) return false;
    if (g.source && g.sourceId == f.id) return g.captureList != 0;
    // Уже импортированный буфер (другой кадр свопчейна) — только список захвата под него. Видеочип прошлый кадр
    // закончил (ryzGpuBegin) или ещё не начал этот захват (ryzGpuEnd) — переписывать и освобождать можно.
    DkMemBlock block = nullptr;
    for (const auto& s : g.sources)
        if (s.block && s.id == f.id) {
            block = s.block;
            break;
        }
    if (!block) {
        static unsigned logged = 0;
        block = ryzDkImportNvMapId(g.device, f.id);
        if (block && dkMemBlockGetSize(block) < f.allocationBytes) {
            dkMemBlockDestroy(block);
            block = nullptr;
        }
        if (!block) {
            if (logged++ < 3) log("glass: display buffer id %u could not be imported", f.id);
            return false;
        }
        auto& slot = g.sources[g.sourceNext++ % State::MaxSources];
        if (slot.block) {
            if (slot.block == g.source) {
                g.source = nullptr;
                g.sourceId = 0;
                g.captureList = 0;
            }
            dkMemBlockDestroy(slot.block);
        }
        slot.id = f.id;
        slot.block = block;
    }
    g.source = block;
    g.sourceId = f.id;
    recordCapture();
    return true;
}

// Пиксель образа фона -> точка буфера сцены. Образ покрывает панель: пиксель образа -> пиксель буфера слоя ->
// вывод дисплея (через окно оверлея; не нашлось — по месту слоя и повороту панели) -> буфер сцены (через её окно).
ryz::glass::Affine captureMap(const backdrop::Frame& f) {
    const ryz::glass::Affine toLayer{ { float(g_job.width) / float(g.blurW[0]), 0.0f, 0.0f,
                                 0.0f, float(g_job.height) / float(g.blurH[0]), 0.0f } };
    ryz::glass::Affine toDisplay;
    if (f.overlayFound) {
        toDisplay = ryz::glass::bufferToDisplay(f.overlay);
    } else {
        const float* r = g_layerRect;
        const float dw = float(f.displayWidth), dh = float(f.displayHeight);
        if (dw >= dh)
            toDisplay = { { r[2] * dw, 0.0f, r[0] * dw, 0.0f, r[3] * dh, r[1] * dh } };
        else   // книжная панель портативного режима: альбомный x идёт вдоль её высоты снизу вверх, y — вдоль ширины
            toDisplay = { { 0.0f, r[3] * dw, r[1] * dw, -r[2] * dh, 0.0f, (1.0f - r[0]) * dh } };
    }
    return ryz::glass::compose(ryz::glass::displayToBuffer(f.scene), ryz::glass::compose(toDisplay, toLayer));
}

// Списки композита под область последнего кадра интерфейса (g.uiRegion), по одному на образ свопчейна. Видеочип прошлый
// композит закончил (его дождался ryzGpuBegin или кадр стекла) — прежние списки можно переписать.
void recordRegionLists() {
    g.regionCmd.clear();
    g.regionCmd.addMemory(g.regionCmdMem, 0, RegionCommandBytes);
    const s32* r = g.uiRegion;
    for (unsigned i = 0; i < SwapImages; ++i)
        g.regionLists[i] = recordComposite(g.regionCmd, i, g_job.width, g_job.height, u32(r[0]), u32(r[1]),
                                           u32(r[2] - r[0]), u32(r[3] - r[1]));
    std::memcpy(g.regionListsFor, r, sizeof(g.regionListsFor));
    g.regionListsValid = true;
}

// Список композита в образ slot. Только область — если интерфейс за ней прозрачен, а в этом образе там уже пусто
// (прошлый композит в него шёл по всему кадру при той же области). Иначе весь кадр: он и вычищает образ вне области.
DkCmdList compositeList(int slot) {
    g.lastRegion = false;
    if (!g.uiRegionOn) {
        g.slotClean[slot] = false;
        return g.lists[slot];
    }
    if (g.slotClean[slot] && std::memcmp(g.slotRegion[slot], g.uiRegion, sizeof(g.uiRegion)) == 0) {
        if (!g.regionListsValid || std::memcmp(g.regionListsFor, g.uiRegion, sizeof(g.uiRegion)) != 0) recordRegionLists();
        g.lastRegion = true;
        return g.regionLists[slot];
    }
    g.slotClean[slot] = true;
    std::memcpy(g.slotRegion[slot], g.uiRegion, sizeof(g.uiRegion));
    return g.lists[slot];
}

// Параметры захвата под кадр сцены f (блок некэшируемый; видеочип прошлый захват закончил).
void writeCaptureParams(const backdrop::Frame& f) {
    const ryz::glass::Affine m = captureMap(f);
    s32 minX, minY, maxX, maxY;
    ryz::glass::windowRegion(f.scene, minX, minY, maxX, maxY);
    const CaptureParams cp{
        { m.m[0], m.m[1], m.m[2], 0.0f },
        { m.m[3], m.m[4], m.m[5], 0.0f },
        { minX, minY, maxX, maxY },
        { f.offset, f.allocationBytes - f.offset, f.scene.pitch, f.scene.blockHeight },
        { f.scene.format, 0, 0, 0 },
    };
    std::memcpy(g.captureParamMem.getCpuAddr(), &cp, sizeof(cp));
}

// Захват кадра g.frame — на видеочип сразу, до acquireImage (см. ryzGpuEnd); его размытие — фон кадров до следующего.
// false — очередь в ошибке. Проверка и после flush: сбой канала узнаёт именно отправка, а в кадре с захватом она первая.
bool submitCapture() {
    g.queue.submitCommands(g.captureList);
    if (g.queue.isInErrorState()) return false;
    g.queue.flush();
    if (g.queue.isInErrorState()) return false;
    g.cachedBlur = true;
    g.capturedValid = true;
    g.capturedId = g.frame.id;
    g.capturedAddress = g.frame.scene.address;
    g.capturedStrength = g.recordedStrength;
    std::memcpy(g.capturedRegion, g.recordedRegion, sizeof(g.capturedRegion));
    g.lastCaptureTick = armGetSystemTick();
    g.lastCaptured = true;
    ++g.captures;
    return true;
}

// Кадр выведен (кадр интерфейса или кадр стекла): счёт и журнал на 600-м и 3600-м.
void countFrame() {
    ++g.frames;
    if (g.frames == 600 || g.frames == 3600) {
        log("glass: %u frames: live backdrop %u, last blur kept %u, following the game %u (GPU still busy %u), waited for "
            "the frame start %u (max %u us); not live: no frame %u, address re-read %u, import %u, frame end %u; unchanged "
            "scene, capture skipped %u, throttled %u",
            g.frames, g.liveFrames, g.keptFrames, g.followFrames, g.followBusy, g.scanWaits, g.scanWaitMaxUs,
            g.missNoFrame, g.missRefresh, g.missSource, g.missEnd, g.unchangedFrames, g.throttledFrames);
        logGpuTimes(g.frames == 600 ? "600 frames" : "3600 frames");
    }
}

// Импорт буфера nvmap чужого процесса (кадр игры, меню HOME) держит его память: пока импорт есть, nvservices не снимает
// отображение буфера, и после выхода игры её память не возвращается пулу приложений — pm ждёт её и не запускает
// следующую игру. Снимаются импорты буферов, которых поток захвата уже не держит (нет на экране дольше 3 с: игра вышла,
// сверху меню HOME, новый свопчейн), и все — перед сном спрятанного окна.
constexpr unsigned ImportLogs = 24;   // строк о снятых импортах — не больше за запуск
unsigned g_importLogs = 0;

unsigned openImports() {
    unsigned n = 0;
    for (const auto& s : g.sources)
        if (s.block) ++n;
    return n;
}

// Видеочип прошлый кадр закончил — блоки можно уничтожать. all — все; иначе те, что поток захвата не держит, кроме
// буфера этого кадра (keepId).
void dropSources(bool all, u32 keepId) {
    unsigned n = 0;
    for (auto& s : g.sources) {
        if (!s.block || (!all && (s.id == keepId || backdrop::kept(s.id)))) continue;
        if (s.block == g.source) {
            g.source = nullptr;
            g.sourceId = 0;
            g.captureList = 0;
        }
        dkMemBlockDestroy(s.block);
        s = {};
        ++n;
    }
    if (n && g_importLogs < ImportLogs) {
        ++g_importLogs;
        log("glass: %u imports of display buffers released (%s); imports open %u, capture pins open %u", n,
            all ? "overlay hidden" : "off screen for 3 s", openImports(), backdrop::keptCount());
    }
}

// Кадр стекла между кадрами интерфейса (HUD монитора): у игры новый кадр — его захват и композит прежнего интерфейса,
// вывод. Буфер интерфейса с прошлого кадра не менялся: Tesla рисует в него только между ryzGpuBegin и ryzGpuEnd.
// Видеочип ещё на прошлом кадре — эта развёртка без кадра стекла (ждать нельзя: впереди кадр интерфейса).
bool followFrame() {
    if (!g_follow.load(std::memory_order_relaxed) || !g.uiRegionOn || !g.uiGlass || !g.cachedBlur || g.lost ||
        !g.swapchain || !g.captureList || !g_enabled.load(std::memory_order_relaxed) ||
        g.recordedStrength != g_strength.load(std::memory_order_relaxed))
        return false;
    backdrop::frameShown();
    if (g.inFlight) {
        if (g.done.wait(0) != DkResult_Success) {
            ++g.followBusy;
            return false;
        }
        g.inFlight = false;
        if (g.queue.isInErrorState()) {
            lose("GPU queue error");
            return false;
        }
        g.stalls = 0;
        readGpuTimes();
    }
    // Кадр игры тот же, что под прошлым захватом, — кадр стекла не нужен.
    backdrop::Frame f;
    if (!backdrop::latest(f) || !backdrop::refresh(f)) return false;
    if (g.capturedValid && f.id == g.capturedId && f.scene.address == g.capturedAddress) return false;
    const unsigned waitedUs = backdrop::waitScanSafe(f);
    if (waitedUs) {
        ++g.scanWaits;
        if (waitedUs > g.scanWaitMaxUs) g.scanWaitMaxUs = waitedUs;
    }
    if (!backdrop::refresh(f) || !ensureSource(f)) return false;
    g.frame = f;
    writeCaptureParams(f);
    if (!submitCapture()) {
        lose("GPU queue error");
        return false;
    }
    const int slot = g.queue.acquireImage(g.swapchain);
    if (slot < 0 || slot >= int(SwapImages)) {
        lose("bad swapchain slot");
        return false;
    }
    g.queue.submitCommands(compositeList(slot));
    if (g.queue.isInErrorState()) {
        lose("GPU queue error");
        return false;
    }
    g.lastSlot = slot;
    g.queue.signalFence(g.done, true);
    g.queue.presentImage(g.swapchain, slot);
    g.inFlight = true;
    ++g.followFrames;
    ++g.liveFrames;
    countFrame();
    return true;
}

}  // namespace

/* Журнал молчит с выхода оверлея: фоновые потоки стекла (поиск буфера дисплея, подготовка) пишут в него и тогда, когда
 * __appExit уже отмонтировал карту, а fclose без карты падает в _close_r. */
bool g_logQuiet = false;

void log(const char* fmt, ...) {
    if (!ult::logFlagEnabled()) return;   // журнал стекла — только при config/ryazhahand/log.flag
    mutexLock(&g_logMutex);
    if (g_logQuiet || !fsdevGetDeviceFileSystem("sdmc")) {
        mutexUnlock(&g_logMutex);
        return;
    }
    if (FILE* f = std::fopen(LogPath, "a")) {
        std::fprintf(f, "[%6llu ms] ", (unsigned long long)nowMs());
        va_list args;
        va_start(args, fmt);
        std::vfprintf(f, fmt, args);
        va_end(args);
        std::fputc('\n', f);
        std::fclose(f);
    }
    mutexUnlock(&g_logMutex);
}

// Свободно в системном пуле памяти, байт.
u64 systemPoolFree() {
    u64 total = 0, used = 0;
    svcGetSystemInfo(&total, 0, INVALID_HANDLE, 2);
    svcGetSystemInfo(&used, 1, INVALID_HANDLE, 2);
    return total > used ? total - used : 0;
}

void configure() {
    g_t0 = armGetSystemTick();
    // Оверлей в меню HOME — второй загрузчик 0x420000000007E51C. В пуле апплетов (как первый) стекло у него своё; если он
    // в системном пуле (старый загрузчик), память под стекло брать оттуда нельзя: сну нужно 6 МБ свободных там.
    u64 programId = 0;
    const bool homeMenu = R_SUCCEEDED(svcGetInfo(&programId, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0)) &&
                          programId == 0x420000000007E51CULL;
    if (FILE* f = std::fopen(OffPath, "r")) {
        std::fclose(f);
        return;
    }
    if (FILE* f = std::fopen(FollowOffPath, "r")) {
        std::fclose(f);
        g_followOff = true;
        log("glass: glass_follow_off.flag: the HUD glass does not follow the game frames");
    }
    if (FILE* f = std::fopen(EconomyPath, "r")) {
        std::fclose(f);
        g_economy = true;
        log("glass: glass_economy.flag: captures at most 30 a second without a game, 10 and 5 in a game");
    }
    // «Размытие GPU» выключено в настройках темы меню — оверлей как без стекла: кадры через libnx.
    // Сила — glass_strength (0..8); без него — glass_blur: false — это 0, иначе 5.
    u8 strength = DefaultStrength;
    {
        const std::string value =
            ult::parseValueFromIniSection(ult::RYZHAND_CONFIG_INI_PATH, ult::RYZHAND_PROJECT_NAME, "glass_strength");
        char* end = nullptr;
        const long parsed = value.empty() ? -1 : std::strtol(value.c_str(), &end, 10);
        if (parsed >= 0 && end && *end == '\0')
            strength = u8(parsed >= long(StrengthCount) ? StrengthCount - 1 : parsed);
        else if (ult::parseValueFromIniSection(ult::RYZHAND_CONFIG_INI_PATH, ult::RYZHAND_PROJECT_NAME, "glass_blur") == "false")
            strength = 0;
    }
    const bool requested = strength > 0;
    if (requested) g_strength.store(strength, std::memory_order_relaxed);
    g_enabled.store(requested, std::memory_order_relaxed);
    log("glass: GPU blur strength %u at launch, frame %ux%u", unsigned(strength),
        unsigned(ult::DefaultFramebufferWidth ? ult::DefaultFramebufferWidth : 448),
        unsigned(ult::DefaultFramebufferHeight ? ult::DefaultFramebufferHeight : 720));
#if IS_OVERLAY_APPLET_DIRECTIVE || IS_LAUNCHER_DIRECTIVE
    // Переключатель щёлкают, пока работают меню Ryzhand (он в его настройках темы) и системный апплет (тот живёт до
    // выключения консоли): у них видеочип готовится и при выключенном «Размытии GPU», и стекло включается на лету
    // (ryzGlassSetEnabled). Пока оно выключено, кадры идут через libnx (ryzGpuReady) и фон не захватывается.
    if (!requested) log("glass: GPU blur off, GPU prepared to switch it on live");
#else
    if (!requested) return;
#endif
    const u32 width = ult::DefaultFramebufferWidth ? ult::DefaultFramebufferWidth : 448;
    const u32 height = ult::DefaultFramebufferHeight ? ult::DefaultFramebufferHeight : 720;
    const u64 systemFreeBefore = systemPoolFree();
    const std::size_t extra = heap::reserve(gpuBytesFor(width, height));
    if (!extra) {
        log("no memory beyond the overlay heap (%s): frames via libnx", heap::reserveStory());
        return;
    }
    if (homeMenu) {
        const u64 systemFreeAfter = systemPoolFree();
        if (systemFreeBefore > systemFreeAfter + extra / 2) {
            ryzAfterAppExit();   // запас ещё пуст: прибавка — обратно системе
            g_enabled.store(false, std::memory_order_relaxed);
            log("overlay in the HOME menu, loader in the system pool: no GPU blur (sleep needs that memory)");
            return;
        }
        log("overlay in the HOME menu: GPU blur, %llu KB from the applet pool", (unsigned long long)(extra / 1024));
    }
    g_defaultTransferMemory = __nx_nv_transfermem_size;
    __nx_nv_transfermem_size = TransferMemoryBytes;
    // Служба nvdrv:t — только через неё процесс оверлея видит видеочип (nvdrv:s: nvGpuInit 0x255C).
    Service probe{};
    if (R_SUCCEEDED(smGetService(&probe, "nvdrv:t"))) {
        serviceClose(&probe);
        __nx_nv_service_type = NvServiceType_Factory;
    }
    g.configured = true;
}

bool enabled() { return g_enabled.load(std::memory_order_relaxed); }

// Середина своего слоя на экране (0..1, альбомная раскладка 1280x720): по ней захват узнаёт своё окно среди окон
// размера буфера оверлея — их бывает два (оверлей слева и справа).
bool layerCenter(float& x, float& y) {
    if (!g_job.width || !g_job.height) return false;
    const float* r = g_layerRect;
    x = r[0] + r[2] * float(g_job.width) * 0.5f;
    y = r[1] + r[3] * float(g_job.height) * 0.5f;
    return true;
}

}  // namespace ryz::glass

using namespace ryz::glass;

// libnx: transfer memory nvdrv при первом nvInitialize (это framebufferCreate в Renderer::init). Из запаса видеочипа:
// пока nvdrv её держит, она заперта, и в куче оверлея уронила бы ovlloader на чтении следующего оверлея.
extern "C" Result __nx_nv_create_tmem(TransferMemory* t, u32* out_size, Permission perm) {
    void* mem = g.configured ? ryz::glass::heap::alloc(TransferMemoryBytes, 0x1000) : nullptr;
    if (!mem) {
        // Без запаса — прежний размер Tesla: кадр libnx он тянет, видеочип без него не поднимется и не будет пытаться.
        if (g.configured) {
            __nx_nv_transfermem_size = g_defaultTransferMemory;
            g.configured = false;
            log("no GPU memory for transfer memory: frames via libnx");
        }
        *out_size = __nx_nv_transfermem_size;
        return tmemCreate(t, *out_size, perm);
    }
    *out_size = TransferMemoryBytes;
    const Result rc = tmemCreateFromMemory(t, mem, TransferMemoryBytes, perm);
    if (R_FAILED(rc)) {
        ryz::glass::heap::release(mem);
        return rc;
    }
    // tmemWaitForPermission и tmemClose берут адрес отсюда; память вернёт в запас __libnx_free (glass_heap.cpp).
    t->src_addr = mem;
    return rc;
}

// Сообщения deko3d (dk_device.cpp) — ошибка очереди видеочипа с разбором, ошибка перед падением.
extern "C" void ryzDkMessage(const char* message) { log("deko3d: %s", message); }

extern "C" void ryzGpuConfigure(void) { configure(); }

extern "C" void ryzGlassSetEnabled(bool on) {
    if (g_enabled.exchange(on, std::memory_order_relaxed) == on) return;
    // Включили, а видеочип при запуске не готовили (glass_off.flag, не хватило памяти, обычный оверлей запущен без
    // стекла) — стекло будет только со следующего запуска; в журнале видно, почему переключатель не подействовал.
    log(!on ? "glass: GPU blur off"
            : g.configured ? "glass: GPU blur on" : "glass: GPU blur on, but the GPU was not prepared at launch");
}
extern "C" bool ryzGlassBackdropReady(void) { return g.haveFrame && !g.lost; }
extern "C" bool ryzGlassIsEnabled(void) { return g_enabled.load(std::memory_order_relaxed); }

// Сила на лету (ползунок «Размытие GPU»): 0 — выкл; иначе включено с этой силой — список захвата перепишется под неё
// в начале следующего кадра (ryzGpuBegin).
extern "C" void ryzGlassSetStrength(u8 strength) {
    if (strength >= StrengthCount) strength = StrengthCount - 1;
    if (strength == 0) {
        ryzGlassSetEnabled(false);
        return;
    }
    if (g_strength.exchange(strength, std::memory_order_relaxed) != strength)
        log("glass: GPU blur strength %u (steps %u, spread %.2f)", unsigned(strength), unsigned(Strengths[strength].levels),
            double(Strengths[strength].spread));
    ryzGlassSetEnabled(true);
}
extern "C" u8 ryzGlassStrength(void) {
    return g_enabled.load(std::memory_order_relaxed) ? g_strength.load(std::memory_order_relaxed) : 0;
}

// Область стекла этого кадра (пиксели кадра оверлея): зовёт рамка между ryzGpuBegin и ryzGpuEnd; не позвала — весь
// кадр. HUD монитора — рамка HUD: захват и размытие только под ней.
// Главный цикл Tesla, каждый кадр: идёт ли игра и пользуются ли оверлеем (ввод за последние 2 с; в режимах монитора —
// никогда) — от этого темп захвата фона.
extern "C" void ryzGlassSetPace(bool inGame, bool active) {
    g_inGame.store(inGame, std::memory_order_relaxed);
    g_active.store(active, std::memory_order_relaxed);
}

// Экономия стекла (glass_economy.flag): главный цикл Tesla в игре без ввода тогда реже рисует окно.
extern "C" bool ryzGlassEconomy(void) { return g_economy; }

// Режим монитора (главный цикл Tesla, каждый кадр): HUD со своей рамкой идёт за кадрами игры — захват каждого нового
// кадра сцены, между кадрами интерфейса — кадры стекла (ryzGlassFollowFrame из ограничителя кадров Renderer::startFrame).
extern "C" void ryzGlassSetFollow(bool on) {
    if (g_followOff) on = false;
    if (g_follow.exchange(on, std::memory_order_relaxed) == on) return;
    static unsigned logged = 0;
    if (logged++ < 4) log(on ? "glass: monitor mode: the HUD glass follows the game frames" : "glass: monitor mode off");
}

// Ограничителю кадров монитора: ждать кадр интерфейса по развёрткам и отдавать кадры стекла — окно на видеочипе,
// стекло включено, последний кадр интерфейса нарисован только в рамке HUD.
extern "C" bool ryzGlassFollowing(void) {
    return g_follow.load(std::memory_order_relaxed) && g_job.attached && !g.lost && g.uiRegionOn &&
           g_enabled.load(std::memory_order_relaxed);
}

// Из ограничителя кадров, сразу после развёртки: у игры новый кадр — кадр стекла (захват и композит прежнего
// интерфейса). false — кадра не было.
extern "C" bool ryzGlassFollowFrame(void) { return followFrame(); }

// Кадр рисовал только в области стекла (ryzGlassSetRegion): за ней интерфейс прозрачен — композит только в ней. Зовёт
// рамка между ryzGpuBegin и ryzGpuEnd; не позвала — композит по всему кадру.
extern "C" void ryzGlassSetOutsideClear(bool clear) { g_outsideClear = clear; }

// Главный поток Tesla, перед сном спрятанного окна: импорты буферов чужих процессов — снять все (dropSources). Спрятанный
// оверлей живёт и после выхода игры, а импорт держит её память. Видеочип не ответил — в следующий раз.
extern "C" void ryzGlassRelease(void) {
    if (!openImports()) return;
    if (g.inFlight) {
        if (g.done.wait(FrameWaitNs) != DkResult_Success) return;
        g.inFlight = false;
        if (!g.queue.isInErrorState()) readGpuTimes();
    }
    dropSources(true, 0);
}

// Кадры карточки с ходом работы над спрятанным окном: висит минутами, а рисуется раз в секунду. Фон игры под неё не
// захватывать, поток захвата не будить, импорты чужих буферов снять — как у спрятанного окна.
extern "C" void ryzGlassSetPlain(bool plain) { g_plain.store(plain, std::memory_order_relaxed); }

extern "C" void ryzGlassSetRegion(s32 x, s32 y, s32 w, s32 h) {
    if (w <= 0 || h <= 0) {
        g_regionSet = false;
        return;
    }
    g_region[0] = x;
    g_region[1] = y;
    g_region[2] = x + w;
    g_region[3] = y + h;
    g_regionSet = true;
}

extern "C" void ryzGpuStart(NWindow*, u32 width, u32 height, const float layerRect[4]) {
    if (!g.configured || g_job.started) return;
    g_job.width = width;
    g_job.height = height;
    for (unsigned i = 0; i < 4; ++i) g_layerRect[i] = layerRect[i];
    g_job.startTick = armGetSystemTick();
    // Приоритет — как у фоновых потоков Tesla: первый кадр всё равно ждёт подготовку, а с низким приоритетом её
    // откладывал любой занятый поток на ядре 3 (оверлей с другой стороны, панель меню HOME).
    if (R_FAILED(threadCreate(&g_job.thread, initThread, nullptr, nullptr, 0x8000, 0x2c, -2)) ||
        R_FAILED(threadStart(&g_job.thread))) {
        log("prepare thread failed: frames via libnx");
        return;
    }
    g_job.started = true;
}

// Окно оверлея перетащили за шапку: место слоя для поиска своего окна на экране (когда окно не нашлось в регистрах).
extern "C" void ryzGpuSetLayerRect(const float layerRect[4]) {
    for (unsigned i = 0; i < 4; ++i) g_layerRect[i] = layerRect[i];
}

extern "C" bool ryzGpuReady(void) {
    // Зовёт Renderer в начале каждого кадра, пока кадры идут через libnx. «Размытие GPU» выключено (меню и апплет готовят
    // видеочип и тогда) — окно остаётся у libnx, кадры как без стекла; включат — окно перейдёт к видеочипу на ближайшей
    // границе кадра.
    if (!g_enabled.load(std::memory_order_relaxed)) return false;
    // Первый кадр оверлея ждёт подготовку видеочипа, чтобы оверлей сразу появился со стеклом, а не с обычным фоном
    // темы. Не дольше HoldPrepareNs, дальше — кадры через libnx.
    static bool first = true;
    if (first) {
        first = false;
        const u64 holdStart = armGetSystemTick();
        while (g_job.started && g_job.result.load(std::memory_order_acquire) == 0 &&
               armTicksToNs(armGetSystemTick() - g_job.startTick) < HoldPrepareNs)
            svcSleepThread(2'000'000);
        g_firstPrepareWaitMs = u32(armTicksToNs(armGetSystemTick() - holdStart) / 1'000'000);
    }
    // Сначала итог подготовки (acquire), потом её время: g_prepareMs записан до result.
    if (g_job.attached || g_job.failed || g_job.result.load(std::memory_order_acquire) != 1) return false;
    return g_prepareMs <= TakeoverMaxPrepareMs;
}

// Главный поток, между кадрами: буфер libnx уже отпущен — свопчейн на окно, дальше кадры через видеочип.
// Поток подготовки может ещё вести разведку — его не ждём, объекты видеочипа к этому моменту уже готовы.
extern "C" bool ryzGpuAttach(NWindow* window, void** buffer, u32* bufferSize) {
    DkImage const* images[SwapImages];
    for (unsigned i = 0; i < SwapImages; ++i) images[i] = &g.swapImages[i];
    g.swapchain = dk::SwapchainMaker{g.device, window, images, SwapImages}.create();
    if (!g.swapchain) {
        g_job.failed = true;
        log("swapchain failed: frames via libnx");
        return false;
    }
    g_job.attached = true;
    *buffer = g.uiMem.getCpuAddr();
    *bufferSize = g.uiBytes;
    // Фон под стекло — буфер, который показывает дисплей; поиск начат ещё при подготовке (initThread), здесь — на случай,
    // если тогда не поднялся или стекло было выключено. Не поднялся и тут — кадры без стекла.
    backdrop::start(ryzDkMemBlockId(g.uiMem), ryzDkMemBlockId(g.descMem), g.census, g_job.width, g_job.height);
    return true;
}

extern "C" void* ryzGpuBegin(u8* backgroundAlpha) {
    g_regionSet = false;
    g_outsideClear = false;
    if (g.lost) return nullptr;
    // Видеочип ещё переносит прошлый кадр из этого же буфера — подождать его.
    if (g.inFlight) {
        const DkResult r = g.done.wait(FrameWaitNs);
        g.inFlight = false;
        if (g.queue.isInErrorState()) {
            lose("GPU queue error");
            return nullptr;
        }
        if (r != DkResult_Success) {
            if (++g.stalls >= MaxStalls) {
                lose("GPU stopped answering");
                return nullptr;
            }
        } else {
            g.stalls = 0;
            readGpuTimes();
        }
    }
    const bool plain = g_plain.load(std::memory_order_relaxed);
    // Буфер дисплея импортируется здесь: видеочип прошлый кадр закончил, список захвата можно переписать.
    if (!plain) backdrop::frameShown();
    // «Размытие GPU» на этот кадр. Выключили — прежнее размытие не держим: включат снова, и до свежего захвата будет
    // фон темы, а не давний кадр.
    g.blurOn = !plain && g_enabled.load(std::memory_order_relaxed);
    if (!g.blurOn && !plain) g.cachedBlur = false;   // после карточки окно откроется с прежним размытием, как всегда
    // Первый кадр через видеочип ждёт найденный буфер дисплея (по подсказке — миллисекунды), чтобы оверлей сразу
    // появился со стеклом. Не дольше HoldBackdropNs.
    if (g.frames == 0 && g.blurOn) {
        const u64 holdStart = armGetSystemTick();
        while (!backdrop::latest(g.frame) && armTicksToNs(armGetSystemTick() - holdStart) < HoldBackdropNs)
            svcSleepThread(2'000'000);
        g_firstBackdropWaitMs = u32(armTicksToNs(armGetSystemTick() - holdStart) / 1'000'000);
    }
    // Силу сменили — список захвата под прежний буфер переписать (видеочип прошлый кадр закончил).
    if (g.blurOn && g.captureList && g.recordedStrength != g_strength.load(std::memory_order_relaxed)) recordCapture();
    backdrop::Frame candidate;
    g.captureThisFrame = false;
    if (g.blurOn) {
        if (!backdrop::latest(candidate)) ++g.missNoFrame;
        else if (!backdrop::refresh(candidate)) ++g.missRefresh;
        else if (!ensureSource(candidate)) ++g.missSource;
        else g.captureThisFrame = true;
    }
    if (g.captureThisFrame) g.frame = candidate;
    // Импорты буферов, которых нет на экране, — снять (буфер этого кадра остаётся).
    dropSources(plain, g.captureThisFrame ? candidate.id : 0);
    const bool paused = g.cachedBlur && !g.captureThisFrame;
    if (g.blurOn && paused != g.capturePaused && g.captureChanges++ < 8)
        log(paused ? "glass: capture paused (no committed frame or overlay plane), keeping last GPU blur"
                   : "glass: live capture resumed");
    g.capturePaused = paused;
    g.haveFrame = g.blurOn && (g.captureThisFrame || g.cachedBlur);
    // Стекло решается до отрисовки: Tesla рисует фон темы с этой альфой, шейдер кладёт его на размытый кадр игры.
    *backgroundAlpha = g.haveFrame ? GlassBackgroundAlpha : 0xFF;
    g.uiGlass = g.haveFrame;
    return g.uiMem.getCpuAddr();
}

extern "C" void ryzGpuEnd(void) {
    if (g.lost) return;
    if (g.queue.isInErrorState()) {
        lose("GPU queue error");
        return;
    }
    g.uiMem.flushCpuCache(0, g.uiBytes);
    // Адрес буфера сцены перечитывается прямо перед захватом и не у самой границы кадра дисплея: на ней защёлка окна
    // отдаёт прежний буфер обратно, и в него сразу рисуют (backdrop::waitScanSafe).
    // Область стекла этого кадра — выровненная наружу, с запасом; не задана — весь кадр.
    s32 want[4] = { 0, 0, s32(g_job.width), s32(g_job.height) };
    if (g_regionSet) {
        const s32 W = s32(g_job.width), H = s32(g_job.height);
        const s32 x0 = std::clamp<s32>((g_region[0] - RegionPad) / RegionAlign * RegionAlign, 0, W);
        const s32 y0 = std::clamp<s32>((g_region[1] - RegionPad) / RegionAlign * RegionAlign, 0, H);
        const s32 x1 = std::clamp<s32>((g_region[2] + RegionPad + RegionAlign - 1) / RegionAlign * RegionAlign, 0, W);
        const s32 y1 = std::clamp<s32>((g_region[3] + RegionPad + RegionAlign - 1) / RegionAlign * RegionAlign, 0, H);
        if (x1 > x0 && y1 > y0) {
            want[0] = x0; want[1] = y0; want[2] = x1; want[3] = y1;
        }
    }
    // Композит этого кадра: рамка нарисовала только в области стекла (за ней интерфейс прозрачен) — композит только в
    // ней, с запасом под свечение текста и сглаживание; иначе весь кадр. Такой HUD в режиме монитора идёт за кадрами игры.
    g.uiRegionOn = false;
    if (g_regionSet && g_outsideClear) {
        const s32 W = s32(g_job.width), H = s32(g_job.height);
        const s32 x0 = std::clamp<s32>((g_region[0] - CompositePad) / RegionAlign * RegionAlign, 0, W);
        const s32 y0 = std::clamp<s32>((g_region[1] - CompositePad) / RegionAlign * RegionAlign, 0, H);
        const s32 x1 = std::clamp<s32>((g_region[2] + CompositePad + RegionAlign - 1) / RegionAlign * RegionAlign, 0, W);
        const s32 y1 = std::clamp<s32>((g_region[3] + CompositePad + RegionAlign - 1) / RegionAlign * RegionAlign, 0, H);
        if (x1 > x0 && y1 > y0) {
            g.uiRegion[0] = x0; g.uiRegion[1] = y0; g.uiRegion[2] = x1; g.uiRegion[3] = y1;
            g.uiRegionOn = true;
        }
    }
    const bool followGame = g_follow.load(std::memory_order_relaxed) && g.uiRegionOn;
    // Тот же кадр сцены — тот же буфер и адрес, та же сила и область — размытие прошлого захвата и есть этот фон: ни
    // ожидания границы кадра дисплея, ни захвата. Адрес здесь читается без ожидания: устаревший лишь пропустит захват.
    bool unchanged = false;
    if (g.captureThisFrame && g.capturedValid && g.cachedBlur && g.frame.id == g.capturedId &&
        g.capturedStrength == g_strength.load(std::memory_order_relaxed) &&
        std::memcmp(want, g.capturedRegion, sizeof(want)) == 0) {
        backdrop::Frame probe = g.frame;
        unchanged = backdrop::refresh(probe) && probe.id == g.capturedId && probe.scene.address == g.capturedAddress;
    }
    // Прошлый захват свежее темпа захвата (captureIntervalNs: без игры 33 мс, в игре 100 и 200 мс; HUD монитора — без
    // темпа), область и сила те же — этот кадр с прошлым размытием.
    bool throttled = false;
    if (!unchanged && g.captureThisFrame && g.capturedValid && g.cachedBlur && g.lastCaptureTick &&
        armTicksToNs(armGetSystemTick() - g.lastCaptureTick) < captureIntervalNs(followGame) &&
        g.capturedStrength == g_strength.load(std::memory_order_relaxed) &&
        std::memcmp(want, g.capturedRegion, sizeof(want)) == 0) {
        throttled = true;
        unchanged = true;
    }
    if (g.captureThisFrame && !unchanged) {
        const unsigned waitedUs = backdrop::waitScanSafe(g.frame);
        if (waitedUs) {
            ++g.scanWaits;
            if (waitedUs > g.scanWaitMaxUs) g.scanWaitMaxUs = waitedUs;
        }
        // Перечитанный адрес мог уйти в другой найденный буфер свопчейна — захват идёт из него.
        if (!backdrop::refresh(g.frame) || !ensureSource(g.frame)) {
            g.captureThisFrame = false;
            ++g.missEnd;
        }
    }
    // Область сменилась — список захвата под неё (видеочип прошлый кадр закончил: ryzGpuBegin его дождался).
    if (g.captureThisFrame && !unchanged && g.captureList && std::memcmp(want, g.recordedRegion, sizeof(want)) != 0) {
        std::memcpy(g.recordedRegion, want, sizeof(want));
        recordCapture();
    }
    // Параметры: видеочип прошлый кадр закончил (ryzGpuBegin), блоки некэшируемые — пишутся сразу. Переключатель —
    // каким был в начале кадра: под него Tesla уже нарисовала фон темы.
    g.haveFrame = g.blurOn && (g.captureThisFrame || g.cachedBlur);
    Params params{};
    params.panel[0] = 1.0f / float(g_job.width);
    params.panel[1] = 1.0f / float(g_job.height);
    params.misc[0] = g.haveFrame ? 1.0f : 0.0f;
    params.glass[0] = float(GlassBackgroundAlpha) / 15.0f;
    params.glass[1] = GlassSaturation;
    params.glass[2] = PanelGlassBrightness;
    std::memcpy(g.paramMem.getCpuAddr(), &params, sizeof(params));
    if (g.captureThisFrame && !unchanged) writeCaptureParams(g.frame);
    // Захват уходит на видеочип сразу, до acquireImage: за ним в очереди встаёт ожидание освобождения образа свопчейна
    // (а то и сам вызов ждёт) — это следующая граница кадра, и захват читал бы буфер сцены, который на ней уже отдали
    // обратно (на OLED стекло от этого мерцало). Композит интерфейса — после, поверх готового фона.
    if (g.captureThisFrame && !unchanged && g.captureList && !submitCapture()) {
        lose("GPU queue error");
        return;
    }
    if (throttled) ++g.throttledFrames;
    else if (unchanged) ++g.unchangedFrames;
    const int slot = g.queue.acquireImage(g.swapchain);
    if (slot < 0 || slot >= int(SwapImages)) {
        lose("bad swapchain slot");
        return;
    }
    g.queue.submitCommands(compositeList(slot));
    if (g.queue.isInErrorState()) {
        lose("GPU queue error");
        return;
    }
    g.lastSlot = slot;
    if (!g.firstFrameTick) g.firstFrameTick = armGetSystemTick();
    // Метка конца переноса — до вывода: presentImage отправляет видеочипу всё накопленное, и её тоже. Поставленная
    // после вывода, она ушла бы только со следующим кадром.
    g.queue.signalFence(g.done, true);
    g.queue.presentImage(g.swapchain, slot);
    g.inFlight = true;
    if (g.captureThisFrame) ++g.liveFrames;
    else if (g.cachedBlur) ++g.keptFrames;
    countFrame();
}

// Журнал окон, первый кадр после показа: сколько ждали видеочип и буфер дисплея; отдаётся один раз.
extern "C" void ryzGlassFirstFrameWaits(u32* prepareMs, u32* backdropMs) {
    *prepareMs = g_firstPrepareWaitMs;
    *backdropMs = g_firstBackdropWaitMs;
    g_firstPrepareWaitMs = g_firstBackdropWaitMs = 0;
}

// Зовётся из __appExit до fsdevUnmountAll: дальше журнал на карту не пишется.
extern "C" void ryzGlassLogQuiet(void) {
    mutexLock(&ryz::glass::g_logMutex);
    ryz::glass::g_logQuiet = true;
    mutexUnlock(&ryz::glass::g_logMutex);
}

extern "C" void ryzGpuExit(void) {
    if (!g_job.started) return;
    join();
    if (g.frames)
        log("glass: exit after %u frames: live backdrop %u, last blur kept %u, following the game %u (GPU still busy %u), "
            "waited for the frame start %u (max %u us); not live: no frame %u, address re-read %u, import %u, frame end %u; "
            "unchanged scene, capture skipped %u, throttled %u",
            g.frames, g.liveFrames, g.keptFrames, g.followFrames, g.followBusy, g.scanWaits, g.scanWaitMaxUs,
            g.missNoFrame, g.missRefresh, g.missSource, g.missEnd, g.unchangedFrames, g.throttledFrames);
    if (g.frames) logGpuTimes("at exit");
    if (g_job.attached)
        log("glass: exit: imports open %u, capture pins open %u (released now)", openImports(), backdrop::keptCount());
    destroy();
    if (g_job.attached && ryz::glass::heap::inUse())
        log("exit: %u KiB of GPU memory still held", unsigned(ryz::glass::heap::inUse() >> 10));
}
