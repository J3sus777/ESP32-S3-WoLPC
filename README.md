# MetterWoL

Перемикач Matter для Apple Home, який вмикає ПК через Wake-on-LAN.

Плата ESP32-S3 підключається до Wi-Fi і з'являється в Home як розетка (Matter On/Off Plug-in Unit).
Коли перемикач вмикають, плата надсилає ПК Magic Packet. Стан перемикача береться з ping:
якщо ПК відповідає, у Home він показаний увімкненим.

## Можливості

- **Wake-on-LAN.** Magic Packet надсилається на загальну широкомовну адресу, на широкомовну адресу підмережі й напряму на IP ПК.
- **Стан ПК за ping.** Плата пінгує ПК кожні 5 с. ПК вважається вимкненим після 3 невдалих спроб поспіль.
  Ще 20 с після WoL перемикач показує «увімкнено», поки ПК завантажується.
- **Вимкнення ПК не підтримується.** Якщо вимкнути перемикач у Home, а ПК ще відповідає на ping, перемикач знову покаже «увімкнено».
- **Веб-сторінка налаштувань** (`http://<IP плати>/`): IP, MAC і UDP-порт ПК, кнопка тестового WoL.
  Доступ захищений паролем (HTTP Basic auth). Поки пароль не задано, сторінка відкрита для всіх і показує попередження.
- **Скидання до заводських налаштувань.** Якщо утримувати кнопку BOOT (GPIO0) 5 с, плата стирає дані Matter і налаштування WoL та перезавантажується.
- **Повторне додавання.** Якщо пристрій видалили з усіх екосистем, на 5 хв відкривається вікно для повторного додавання через Wi-Fi.

## Залежності

### Обладнання
- ESP32-S3 N16R8 (16 МБ flash, 8 МБ Octal PSRAM).
- Хаб Apple Home з підтримкою Matter (HomePod або Apple TV).

### Програмне забезпечення
- ESP-IDF **v6.1.1**, встановлений через EIM у Windows.
  Збирати тільки в Windows через `idf.py`, не в WSL: `esp_matter` 1.6.1 не збирається в WSL на новіших ESP-IDF / GCC.
- Лише для генерації заводських даних: WSL2 з Ubuntu і `esp-matter-mfg-tool` (у Python venv).
  Див. [FACTORY_DATA.md](FACTORY_DATA.md).
- Компоненти, які завантажує IDF Component Manager (версії зафіксовані в `dependencies.lock`):

  | Компонент | Версія |
  |---|---|
  | `espressif/esp_matter` | 1.6.1 |
  | `espressif/mdns` | 1.15.1 |
  | `espressif/esp_secure_cert_mgr` | 2.9.4 |
  | `espressif/esp_encrypted_img` | 2.7.0 |
  | `espressif/esp_delta_ota` | 1.1.4 |
  | `espressif/cjson` | 1.7.19~2 |

  Безпосередньо в `main/idf_component.yml` вказано лише `esp_matter`. Решта компонентів підтягується разом із ним.
- Компоненти ESP-IDF, від яких залежить `main`:
  `esp_http_server`, `nvs_flash`, `esp_netif`, `esp_event`, `esp_timer`, `lwip`, `esp_wifi`, `esp_driver_gpio`, `mbedtls`.

### Налаштування ПК
- Wake-on-LAN увімкнений у BIOS/UEFI і в драйвері мережевої карти.
- У Windows вимкнений «Швидкий запуск», інакше ПК може не прокидатися з повністю вимкненого стану (S5).
- У брандмауері Windows дозволений вхідний ICMPv4 Echo Request. Без цього плата завжди бачитиме ПК вимкненим.
- За ПК закріплена IP-адреса в DHCP роутера.

## Структура

```
main/
  main.cpp          запуск, Matter endpoint, обробка подій Matter
  wol.cpp           відправка Magic Packet
  pc_monitor.cpp    ping ПК і синхронізація стану в Matter
  settings.cpp      налаштування і пароль у NVS (namespace wol_cfg)
  web_cfg.cpp       веб-сторінка налаштувань
  reset_button.cpp  кнопка BOOT: factory reset
partitions.csv      таблиця розділів (2 слоти OTA по 3 МБ, nvs, fctry)
sdkconfig.defaults  налаштування проєкту (sdkconfig генерується з них)
FACTORY_DATA.md     як згенеровано і прошито заводські дані Matter (fctry)
```

## Збирання

У PowerShell:

```powershell
. C:\Espressif\tools\Microsoft.v6.1.1.PowerShell_profile.ps1
cd D:\ESPproject\MetterWoL
idf.py build
idf.py -p COMx flash monitor
```

Не редагуйте `sdkconfig` вручну: усі налаштування тримайте в `sdkconfig.defaults` і `sdkconfig.defaults.esp32s3`.
Зміни в defaults не потрапляють в уже наявний `sdkconfig`. Щоб їх застосувати, видаліть `sdkconfig`, і `idf.py` згенерує його заново.

## Заводські дані Matter (розділ `fctry`)

Сертифікат пристрою (DAC), дані для додавання (discriminator, passcode) та інформація про пристрій
читаються з розділу `fctry` (`CONFIG_FACTORY_PARTITION_DAC_PROVIDER`, `CONFIG_FACTORY_COMMISSIONABLE_DATA_PROVIDER`).

Образ розділу згенеровано в WSL через `esp-matter-mfg-tool` і прошито на плату за адресою `0x620000`.
Покрокова інструкція, параметри генерації та типові помилки описані в [FACTORY_DATA.md](FACTORY_DATA.md).

| Що | Значення |
|---|---|
| VID / PID | `0xFFF1` / `0x8000` (тестові, збігаються з `CONFIG_DEVICE_VENDOR_ID` / `CONFIG_DEVICE_PRODUCT_ID`) |
| DAC, PAI, CD | публічні development-сертифікати з репозиторію connectedhomeip |
| Vendor / Product / Serial | `Home` / `PC Wake-on-LAN` / `ESP32-WOL-001` |
| Passcode, discriminator | випадкові, унікальні для цієї плати |
| `esp_secure_cert` | не використовується (`--no-secure-cert-bin`), DAC лежить у `fctry` |

Що важливо знати:

- **Унікальний лише код підключення.** Passcode, discriminator, salt і verifier згенеровані для цієї плати.
  DAC, PAI і CD тестові та однакові для всіх, тому Apple Home покаже попередження про несертифікований аксесуар. Це очікувано.
- **Файли лежать у корені проєкту, але виключені з git** (`.gitignore`: `*fctry*.bin`, `*qrcode*.png`):
  образ `factory_fctry.bin` і QR-код `wol-qrcode.png`
  (оригінали в WSL: `~/mfg-out2/fff1_8000/<UUID>/`, разом з `onb_codes.csv`).
  Не публікуйте QR, ручний код і passcode та не додавайте їх у git.
- **`idf.py flash` не записує `fctry`, а `idf.py erase-flash` стирає його.** Після стирання запишіть той самий образ знову,
  і QR лишиться чинним:
  `python -m esptool --chip esp32s3 -p COM4 write-flash 0x620000 factory_fctry.bin` (з теки проєкту).
  Налаштування WoL після `erase-flash` теж треба ввести на веб-сторінці заново.
- **Скидання кнопкою BOOT** стирає лише дані Matter і налаштування WoL, розділ `fctry` залишається.
- **Перевірка:** у лозі монітора discriminator має бути значенням з `onb_codes.csv`, а не стандартним `3840`.
- **Друга плата** потребує окремого образу (інший `--serial-num`, нові випадкові коди). Той самий образ на двох платах дасть однаковий QR.
