# Factory-дані та унікальний QR-код для MetterWoL

Інструкція описує, як ми створили для плати власний QR-код (passcode і discriminator) і записали його в розділ `fctry`. Без цього прошивка використовує стандартні тестові значення, однакові для всіх плат Espressif.

## Як це влаштовано

- QR-код (`MT:...`) і ручний код підключення кодують passcode, discriminator, VID/PID і спосіб виявлення (BLE). Вони потрібні лише в момент додавання плати в «Дім».
- На самій платі passcode не зберігається. Для перевірки зберігаються salt, кількість ітерацій і verifier (SPAKE2+), обчислені з passcode.
- Дані лежать у NVS-розділі `fctry` (namespace `chip-factory`). Прошивка читає їх, якщо ввімкнено factory-провайдер.
- Образ розділу генерує `esp-matter-mfg-tool`. Passcode і discriminator він вибирає випадково, якщо їх не задавати.
- Генерація не потребує плати: інструмент створює файли на комп'ютері, а плата потрібна лише на етапі прошивки.

## Що потрібно

- Windows із WSL2 і Ubuntu (Python 3 та `python3-venv`). Інструмент запускається в WSL, а збірка проєкту йде у Windows. Як це встановити, описано в кроці 0.
- Проєкт на ESP-IDF v6.1.1 з `espressif/esp_matter` 1.6.1 і плата ESP32-S3.
- Доступ до інтернету (для скачування тестових сертифікатів з GitHub).

## Де виконувати команди

Біля кожного кроку з командами в дужках вказано, у якому командному рядку їх запускати:

| Позначка | Де запускати |
|---|---|
| (PowerShell Windows) | звичайний PowerShell у Windows (де зазначено, від імені адміністратора) |
| (WSL Ubuntu) | консоль Ubuntu (WSL2) |
| (IDFv6.1.1) | термінал ESP-IDF v6.1.1 у Windows: «ESP-IDF PowerShell» або термінал VS Code з активованим середовищем IDF v6.1.1, у теці проєкту `D:\ESPproject\MetterWoL` |

## Крок 0. Встановлення WSL2 та Ubuntu (Windows)

