/********************************************************************************
 * File: log_flag.hpp
 * Author: Dimasick-git (RCU)
 * Description:
 *   One switch for every log of the library, the overlays and sys-quick: they are
 *   written to the SD card only while sdmc:/config/ryazhahand/log.flag exists.
 ********************************************************************************/
#pragma once
#include <switch.h>
#include <atomic>

namespace ult {
    // Журналы библиотеки, оверлеев и sys-quick пишутся на карту, только пока есть этот файл.
    inline constexpr const char* LOG_FLAG_PATH = "sdmc:/config/ryazhahand/log.flag";

    // Проверка — один раз на процесс и без открытия файла: stat() из libnx открывает файл ради размера, а пока он
    // открыт, другой процесс не может его ни записать, ни стереть.
    inline bool logFlagEnabled() {
        static std::atomic<int> state{-1};
        const int known = state.load(std::memory_order_acquire);
        if (known >= 0) return known == 1;
        const char* path = LOG_FLAG_PATH + 5;   // без "sdmc:"
        FsDirEntryType type{};
        bool on = false;
        if (FsFileSystem* fs = fsdevGetDeviceFileSystem("sdmc")) {
            on = R_SUCCEEDED(fsFsGetEntryType(fs, path, &type)) && type == FsDirEntryType_File;
        } else {
            // Карта ещё не подключена (ранний вызов при запуске) — ответ не запоминается: спросят ещё раз позже.
            FsFileSystem sd;
            if (R_FAILED(fsOpenSdCardFileSystem(&sd))) return false;
            on = R_SUCCEEDED(fsFsGetEntryType(&sd, path, &type)) && type == FsDirEntryType_File;
            fsFsClose(&sd);
        }
        state.store(on ? 1 : 0, std::memory_order_release);
        return on;
    }
}
