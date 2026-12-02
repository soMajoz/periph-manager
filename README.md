# Peripheral Manager

Набор программ для настройки и синхронизации USB-периферии на базе ESP32-S3:
desktop-приложение на Rust, Android-клиент и прошивки для контроллеров.

## Состав репозитория

| Каталог | Назначение |
| --- | --- |
| `src/` | Desktop-приложение на Rust (egui/eframe): синхронизация устройств, профили, журналы, CLI-консоль |
| `android/` | Android-клиент (Kotlin): подключение к ESP32 по USB-serial, чтение и запись настроек, управление профилями |
| `firmware/esp32s3_controller/` | Прошивка ESP32-S3 (ESP-IDF, C++): источник истины для состояния и конфигурации |
| `firmware/esp32s3_usb_host_test/` | Тестовая прошивка USB-host на ESP32-S3 |
| `firmware/rp2040_mouse_bridge/` | Прошивка моста на RP2040 |
| `firmware/common/` | Общий C-код, используемый прошивками |
| `firmware/profile_packages/` | Пакеты профилей `.pmfw` |
| `tools/` | Вспомогательные скрипты: генерация таблиц, упаковка релиза, provisioner, разбор отчётов |
| `docs/` | Заметки по архитектуре, тестам оборудования и подготовке релиза |

## Архитектура

ESP32-S3 хранит настройки и текущее состояние. Desktop и Android работают как
удалённые контроллеры: после подключения читают состояние с устройства,
отправляют изменения и ждут подтверждения от прошивки. Клиенты сами
состояние не хранят как источник истины.

Подробнее см. [docs/AI_HANDOFF_2026-08-13.md](docs/AI_HANDOFF_2026-08-13.md) и
[android/README.md](android/README.md).

## Сборка

### Desktop (Rust)

Требуется стабильный Rust toolchain и Windows (используются `hidapi` с
`windows-native` и `winreg`).

```powershell
cargo build --release
cargo test
```

### Android

```powershell
cd android
.\gradlew.bat testDebugUnitTest
.\gradlew.bat assembleDebug
```

Для релизной сборки см. [docs/ANDROID_SIGNING_RU.md](docs/ANDROID_SIGNING_RU.md).
Файлы keystore в репозиторий не коммитятся.

### Прошивки

Прошивки собираются через ESP-IDF (ESP32-S3) и PlatformIO/SDK (RP2040).
Скрипты прошивки находятся в `firmware/esp32s3_controller/`.

## Статус

Проект в активной разработке. Репозиторий приватный.
