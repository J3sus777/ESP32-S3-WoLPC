# Factory-дані та унікальний QR-код для ESP32-C3

Процедура та сама, що й для ESP32-S3: повна інструкція з підготовкою WSL, сертифікатами й типовими помилками —
у [../PCWoL-ESP32-S3/FACTORY_DATA.md](../PCWoL-ESP32-S3/FACTORY_DATA.md). Тут лише те, що відрізняється для C3.

| Що | ESP32-S3 | ESP32-C3 SuperMini |
|---|---|---|
| `--target` | `esp32s3` | `esp32c3` |
| Серійний номер | `ESP32-WOL-001` | `ESP32-WOL-002` |
| Адреса `fctry` | `0x620000` | `0x3E0000` |
| Розмір `fctry` | `0x6000` | `0x6000` |
| COM-порт | COM4 | COM6 |

Образ для C3 генерується окремо: той самий `factory_fctry.bin` на двох платах дасть однаковий QR.

## Генерація (WSL Ubuntu)

Сертифікати й CD — ті самі, що для S3 (`~/mfg-certs`, крок 2 інструкції S3).

```bash
. ~/mfg-venv/bin/activate
cd ~/mfg-certs
esp-matter-mfg-tool --target esp32c3 -s 0x6000 -v 0xFFF1 -p 0x8000 \
  -cd CD-FFF1-8000.der \
  --pai -c Matter-Development-PAI-FFF1-noPID-Cert.pem -k Matter-Development-PAI-FFF1-noPID-Key.pem \
  --dac-cert Matter-Development-DAC-FFF1-8000-Cert.pem --dac-key Matter-Development-DAC-FFF1-8000-Key.pem \
  --vendor-name "Home" --product-name "PC Wake-on-LAN" --serial-num ESP32-WOL-002 \
  --no-secure-cert-bin --outdir ~/mfg-out-c3
```

Ця версія інструмента може проігнорувати `--outdir` і покласти результат у `~/mfg-certs/out/fff1_8000/<UUID>/`.
Шлях видно в рядку `Generated output files at:` у виводі. Копію результату збережено в `~/mfg-out-c3/<UUID>/`.

Перевірка і копіювання в проєкт (WSL Ubuntu, `D` — тека з результатом):

```bash
grep -E "dac-cert|pai-cert|cert-dclrn|verifier" $D/internal/partition.csv | cut -c1-45
cp $D/*-partition.bin /mnt/d/ESPproject/MetterWoL/PCWoL-ESP32-C3/factory_fctry.bin
cp $D/*-qrcode.png    /mnt/d/ESPproject/MetterWoL/PCWoL-ESP32-C3/wol-c3-qrcode.png
cp $D/*-onb_codes.csv /mnt/d/ESPproject/MetterWoL/PCWoL-ESP32-C3/wol-c3-onb_codes.csv
```

Усі три файли виключені з git (`*fctry*.bin`, `*qrcode*.png`, `*onb_codes*.csv`). Не публікуйте QR, ручний код і passcode.

## Прошивка (Windows, ESP-IDF v6.1.1)

```powershell
cd D:\ESPproject\MetterWoL\PCWoL-ESP32-C3
idf.py -p COM6 erase-flash          # лише для нової плати; стирає і fctry
idf.py -p COM6 flash
python -m esptool --chip esp32c3 -p COM6 write-flash 0x3E0000 factory_fctry.bin
```

Одразу після `erase-flash` запис іноді падає з `Failed to start stub flasher`. Тоді прошийте без скидання з теки `build`:

```powershell
cd build
python -m esptool --chip esp32c3 -p COM6 --before default-reset --after no-reset write-flash "@flash_args"
cd ..
python -m esptool --chip esp32c3 -p COM6 --before no-reset --after hard-reset write-flash 0x3E0000 factory_fctry.bin
```

У лозі має бути `discriminator=` зі значенням з `wol-c3-onb_codes.csv`, а не стандартне `3840`.
