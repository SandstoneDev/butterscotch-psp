# butterscotch-psp

Форк [Butterscotch](https://github.com/ButterscotchRunner/Butterscotch) — открытой реимплементации
раннера GameMaker: Studio — с **PSP-бэкендом** и сборочным конвейером. Порт лежит в [`psp/`](psp/),
остальное — апстрим Butterscotch (его README сохранён как [BUTTERSCOTCH_README.md](BUTTERSCOTCH_README.md)). Исполняет байткод GameMaker Studio 1.4 (WAD16) на
реальной PSP-3000: нативный GE-рендер, логика 60 Гц с пропуском отрисовки, звук, аналоговое управление,
профайлер с RAM-логом.

**Совместимость:** разрабатывается и проверяется на общественном проекте GameMaker Studio 1.4 игры
*Hotline Miami* (2012). Сейчас полностью играбельна одна комната (метро, нижний этаж).
Проект не связан с Dennaton Games, Devolver Digital, YoYo Games или Sony и не одобрен ими.
В репозитории **нет кода и ассетов игры**: их собирает каждый на своём компьютере из своей копии.

## Что нужно

- PSP, на которой запускается homebrew (проверяем на PSP-3000). Прошивки, ключи и инструменты для
  этого репозиторий не содержит и не даёт ссылок на них.
- Linux или WSL: [pspdev](https://github.com/pspdev/pspdev) (GCC 15.2), CMake 3.16+, Ninja, Python 3.10+
  с Pillow, `patch`, `curl`, `git`, FFmpeg; .NET 8 SDK для импортёра GMX.
- Проект игры: [Pi0h1/HotlineMiami.gmx](https://github.com/Pi0h1/HotlineMiami.gmx), ревизия
  `d7dc51008f3cfe7e9dcf4def6b7b9e809a0a9362`. Его README говорит, что это **не open source**, код ©
  Dennaton Games, неформально разрешено только бесплатное некоммерческое использование. Соблюдайте эти условия.

XX
python3 scripts/build_data.py "$GMX_DIR"     # данные игры -> out/data/metro.win (остаются у вас)
./build.sh out/data/metro.win                # раннер, тесты, EBOOT и пакет psp/out/BUTTERSCOTCH_METRO_B23/
```

Скопируйте `psp/out/BUTTERSCOTCH_METRO_B23` в `ms0:/PSP/GAME/`. Пакет содержит данные из вашей копии — **не
распространяйте его.** По START раннер сохраняет `play.log` рядом с EBOOT.

## Управление

Стик — ходьба (8 исходных направлений) и прицел; удержание L — захват ближайшего к прицелу врага;
R — удар/выстрел; квадрат — подобрать/бросить; крестик (или вверх) — добивание; SELECT — рестарт;
START — выход и сохранение лога.

B23 исправляет проход врагов сквозь стены и потерю игрока (пустая сетка поиска пути); проверена на host и PPSSPP, прогон на PSP-3000 впереди.

## Производительность и документация

Замеры на реальной PSP-3000: [docs/hardware-results.md](psp/docs/hardware-results.md) (B22: 25,75 FPS,
59,99 тика/с, окна 16–38 FPS, стабильных 30 пока нет).
Для продолжения работы: [psp/docs/DEVELOPING.md](psp/docs/DEVELOPING.md), [psp/docs/ARCHITECTURE.md](psp/docs/ARCHITECTURE.md),
[psp/docs/ROADMAP.md](psp/docs/ROADMAP.md), [CONTRIBUTING.md](CONTRIBUTING.md).

## Лицензия и благодарности

Апстрим Butterscotch (всё вне `psp/`) и `psp/patches/` — AGPL-3.0 (`LICENSE`), любой собранный EBOOT
целиком под AGPL-3.0; наши файлы в `psp/` и корневые README/CONTRIBUTING/AGENTS — MIT (`psp/LICENSE`); бинарники импортёра — GPL-3.0 (UndertaleModLib). На код и ассеты игры лицензии здесь нет.
Подробности и кредиты — [psp/NOTICE.md](psp/NOTICE.md). Проект бесплатный и некоммерческий: без пожертвований,
платных сборок и рекламы.

Заметки по PSP-разработке: [SandstoneDev/psp-developer](https://github.com/SandstoneDev/psp-developer).
