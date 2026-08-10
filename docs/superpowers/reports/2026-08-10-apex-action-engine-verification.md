# Проверка Apex Action Engine — 2026-08-10

## Результат автоматической проверки

- Время фиксации: `2026-08-10T10:03:40+03:00`.
- Прошивочная цепочка Apex: `e1948c4` → `b34fb9f` → `9beb1dd`.
- Native common: `cmake --build firmware/common/build-apex` и `ctest --test-dir firmware/common/build-apex --output-on-failure` — `19/19`, ошибок нет.
- Мутационные проверки отдельно подтвердили падение runtime-теста при rope на release, двух W вместо трёх, пропущенном neutral, jitter amplitude `1`, неверной границе idle и отключённой отмене armor физическим движением.
- Desktop: `cargo test --all-targets` — exit `0`; все неигнорируемые unit/integration targets прошли. Аппаратные тесты, требующие ручного HID-ввода, остались `ignored` по их явному контракту.
- Прямой COM11: `cargo test port_bus::tests::direct_com_session_subscribes_to_events_without_runtime_polling -- --ignored --nocapture` — passed.
- Android: `gradlew testDebugUnitTest lintDebug assembleDebug` — `BUILD SUCCESSFUL`.
- RP2040: `cmake --build firmware/rp2040_mouse_bridge/build` — exit `0` (`ninja: no work to do`). Дескрипторы и UART-пакеты не менялись.
- ESP32-S3: ESP-IDF `5.5.5`, `usb_host_hid 1.2.0`, `usb 1.5.0`; clean build и повторный build — exit `0`, новых предупреждений нет.
- `idf.py -C firmware/esp32s3_controller -p COM11 flash` — exit `0`; ESP32-S3 определён, все четыре flash-области записаны и проверены, выполнен hard reset.
- Android APK установлен через ADB Wi-Fi на `192.168.1.222:5555`: `versionName=0.1.0`, `versionCode=1`.

## Артефакты

- `esp32s3_controller.bin` SHA-256: `9894634E288EEF718A996DA9A84795340862900C3AF5E71CD5B0BEFCBEC97FB6`.
- `app-debug.apk` SHA-256: `5A7E4F684A7F1902C466178DD73A5F741DC72D4C8A352B732536EA27EF0F2644`.
- Прошитый firmware-код соответствует commit `9beb1ddb5af5216f7d4345ab9195750cf48d8887`; пометка app descriptor `-dirty` появилась только из-за незакоммиченных на момент сборки client/test/report файлов, не входящих в ESP firmware target.

## Живой COM11-контракт после прошивки

`T`:

```text
PM1 RUNTIME game=APEX input=MOUSE enabled=1 streaming=0 active= crouch=0 k_crouch=0 k_ads=0 kin_last_us=0 kin_max_us=0 kin_late=0 kin_ticks=0
```

`L`:

```text
PM1 PARAMS 17
c1.f06 1
c1.f07 1
c1.f08 1
c1.f09 1
c1.f10 1
c1.f11 1
c1.f12 Mouse 4
c1.f13 Mouse 5
c1.f14 Caps Lock
c1.f15 Scroll Lock
c1.f16 Left Shift
c1.f17 E
c1.f18 Space
c1.f19 W
c1.f20 Wheel Up
c1.f21 20
c1.f22 2560x1440
PM1 PARAMS END
```

Критичные поля `H`:

```text
ready=1 active=1 addr=2 buttons=5
kbd_active=1 kbd_addr=3 kbd_sources=3
open_fail=0 start_fail=0 transfer_err=0
mouse_q_drop=0 keyboard_q_drop=0
max_age_us=426
boot_recovery=2 boot_retries=0 boot_recovery_fail=0
hid_tx_ready=1 hid_link_ready=1 hid_probe_attempts=1
ble_radio=1 ble_sync=1 ble_adv=1 ble_conn=0
```

Полный снимок также показал `detaches=0`, `transfer_recover_fail=0`, `unsupported_reports=0`, `ble_rx_drop=0`, `ble_event_drop=0`, `ble_security_reject=0`.

## Подтверждённые свойства реализации

- Чип всегда возвращает эффективные `c1.f06..c1.f22`; Android и desktop не подставляют Apex-состояние вместо чипа.
- Android не создаёт команду из отсутствующего Apex-поля: до снимка с чипа UI показывает `—`, а не локальный bind, resolution или checkbox default.
- Jitter объединяется с текущим физическим отчётом и не создаёт второй поток 1000 Hz.
- Mouse/keyboard physical reports обслуживаются раньше scheduled output.
- X1/X2, superglide и quick-rope работают через один deadline scheduler с полными 8-byte keyboard states и обязательным neutral.
- Armor использует реальное elapsed idle-время, 10 ms start delay, четыре буквальных перемещения, click down/up, Tab и scaling `4/3` для 1440p.
- Физическое движение отменяет armor и нейтрализует generated mouse/keyboard state; reset, disconnect и выход из Apex также освобождают generated state.
- Старые `apex_runtime_take_mouse_delta`, `stationary_reports`, `armor_idle_reports`, `ACTION_ARMOR_E`, JSON vectors и дублирующая desktop-таблица удалены.

## Ручная приёмка — ожидает пользователя

Эти пункты намеренно не отмечены как пройденные без физического действия:

- Android подключается по BLE и после refresh показывает все девять биндов из приведённого `L`.
- Corsair Sabre Pro сохраняет движение/кнопки, Bloody Naraka Bladepoint Edition — непрерывный ввод и LED-индикаторы.
- Jitter виден только при master enable, включённом toggle и одновременных LMB+RMB.
- X1 повторяет E до release; X2 повторяет Space/Shift/W; Wheel Up выполняет superglide; Shift+E выполняет quick rope.
- Armor после E release выполняет четыре move/click и Tab; физическое движение в любой момент немедленно отменяет последовательность.
- Повторные Apex ↔ Rust переключения не оставляют зажатых кнопок или клавиш.

Если любой ручной пункт не совпадёт, нужны название действия, наблюдаемый результат и состояние `phase/jitter/armor` в Android или desktop console в момент сбоя.
