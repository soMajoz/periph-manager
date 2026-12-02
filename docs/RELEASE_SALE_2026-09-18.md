# Release и подготовка к продаже — 18 сентября 2026

## Выполнено в release

- Удалены из Android UI вкладка `PROFILE FW`, loadouts, ручная калибровка и экспорт калибровок.
- Убраны Apex-строки E action, armor change, movement sequence, superglide, quick rope, armor idle и resolution.
- В Apex карточка показывает `ACTIVE GAME = APEX`, а не последний Rust-профиль.
- Консоль принимает и отображает только `ERROR`.
- PMFW-пакет provisioned в LittleFS-образ ESP32-S3.
- Таблица из 198 телефонных коэффициентов нормализована до 196 canonical-записей и baked в `generated_recoil_calibration.hpp`.
- В release firmware команды `U`, `X`, `Y` загрузки профильного пакета отключены.
- Release APK собран с `minifyEnabled=true`, `shrinkResources=true`, version `1.0.0` / code `100`.
- Добавлен portable `PeriphProvisioner.exe`: GUI, проверка SHA-256, выбор COM, прошивка ESP32 и ожидание RP2040 `RPI-RP2`.
- Provisioner формирует зашифрованный `.penc`-отчёт; закрытый ключ отчётов хранится вне репозитория в `%USERPROFILE%\.periph-manager\report_private_key.pem`.
- Unit-тесты Android проходят.

## Артефакты

Каталог: `release/2026-09-18/`.

Provisioner собран для удобства и целостности файлов. Пока Secure Boot/Flash Encryption не включены, он не является криптографической защитой firmware.

## Персональный bundle

После получения отчёта можно собрать комплект под конкретный Chip ID:

```powershell
.\tools\decrypt_provisioner_report.py .\device-report-XXXX.penc
.\tools\build_provisioner.ps1 -ExpectedChipId AA:BB:CC:DD:EE:FF
```

Сейчас это программная привязка. Она не заменяет Secure Boot/Flash Encryption.

Release APK сейчас unsigned: для продажи его нужно подписать постоянным keystore продавца. Не создавать новый keystore для каждого покупателя.

## Защита без сервера

Минимально приемлемая схема:

1. Подписывать APK одним постоянным Android keystore.
2. Не отдавать исходники, debug APK, PMFW отдельно и signing key.
3. Делать индивидуальный комплект на устройство:
   - серийный номер устройства;
   - QR/код заказа;
   - отдельный signed license-файл или зашитый device hash.
4. Проверять license локально в APK и в прошивке.
5. Хранить master signing key офлайн, отдельно от проекта.
6. Отдавать покупателю только release bundle и инструкцию.

Важно: без серверной проверки полностью запретить копирование APK невозможно. Реально защищается не APK, а связка `устройство + подписанная лицензия + прошивка + закрытый ключ`.

## Обязательно до продажи

- [ ] Создать production keystore и подписать `periph-manager-release.apk`.
- [ ] Включить и протестировать ESP32 Secure Boot V2 и Flash Encryption на отдельной партии. В текущем `sdkconfig` они пока не включены.
- [ ] Добавить device-bound license, если планируется продавать больше одной единицы.
- [ ] Провести smoke-test каждой платы:
  - USB;
  - BLE;
  - Rust: AK/LR/MP5/Thompson;
  - Apex: ввод, jitter, armor, переключение режима;
  - питание после перезагрузки;
  - сохранение параметров.
- [ ] Проверить прошивку на чистом устройстве без старого NVS/LittleFS.
- [ ] Проверить повторную установку APK и pairing после сброса Android.
- [ ] Хранить акт передачи, серийный номер платы и SHA-256 комплекта.

## Отложенные/рисковые места

- Secure Boot/Flash Encryption требуют очной проверки на реальном железе и могут сделать восстановление сложнее.
- Firmware upload отключён в release-прошивке; обновление выполняется только повторной физической прошивкой ESP32-S3.
- Старые archive/loadout модели остаются в кодовой совместимости, но не доступны в release UI и не используются продажным сценарием.
- Debug/экспериментальные каталоги в рабочем дереве нужно исключить из передаваемого архива.
