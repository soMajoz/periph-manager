# Бесплатная подпись APK

Платить за подпись APK не нужно. Платная регистрация требуется только для публикации в Google Play.

## 1. Создать production keystore один раз

```powershell
keytool -genkeypair -v `
  -keystore "$env:USERPROFILE\.android\periph-manager-release.jks" `
  -alias periph-manager `
  -keyalg RSA -keysize 4096 -validity 10000
```

Пароль keystore и пароль ключа хранить офлайн. Файл `.jks` не коммитить и не передавать покупателю.

## 2. Собрать release APK

```powershell
cd E:\PycharmProjects\periph_manager\android
.\gradlew.bat :app:assembleRelease
```

Gradle создаёт unsigned APK:

```text
app\build\outputs\apk\release\app-release-unsigned.apk
```

## 3. Выровнять и подписать

```powershell
$bt = "$env:LOCALAPPDATA\Android\Sdk\build-tools\35.0.0"
$unsigned = "app\build\outputs\apk\release\app-release-unsigned.apk"
$aligned = "$env:TEMP\periph-manager-aligned.apk"
$signed = "E:\PycharmProjects\periph_manager\release\periph-manager-release.apk"

& "$bt\zipalign.exe" -p -f 4 $unsigned $aligned
& "$bt\apksigner.bat" sign `
  --ks "$env:USERPROFILE\.android\periph-manager-release.jks" `
  --ks-key-alias periph-manager `
  --out $signed $aligned

& "$bt\apksigner.bat" verify --verbose $signed
```

Для последующих обновлений APK обязательно использовать тот же keystore и alias. Иначе Android потребует удалить старую версию приложения.

## Тестовая подпись

Для локального тестирования можно использовать стандартный debug-keystore Android. Такой APK нельзя продавать:

```powershell
& "$bt\apksigner.bat" sign `
  --ks "$env:USERPROFILE\.android\debug.keystore" `
  --ks-key-alias androiddebugkey `
  --ks-pass pass:android `
  --key-pass pass:android `
  --out "$env:TEMP\periph-manager-test-signed.apk" `
  $aligned
```
