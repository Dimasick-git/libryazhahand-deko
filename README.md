# Libryazhahand

**Libryazhahand** is a C++ library for Nintendo Switch Tesla overlays. It is derived from [libultrahand](https://github.com/ppkantorski/libultrahand) and includes the `libryazha` utilities, the bundled `libtesla` UI framework, and optional `libglass` rendering support.

---

## Описание

**Libryazhahand** — библиотека компонентов для оверлеев Tesla на Nintendo Switch. В репозитории находятся утилиты `libryazha`, UI-фреймворк `libtesla` и дополнительная реализация стеклянного фона `libglass`.

### Имена и пути

- Репозиторий: `libryazhahand-deko`
- Каталог утилит: `libryazha/`
- API утилит сохраняет пространство имён `ult::`.
- Каталог настроек и ресурсов на SD-карте: `sdmc:/config/ryazhahand/`.

### Возможности

- Утилиты для конфигурации, файлов, переводов, ввода, тактильной обратной связи и системной информации.
- Работа с обоями и изображениями; PNG-декодирование доступно в конфигурации сборки, использующей `IS_LAUNCHER_DIRECTIVE`.
- Воспроизведение WAV-звуков через `audout`; аудиосистема отправляет беззвучный буфер при инициализации, чтобы убрать начальную задержку первого воспроизведения.
- UI-компоненты `libtesla`, включая элементы списков и `NamedStepTrackBar`.
- Необязательный `libglass`: вывод стеклянного фона через deko3d. Инструкции и ограничения для этого режима приведены в [`libglass/README.md`](libglass/README.md).

### Структура

| Каталог/файл | Назначение |
| :--- | :--- |
| `common/` | Общие исходники, используемые библиотекой. |
| `libryazha/` | C++-утилиты и связанные публичные заголовки. |
| `libtesla/` | Включённый UI-фреймворк Tesla с изменениями проекта. |
| `libglass/` | Необязательные компоненты вывода через deko3d. |
| `ryazhahand.mk` | Makefile-фрагмент для подключения исходников и заголовков библиотеки к оверлею. |

### Подключение к оверлею

Добавьте репозиторий как субмодуль в проект оверлея:

```sh
git submodule add https://github.com/Dimasick-git/libryazhahand-deko.git lib/libryazhahand
```

В `Makefile` оверлея подключите фрагмент сборки:

```make
include $(TOPDIR)/lib/libryazhahand/ryazhahand.mk
```

`ryazhahand.mk` добавляет каталоги исходников и заголовков в `SOURCES` и `INCLUDES`. Собирайте оверлей обычным способом, принятым в его Makefile и окружении devkitPro/devkitA64.

Чтобы включить `libglass`, задайте флаг **до** строки `include`:

```make
USING_GLASS_DIRECTIVE := 1
include $(TOPDIR)/lib/libryazhahand/ryazhahand.mk
```

Режим стекла имеет дополнительные требования к Tesla/ovlloader и памяти; перед его использованием ознакомьтесь с [`libglass/README.md`](libglass/README.md).

### Лицензия и авторство

Проект распространяется по GNU GPL версии 2; текст лицензии находится в [`LICENSE`](LICENSE). Уведомления и сведения о лицензиях компонентов upstream сохранены в [`SUB_LICENSE`](SUB_LICENSE).

Авторы исходных компонентов: ppkantorski (libultrahand/Ultrahand) и WerWolv (libtesla); изменения этой версии — Dimasick-git.

<!--RYAZHENKA-ECOSYSTEM-->

## Экосистема Ryazhenka

[![Ryazhenka CFW](https://img.shields.io/badge/Ryazhenka-CFW-c55a2b?style=for-the-badge&logo=nintendoswitch&logoColor=white)](https://github.com/Dimasick-git/Ryzhenka)
[![экосистема все проекты](https://img.shields.io/badge/%D1%8D%D0%BA%D0%BE%D1%81%D0%B8%D1%81%D1%82%D0%B5%D0%BC%D0%B0-%D0%B2%D1%81%D0%B5%20%D0%BF%D1%80%D0%BE%D0%B5%D0%BA%D1%82%D1%8B-3e6b48?style=for-the-badge&logo=github&logoColor=white)](https://github.com/Dimasick-git/Ryzhenka#-экосистема)
[![Telegram сообщество](https://img.shields.io/badge/Telegram-%D1%81%D0%BE%D0%BE%D0%B1%D1%89%D0%B5%D1%81%D1%82%D0%B2%D0%BE-2CA5E0?style=for-the-badge&logo=telegram&logoColor=white)](https://t.me/Ryazhenkacfw)

**libryazhahand-deko** — часть [Ryazhenka CFW](https://github.com/Dimasick-git/Ryzhenka), в разделе «Оверлеи и библиотека».

- Используется в:
  - [Ryazha-clk](https://github.com/Dimasick-git/Sys-clk)
  - [Ryzhand Overlay](https://github.com/Dimasick-git/Ryazhahand-Overlay)
  - [Ryazha Status Monitor](https://github.com/Dimasick-git/Ryazha-Status-Monitor)
  - [FPSLocker](https://github.com/Dimasick-git/FPSLocker)
  - [Fizeau](https://github.com/Dimasick-git/Fizeau)
  - [EdiZon](https://github.com/Dimasick-git/EdiZon)
  - [ovlSysmodules](https://github.com/Dimasick-git/ovlSysmodules)
  - [ReverseNX-RT](https://github.com/Dimasick-git/ReverseNX-RT)
  - [RyazhTune](https://github.com/Dimasick-git/RyazhaTune)
- Карта связей и остальные проекты — в [хабе Ryzhenka](https://github.com/Dimasick-git/Ryzhenka#-экосистема).

EN: Part of the [Ryazhenka CFW](https://github.com/Dimasick-git/Ryzhenka) ecosystem for Nintendo Switch.

<!--/RYAZHENKA-ECOSYSTEM-->
