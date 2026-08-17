# Rust-модули: постоянные нюансы

Этот файл фиксирует детали, которые нельзя восстанавливать по памяти при
дальнейших изменениях desktop/Android управляющего ПО.

## Источник истины

Матрица взята из установленного RustDedicated через
`ItemManager`/`ItemContainer.CanAcceptItem`, а не из старых списков UI. Текущая
проверенная сборка: `2632.287.1` (2026-08-07). Сводная матрица находится в
`tools/rust-module-compatibility.json`; capability-флаги в PMFW генерируются из
неё скриптом `tools/sync_rust_pmfw.py`.

## Simple Handmade Sight

В текущем bundle игры нет отдельного `weapon.mod.handmade.sight`. Актуальный
item находится в `Bundles/items/weapon.mod.simplesight.json`:

- shortname: `weapon.mod.simplesight`;
- игровое имя: `Simple Handmade Sight`;
- PMFW capability bit: `1 << 1` (`SIMPLE_SIGHT`).

Поэтому legacy-бит `HANDMADE` (`1 << 5`) не выставляется. В интерфейсе нужно
показывать `Simple Handmade Sight`, а не считать этот item удалённым или
добавлять второй самостоятельный Handmade-модуль.

Контроллер принимает оба значения (`Simple Sight` для старых клиентов и
`Simple Handmade Sight` для текущего UI), а также старый alias `Handmade`, и
сводит их к одному `SIMPLE_SIGHT`. В UI отображается только один пункт:
`Simple Handmade Sight`.

`weapon.mod.small.scope` — это не отдельный «Small Scope» в терминологии игры,
а item с именем `8x Zoom Scope`. `weapon.mod.8x.scope` — отдельный
`Variable Zoom Scope` с переменным увеличением. Старые строки `Small Scope`,
`X8 Scope` и `X16 Scope` сохраняются только как aliases для совместимости.

## Идентификаторы профилей

PMFW хранит канонические ID без дефисов: `AK47`, `LR300`, `T1_SMG`. Runtime,
старые архивы и Android могут прислать человекочитаемые варианты `AK-47`,
`LR-300`, `T1 SMG`. Перед сопоставлением профиля нормализовать ID:
убрать пробелы, `_` и `-`, сравнивать без учёта регистра. Иначе capability-флаги
не попадут в карточку оружия, и прицелы будут ошибочно скрыты.

## Комбинации

- одновременно выбирается один прицел и один дульный модуль;
- Burst Module и Gas Compression взаимоисключающие;
- `weapon.mod.8x.scope` — variable zoom и даёт варианты X8/X16;
- старый `weapon.mod.handmade.sight` в текущей версии игры не добавлять.

## Поведение приложений

Desktop отбрасывает полный, но устаревший PMFW по capability-маскам и при
следующей синхронизации заменяет его актуальным пакетом. Android для известных
профилей применяет матрицу как канонический набор, чтобы старый PMFW не скрывал
совместимые модули до синхронизации контроллера.

После изменения capability-матрицы проверять:

```text
cargo test --lib
cargo test --bin periph_manager profile_engine::tests:: -- --nocapture
android\gradlew.bat :app:testDebugUnitTest --no-daemon
```
