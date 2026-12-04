# Libryazhahand

**Libryazhahand** is a high-performance Tesla overlay library for Nintendo Switch homebrew. It is a source-compatible fork of [libultrahand](https://github.com/ppkantorski/libultrahand) with a customized runtime configuration namespace (`/config/ryazhahand/`). Key features include PNG wallpaper support via libpng, an optimized audio pipeline with silent buffer priming to eliminate input lag, and enhanced UI primitives.

---

## Описание

**Libryazhahand** — это специализированная библиотека для создания оверлеев (Tesla) на Nintendo Switch. Она является форком [libultrahand](https://github.com/ppkantorski/libultrahand) и оптимизирована для использования в экосистеме Ryazhenka.

### Особенности именования

Для корректной работы с библиотекой важно учитывать следующие стандарты:
*   **Библиотека:** `Libryazhahand`
*   **Директория:** `libryazha/`
*   **Внутренние макросы и символы:** Используют префикс `RYZHAND_*` или `LIBRYZHAND_*` (например, `LIBRYZHAND_TITLES`).
*   **Пути конфигурации:** `/config/ryazhahand/`

### Основные возможности

*   **Пространство имен конфигурации:** Все настройки, темы и звуки считываются из директории `/config/ryazhahand/`, что предотвращает конфликты с оригинальным Ryzhand.
*   **Поддержка PNG:** В отличие от оригинальных оверлеев, использующих сырые `.rgba` файлы, Libryazhahand поддерживает загрузку PNG-обоев напрямую через `libpng` (`loadPngToRGBA4444`).
*   **Оптимизированный звук:** Реализован механизм "прогрева" (priming) аудио-движка при инициализации. Это устраняет задержку (lag) при первом воспроизведении звука, отправляя пустой буфер в DMA-engine заранее.
*   **Улучшенный UI:** Расширенный набор примитивов `libtesla` (List, ListItem, NamedStepTrackBar) и поддержка иконок уведомлений в формате RGBA8888 (32x32).
*   **Совместимость:** Библиотека сохраняет исходную совместимость с апстримом libryazhahand, что позволяет пересобирать существующие оверлеи с минимальными правками.

### Структура библиотеки

| Директория | Описание |
| :--- | :--- |
| `libryazha/` | Заголовочные файлы утилит C++, интернационализация (i18n) и помощники конфигурации. |
| `libtesla/` | Форк `libtesla` от WerWolv с дополнительными UI-элементами и исправлениями. |

### Подключение

Для использования библиотеки в качестве субмодуля:

```bash
git submodule add https://github.com/Dimasick-git/libryazhahand-deko.git lib/libryazhahand
git submodule update --init --recursive
```

В вашем `Makefile` добавьте путь к библиотеке:

```makefile
LIBDIRS += $(CURDIR)/lib/libryazhahand
```

### Лицензия

Проект распространяется под лицензией **GPL-2.0**. Подробности в файле `LICENSE`.
История лицензий апстрима сохранена в `SUB_LICENSE`.

**Авторы:** ppkantorski (upstream libultrahand / Ultrahand), WerWolv (libtesla), Dimasick-git (Libryazhahand fork).

Copyright © 2023–2026 ppkantorski. Modifications © 2023–2026 Dimasick-git.

<!--RYAZHENKA-ECOSYSTEM-->

## 🥛 Экосистема Ryazhenka

[![Ryazhenka CFW](https://img.shields.io/badge/Ryazhenka-CFW-c55a2b?style=for-the-badge&logo=nintendoswitch&logoColor=white)](https://github.com/Dimasick-git/Ryzhenka)
[![экосистема все проекты](https://img.shields.io/badge/%D1%8D%D0%BA%D0%BE%D1%81%D0%B8%D1%81%D1%82%D0%B5%D0%BC%D0%B0-%D0%B2%D1%81%D0%B5%20%D0%BF%D1%80%D0%BE%D0%B5%D0%BA%D1%82%D1%8B-3e6b48?style=for-the-badge&logo=github&logoColor=white)](https://github.com/Dimasick-git/Ryzhenka#-экосистема)
[![Telegram сообщество](https://img.shields.io/badge/Telegram-%D1%81%D0%BE%D0%BE%D0%B1%D1%89%D0%B5%D1%81%D1%82%D0%B2%D0%BE-2CA5E0?style=for-the-badge&logo=telegram&logoColor=white)](https://t.me/Ryazhenkacfw)

**libryazhahand-deko** — часть **Ryazhenka CFW**, раздел «🧩 Оверлеи и библиотека».

- **Используется в:**
  - [Ryazha-clk](https://github.com/Dimasick-git/Sys-clk)
  - [Ryzhand Overlay](https://github.com/Dimasick-git/Ryazhahand-Overlay)
  - [Ryazha Status Monitor](https://github.com/Dimasick-git/Ryazha-Status-Monitor)
  - [FPSLocker](https://github.com/Dimasick-git/FPSLocker)
  - [Fizeau](https://github.com/Dimasick-git/Fizeau)
  - [EdiZon](https://github.com/Dimasick-git/EdiZon)
  - [ovlSysmodules](https://github.com/Dimasick-git/ovlSysmodules)
  - [ReverseNX-RT](https://github.com/Dimasick-git/ReverseNX-RT)
  - [RyazhTune](https://github.com/Dimasick-git/RyazhaTune)
- Карта связей и все проекты — в [хабе Ryzhenka](https://github.com/Dimasick-git/Ryzhenka#-экосистема).

EN: part of the [Ryazhenka CFW](https://github.com/Dimasick-git/Ryzhenka) ecosystem for Nintendo Switch.

<!--/RYAZHENKA-ECOSYSTEM-->