Генерація йде в Linux, тому в Windows потрібна підсистема WSL2 з Ubuntu. Цей шлях описано в документації Espressif для Windows-хостів:
[Developing with the SDK (esp-matter 1.4.2)](https://docs.espressif.com/projects/esp-matter/en/release-v1.4.2/esp32c3/developing.html).
Сторінка стосується esp-matter 1.4.2 і чипа ESP32-C3, тож для нас корисний лише розділ про Windows-хост. Там сказано:

- встановити й увімкнути WSL2;
- поставити Ubuntu 20.04 або 22.04 з магазину застосунків Windows (у нас інструмент працював і на новішій Ubuntu з Python 3.14);
- у Ubuntu виконати `uname -a`: ядро має бути 5.10.60.1 або новішим, інакше оновити WSL;
- пам'ятати, що Windows не віддає COM-порти в WSL напряму, для цього потрібен usbipd-win (див. додаток);
- репозиторії та робочі файли тримати всередині WSL, а не в змонтованих теках Windows (`/mnt/c`, `/mnt/d`).

### 0.1. Встановити Ubuntu з Microsoft Store

1. Відкрийте Microsoft Store.
2. Знайдіть **Ubuntu** (видавець Canonical Group Limited) і натисніть «Отримати» / «Встановити».
3. Поки що не запускайте її: спочатку налаштуйте компоненти Windows.

### 0.2. Увімкнути компоненти Windows

1. Натисніть `Win+R`, введіть `optionalfeatures` і натисніть Enter.
2. У вікні «Компоненти Windows» позначте:
   - **Підсистема Windows для Linux** (Windows Subsystem for Linux);
   - **Платформа віртуальної машини** (Virtual Machine Platform).
3. Натисніть OK. Якщо Windows запропонує перезавантаження, можна перезавантажитись зараз і продовжити з пункту 0.3.
4. Віртуалізація має бути ввімкнена в BIOS/UEFI. Інакше WSL 2 не запуститься.

### 0.3. Оновити WSL і перевірити статус (PowerShell Windows)

1. Закрийте всі вікна PowerShell і відкрийте нове (від адміністратора).
2. Оновіть WSL (PowerShell Windows, від адміністратора):

```powershell
wsl --update
```

У документації Espressif для цього кроку вказано `wsl --upgrade`, ми використовували `wsl --update`.

3. Перезавантажте комп'ютер.
4. Після перезавантаження відкрийте PowerShell і перевірте статус (PowerShell Windows):

```powershell
wsl --status
```

У виводі версією WSL за замовчуванням має бути 2.

### 0.4. Перший запуск Ubuntu і підготовка (WSL Ubuntu)

1. Відкрийте консоль Ubuntu (з меню «Пуск»). При першому запуску вона попросить створити ім'я користувача й пароль.
2. Створіть робочу теку та оновіть систему (WSL Ubuntu):

```bash
mkdir -p ~/esp && cd ~/esp
sudo apt update && sudo apt install -y git usbutils python3 python3-venv python3-pip curl
```

Пакети `git` і `usbutils` потрібні для роботи з репозиторіями й USB (`lsusb`), а `python3-venv`, `python3-pip` і `curl` потрібні для кроків 1 і 2 цієї інструкції.

3. Перевірте ядро (WSL Ubuntu):

```bash
uname -a
```

Версія ядра має бути 5.10.60.1 або новішою.

Після цього переходьте до кроку 1. Підключати плату до WSL для генерації образу не потрібно: інструмент працює лише з файлами. USB знадобиться, якщо захочете працювати з платою (наприклад, `esptool`) просто з Ubuntu, див. додаток.

## Крок 1. Інструмент у окремому Python-середовищі (WSL Ubuntu)

```bash
python3 -m venv ~/mfg-venv
. ~/mfg-venv/bin/activate
pip install --upgrade pip
pip install esp-matter-mfg-tool
which esp-matter-mfg-tool
```

Запрошення має мати префікс `(mfg-venv)`. У кожному новому терміналі середовище активують знову: `. ~/mfg-venv/bin/activate`. Без цього буде `command not found`.

## Крок 2. Тестові сертифікати та CD (WSL Ubuntu)

Для тестових VID `0xFFF1` / PID `0x8000` потрібні публічні development-сертифікати з репозиторію connectedhomeip і Certification Declaration (CD). CD лежить усередині JSON-файлу тестових облікових даних.

```bash
mkdir -p ~/mfg-certs && cd ~/mfg-certs
B=https://raw.githubusercontent.com/project-chip/connectedhomeip/master/credentials/development/attestation
for f in Matter-Development-DAC-FFF1-8000-Cert.pem Matter-Development-DAC-FFF1-8000-Key.pem \
         Matter-Development-PAI-FFF1-noPID-Cert.pem Matter-Development-PAI-FFF1-noPID-Key.pem \
         TestCredentials-FFF1-8000.json; do curl -fL -o $f $B/$f; done

python3 - <<'EOF'
import json, binascii
j = json.load(open('TestCredentials-FFF1-8000.json'))
open('CD-FFF1-8000.der','wb').write(binascii.unhexlify(j['certification_declaration']))
EOF
ls -l CD-FFF1-8000.der      # має бути 539 байтів
```

Прапорець `-f` у `curl` обов'язковий: без нього при помилці 404 у файл потрапляє текст `404: Not Found`, який легко прийняти за сертифікат.

## Крок 3. Генерація образу (WSL Ubuntu)

Запускайте з теки `~/mfg-certs`, бо шлях до CD у образі зберігається відносно неї.

```bash
cd ~/mfg-certs
esp-matter-mfg-tool --target esp32s3 -s 0x6000 -v 0xFFF1 -p 0x8000 \
  -cd CD-FFF1-8000.der \
  --pai -c Matter-Development-PAI-FFF1-noPID-Cert.pem -k Matter-Development-PAI-FFF1-noPID-Key.pem \
  --dac-cert Matter-Development-DAC-FFF1-8000-Cert.pem --dac-key Matter-Development-DAC-FFF1-8000-Key.pem \
  --vendor-name "Home" --product-name "PC Wake-on-LAN" --serial-num ESP32-WOL-001 \
  --no-secure-cert-bin --outdir ~/mfg-out2
```

Що означають параметри:

| Параметр | Значення |
|---|---|
| `--target esp32s3` | цільовий чип |
| `-s 0x6000` | розмір образу (24 КБ), має збігатися з розміром `fctry` у `partitions.csv` |
| `-v 0xFFF1 -p 0x8000` | тестові Vendor ID і Product ID |
| `-cd` | файл Certification Declaration |
| `--pai -c -k` | сертифікат і ключ PAI |
| `--dac-cert --dac-key` | готовий development-DAC для FFF1 / 8000 |
| `--vendor-name --product-name --serial-num` | відомості про пристрій (серійний номер на кожну плату свій) |
| `--no-secure-cert-bin` | не створювати окремий розділ `esp_secure_cert`, DAC лежить у `fctry` |
| `--outdir` | куди скласти результат |

Параметри `--passcode` і `--discriminator` не вказуємо. Тоді інструмент вибирає їх випадково, і QR виходить унікальним. Значення з прикладів документації (наприклад, `19861989` і `601`) однакові в усіх, хто копіював ці приклади.

## Крок 4. Перевірка результату (WSL Ubuntu)

Результат лежить у `~/mfg-out2/fff1_8000/<UUID>/`:

- `<UUID>-partition.bin`: образ для розділу `fctry`, має бути 24576 байтів
- `<UUID>-onb_codes.csv`: колонки `qrcode`, `manualcode`, `discriminator`, `passcode`
- `<UUID>-qrcode.png`: картинка QR
- `internal/partition.csv`: що саме записано в образ

```bash
cat ~/mfg-out2/fff1_8000/*/*-onb_codes.csv
grep -E "dac-cert|pai-cert|cert-dclrn|verifier" ~/mfg-out2/fff1_8000/*/internal/partition.csv | cut -c1-60
ls -l ~/mfg-out2/fff1_8000/*/*-partition.bin
```

В `partition.csv` мають бути рядки `dac-cert`, `pai-cert`, `cert-dclrn` і `verifier`. Якщо в консолі інструмента є рядок `Do not include the device attestation certificates`, значить DAC/PAI не передано, і образ не підійде.

Скопіюйте результат у корінь проєкту у Windows, команди теж у WSL Ubuntu:

```bash
cp ~/mfg-out2/fff1_8000/*/*-partition.bin /mnt/d/ESPproject/MetterWoL/factory_fctry.bin
cp ~/mfg-out2/fff1_8000/*/*-qrcode.png    /mnt/d/ESPproject/MetterWoL/wol-qrcode.png
```

Обидва файли виключені з git правилами `*fctry*.bin` і `*qrcode*.png` у `.gitignore`, тож у репозиторій вони не потраплять.

## Крок 5. Налаштування прошивки (Windows, IDFv6.1.1)

Файли редагуються в VS Code (термінал не потрібен). У `partitions.csv` має бути розділ для factory-даних:

```
fctry,    data, nvs,     0x620000,  0x6000
```

У `sdkconfig.defaults` додайте:

```
CONFIG_ENABLE_ESP32_FACTORY_DATA_PROVIDER=y
CONFIG_ENABLE_ESP32_DEVICE_INSTANCE_INFO_PROVIDER=y
CONFIG_CHIP_FACTORY_NAMESPACE_PARTITION_LABEL="fctry"
```

Перевірте, що налаштування застосувалися (при потребі видаліть `sdkconfig` і виконайте `idf.py set-target esp32s3`), команди в IDFv6.1.1:

```powershell
Select-String -Path sdkconfig -Pattern "FACTORY_DATA_PROVIDER|FACTORY_PARTITION_DAC|FACTORY_COMMISSIONABLE|FACTORY_DEVICE_INSTANCE|FACTORY_NAMESPACE_PARTITION_LABEL"
```

Очікується п'ять рядків: `ENABLE_ESP32_FACTORY_DATA_PROVIDER=y`, `CHIP_FACTORY_NAMESPACE_PARTITION_LABEL="fctry"`, `FACTORY_PARTITION_DAC_PROVIDER=y`, `FACTORY_COMMISSIONABLE_DATA_PROVIDER=y`, `FACTORY_DEVICE_INSTANCE_INFO_PROVIDER=y`. Після цього збирайте проєкт: `idf.py build` (IDFv6.1.1).

## Крок 6. Прошивка (IDFv6.1.1)

Порт `COM4` має бути в Windows (якщо плата підключена до WSL через usbipd, у PowerShell Windows від адміністратора: `usbipd detach --busid 1-12`).

Команди нижче виконуйте в IDFv6.1.1 (`esptool` входить у середовище IDF):

```powershell
idf.py -p COM4 erase-flash
idf.py -p COM4 flash
python -m esptool --chip esp32s3 -p COM4 write-flash 0x620000 D:\ESPproject\MetterWoL\factory_fctry.bin
idf.py -p COM4 monitor
```

Команда `idf.py flash` розділ `fctry` не записує, тому образ пишеться окремим кроком. Адреса `0x620000` має збігатися з `partitions.csv`. Старий аксесуар у «Дім» видаліть заздалегідь, а налаштування WoL після `erase-flash` введіть у веб-формі знову.

## Крок 7. Перевірка і додавання в «Дім»

У моніторі в рядку BLE-реклами має бути `discriminator=` зі значенням з `onb_codes.csv`, а не стандартне `3840`. Це підтверджує, що прошивка читає factory-розділ. Потім у «Дім» додайте плату: відкрийте `wol-qrcode.png` на комп'ютері й наведіть камеру, або введіть ручний код.

Apple Home покаже попередження про несертифікований аксесуар. Це очікувано, бо DAC, PAI і CD тестові.

## Безпека та унікальність

- Унікальні для плати: passcode, discriminator, salt, verifier.
- Discriminator має 12 біт (0-4095), тому він не унікальний у світі: він лише допомагає відрізнити пристрої поруч. Захищає passcode.
- Не унікальні: VID/PID, DAC, PAI, CD. Це публічні тестові дані.
- Не публікуйте passcode, QR і ручний код. Зберігайте `wol-qrcode.png` приватно. Код потрібен лише під час додавання плати, а після цього BLE-реклама вимикається.
- Для другої плати згенеруйте окремий образ (інший `--serial-num` і нові випадкові значення). Той самий `factory_fctry.bin` на двох платах дасть однаковий QR.
- Збережіть `factory_fctry.bin` і QR: після `erase-flash` образ записується знову тим самим файлом, і QR лишається чинним.
- Щоб замінити QR: видаліть `~/mfg-out2` (WSL Ubuntu), повторіть крок 3, запишіть новий образ у `0x620000`, видаліть плату з «Дім» і додайте знову.

## Помилки, які траплялись

| Симптом | Причина і рішення |
|---|---|
| `esp-matter-mfg-tool: command not found` | не активовано `mfg-venv`: `. ~/mfg-venv/bin/activate` (WSL Ubuntu) |
| CD має 14 байтів | `curl` без `-f` зберіг `404: Not Found`. Візьміть CD з JSON (крок 2) |
| `Chip-Test-CD-Cert.der` (439 байтів) | це сертифікат підписувача, а не CD |
| У образі немає DAC/PAI | не передано `--pai` і `--dac-cert` / `--dac-key` |
| Однаковий QR на різних платах | прошито той самий образ або вказано фіксовані `--passcode` / `--discriminator` |
| Таблиця розділів не читається за `0x8000` | у проєкті вона за `0xC000` (`CONFIG_PARTITION_TABLE_OFFSET`) |
| Збірка в WSL падає в `ESP32Utils.cpp` | `esp_matter` 1.6.1 не збирається на ESP-IDF 6.3 / GCC 16. Збирайте у Windows на v6.1.1, а WSL лишайте лише для генерації |
| `CMake Error ... CMakeCache.txt ... is different` | проєкт збирали і в WSL, і у Windows. Видаліть теку `build` (IDFv6.1.1: `Remove-Item -Recurse -Force build`) |
| WSL не запускається, помилка `0x80370114` | позначте «Підсистема Windows для Linux» і «Платформа віртуальної машини» (крок 0.2), виконайте `wsl --update` (PowerShell Windows), перезавантажте ПК і перевірте віртуалізацію в BIOS/UEFI |
| `usbipd` не знайдено після встановлення | закрийте й відкрийте PowerShell заново, щоб оновився `PATH` |
| У Ubuntu немає `/dev/ttyACM0` або `/dev/ttyUSB0` | пристрій не підключено до WSL: виконайте `usbipd attach --wsl --busid <BUSID>` (PowerShell Windows) при відкритому вікні Ubuntu |
| `Permission denied` на `/dev/ttyACM0` | додайте користувача в групу `dialout` (додаток, пункт 6, WSL Ubuntu) і перезапустіть WSL |
| `COM4` зник у Windows, `idf.py` не бачить порт | плата підключена до WSL: виконайте `usbipd detach --busid <BUSID>` (PowerShell Windows, від адміністратора) |

## Додаток. Підключення плати до WSL через usbipd-win (за потреби)

WSL сам по собі не бачить COM-порти Windows напряму. Щоб прошивати або читати плату з Ubuntu (через USB-UART або рідний USB), пристрій «пробрасують» у WSL програмою usbipd-win. Для генерації factory-образу й для прошивки з Windows (`idf.py -p COM4`) це не потрібно.

1. Встановіть usbipd-win (PowerShell Windows, від адміністратора), потім закрийте й відкрийте PowerShell заново:

```powershell
winget install --interactive --exact dorssel.usbipd-win
```

2. Підключіть плату до USB і у тому ж PowerShell виведіть список пристроїв (PowerShell Windows). Знайдіть BUSID свого USB-серійного перетворювача (наприклад, CP210x, CH340 або USB JTAG/serial):

```powershell
usbipd list
```

У нас плата була видна як пристрій із VID:PID `303a:1001` (Espressif USB JTAG/serial) із BUSID `1-12`. Далі в прикладах BUSID `1-4`, підставте свій.

3. Прив'яжіть пристрій (PowerShell Windows, від адміністратора; потрібно один раз для конкретного BUSID):

```powershell
usbipd bind --busid 1-4
```

Якщо з'явиться попередження про фільтр USBPcap, який несумісний із програмою, і прив'язка не виконається, додайте `--force`. У нас прив'язка пройшла і без нього.

4. Підключіть пристрій до WSL (PowerShell Windows; вікно Ubuntu має бути відкритим):

```powershell
usbipd attach --wsl --busid 1-4
```

5. В Ubuntu (WSL Ubuntu) перевірте, що пристрій з'явився і з'явився порт `/dev/ttyUSB*` або `/dev/ttyACM*`:

```bash
lsusb
ls -l /dev/ttyUSB* /dev/ttyACM* 2>/dev/null
```

У нас з'явився `/dev/ttyACM0`.

6. Якщо при зверненні до порту `Permission denied`, додайте себе в групу `dialout` (WSL Ubuntu), потім перезапустіть WSL і підключіть пристрій знову (PowerShell Windows):

```bash
sudo usermod -aG dialout $USER
```

```powershell
wsl --shutdown
usbipd attach --wsl --busid 1-4
```

Після `wsl --shutdown` потрібно знову відкрити Ubuntu. Перевірити членство в групі можна командою `groups`.

7. Коли плата не потрібна в WSL, поверніть її Windows (PowerShell Windows). Поки вона підключена до WSL, порт `COM4` у Windows недоступний, і `idf.py -p COM4` не працюватиме (PowerShell Windows, від адміністратора):

```powershell
usbipd detach --busid 1-4
```

## Посилання

- [Developing with the SDK (esp-matter 1.4.2, Windows через WSL2)](https://docs.espressif.com/projects/esp-matter/en/release-v1.4.2/esp32c3/developing.html)
- [Production Considerations / mfg-tool (esp-matter)](https://docs.espressif.com/projects/esp-matter/en/latest/esp32s3/production.html)
