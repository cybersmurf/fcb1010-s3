# FCB1010-S3 firmware

Firmware pro Behringer FCB1010 přestavěný na ESP32-S3, pro nosnou desku v0.3: USB MIDI (bez ovladačů), 5pinové MIDI, 12 spínačů, 2 expression pedály, původní LED přes MCP23017, displej OLED, 2 spínací výstupy.

Verze 0.2. Koncepce je v `../docs/specifikace.md`, piny v `../docs/pinout.md`.

Stav: **sestavení a testy logiky ověřeny** (PlatformIO, arduino-esp32 3.3.12, deska `esp32-s3-devkitc-1`). **Na samotném DevKitu ověřeno** (29. 11. 2026, krok 1 oživování): firmware nabíhá, výpis bez chyb, Mac vidí USB MIDI `FCB1010-S3`. **Na desce zatím neběželo**, další kroky oživování podle postupu níže.

## Sestavení a nahrání

```
pio run                      # sestavit (displej 2,42" SSD1309)
pio run -e fcb1010-sh1106    # totéž pro malý displej 1,3" (SH1106)
pio run -t upload            # nahrát (kabel v konektoru "COM")
pio device monitor           # ladicí výpis, 115200 Bd
pio test -e native           # testy logiky na počítači, bez hardwaru
```

DevKit má dva konektory USB-C:

- **COM**: nahrávání a ladicí výpis
- **USB**: nativní USB, tady se deska přihlásí Macu jako MIDI zařízení `FCB1010-S3`

## Profily

| Profil | Kam posílá | Co dělá |
|---|---|---|
| 1 Logic CC | USB | spínače momentové CC 20–31 (stisk 127, puštění 0), pedály CC 85 a 86 |
| 2 MCU | USB | noty Mackie Control, LED ukazují stav z DAW; experimentální |
| 3 GX-700 | 5pinové MIDI | pedály 1–10 Program Change, UP/DOWN banka, pedál A CC 7, pedál B CC 1 |

Profil GX-700: 10 bank po 10 patchích, tedy Program Change 0–99 (patch 1–100) na kanálu 1. UP a DOWN jen listují bankou: displej bliká rozsahem (např. `41-50`) a patch se pošle až po šlápnutí na pedál. LED svítí u zvoleného patche. Když GX-700 pošle Program Change sám (změna na panelu), FCB si ho převezme. Poslední patch se pamatuje.

V profilech 1 a 3 pracuje přístroj zároveň jako rozhraní USB ↔ 5pinové MIDI: co pošle Mac na port `FCB1010-S3`, jde na MIDI OUT, a co přijde na MIDI IN, jde do Macu. Včetně SysEx, takže přes něj jde záloha a nahrání patchů GX-700. V profilu MCU je průchod vypnutý, jinak by do GX-700 tekly zprávy určené Logicu.

## Ovládání

| Akce | Jak |
|---|---|
| Menu | držet UP + DOWN 1 s |
| V menu | pedál 1–3 = profil, pedál 9 = oživovací režim, pedál 10 = kalibrace pedálů, UP nebo DOWN = zpět |
| Oživovací režim | držet tlačítko BOOT na DevKitu asi 1 s (stejně i ven) |
| Kalibrace při zapnutí | držet UP + DOWN při připojení napájení |

Kalibrace: 6 s šlapej oba pedály z dorazu na doraz, rozsahy se uloží.

Stavová LED na DevKitu: oranžová = start, červená = profil pro USB, ale počítač desku nevidí, zelená = Logic CC, modrá = MCU, žlutá = GX-700, bílá = oživovací režim.

## Oživování desky

Postupně, po každém kroku zkontrolovat výpis na sériové lince (`pio device monitor`).

1. **Jen DevKit, bez desky.** Nahrát firmware. Výpis hlásí `expander LED: NENALEZEN, displej: NENALEZEN` a `I2C: chybi pull-upy`, to je v pořádku (DevKit sám pull-upy nemá, firmware pak expander ani displej nehledá). V Audio MIDI Setup se objeví `FCB1010-S3`.
2. **DevKit v desce, osazený MCP23017, nic dalšího připojeného.** Výpis má hlásit `expander LED: ok`. Když hlásí `I2C: chybi pull-upy`, chybí nebo nejsou připojené pull-upy 4,7 kΩ na SDA a SCL. Když jen `NENALEZEN`: napájení 3,3 V, orientace obvodu, adresové piny.
3. **Displej na J5.** Pořadí pinů J5 je GND, 3V3, SCL, SDA; moduly mívají jiné, zapojit vodiči podle potisku. Po připojení se do 2 s rozsvítí.
4. **Oživovací režim** (držet BOOT). Displej ukazuje:

   ```
   TEST LED:ok USB:ok
   SW ............        spínače: 1234567890UD, tečka = nestisknuto
   A1234 B1234 O:00       surové hodnoty pedálů a stav výstupů
   DIN rx   0 smycka --   přijaté bajty MIDI a zkouška smyčkou
   ```

   - **Spínače:** každý má rozsvítit svou číslici a svou LED. Když reaguje jiná číslice, přehodit pořadí v `SWITCH_PINS`; když jiná LED, v `LED_MCP_PIN` (obojí `include/config.h`).
   - **LED:** bez stisku běží světlo po všech dvanácti výstupech (10 LED a dvě u pedálů), je vidět pořadí.
   - **Pedály:** hodnoty A a B se mají při sešlápnutí plynule měnit. Jdou-li obráceně, nastavit `PEDAL_INVERT`. Pak kalibrace.
   - **Výstupy:** UP přepíná výstup 1, DOWN výstup 2 (PhotoMOS na zadní jacky); změřit multimetrem na jacku.
   - **MIDI:** propojit kabelem MIDI OUT a MIDI IN, má naskočit `smycka ok`. Když ne a `rx` přibývá, je některý směr obrácený: zkusit `MIDI_RX_INVERT`, pak `MIDI_TX_INVERT`. Když `rx` nepřibývá, chyba je v zapojení X18.
5. **Kalibrace pedálů** z menu, pak zkouška profilů.

## Neověřeno, hlídat při oživování

- **Součástky na X13 a X14** u pedálů: buď kontrolky, nebo zdroj světla pro optické snímače pedálů. Firmware je proto nechává svítit trvale (`PEDAL_LEDS_ALWAYS_ON`). Když se ukáže, že jsou to jen kontrolky, dají se ovládat jako ostatní LED.
- **Polarita MIDI** přes původní destičku (viz bod 4).
- **Pořadí středních vodičů svazků** k předním deskám, tedy přiřazení spínačů a LED.
- **Profil MCU:** jestli Logic přijme zařízení bez úvodního handshake a pedál jako fader bez „touch“ noty.
- **GX-700:** výchozí Program Change Map a jestli přístroj Program Change sám vysílá.

## Co verze 0.2 neumí

- WS2812B (konektor J6): firmware pásek neovládá, pin drží v nule.
- Vstupy AUX (J8): čtou se jen v oživovacím režimu.
- Spínací výstupy nejsou v profilech přiřazené žádnému pedálu, ovládají se jen v oživovacím režimu.
- Dva oddělené USB porty (ovladač a rozhraní DIN).

## Kde co je

- `include/config.h`: piny, pořadí spínačů a LED, mapa CC a not, kanály, ladicí konstanty
- `src/main.cpp`: vstupy, profily, směrování MIDI, menu, oživovací režim
- `src/ui.cpp`: LED (MCP23017) a displej (U8g2) ve vlastní úloze, aby kreslení nezdržovalo spínače
- `lib/txstate/`: odchozí stav spínačů a pedálů
- `lib/midistream/`: převod proudu bajtů 5pinového MIDI na pakety USB MIDI (running status, SysEx)
- `lib/patchbank/`: volba patche po bankách
- `test/`: testy všech tří knihoven, běží na počítači
- `platformio.ini`: USB režim OTG (`ARDUINO_USB_MODE=0`), bez něj se MIDI neobjeví

## Jak je řešené, aby se nic neztratilo

- Spínač hlásí hranu okamžitě a pak se na 20 ms zamkne. Na desce je u každého vstupu RC filtr.
- Spínače a pedály se neposílají z fronty, ale jako rozdíl mezi stavem, který má protistrana znát, a stavem, který už dostala. Puštění tlačítka se tak neztratí ani při plném vysílacím FIFO.
- SysEx procházející rozhraním se nepřeruší: vlastní zprávy počkají, dokud neskončí. Nedokončený SysEx (vytažený kabel) se po 1 s zahodí.
- Z USB na 5pinové MIDI se čte jen tolik, kolik linka 31 250 Bd stihne odeslat; počítač při posílání dlouhého SysEx počká.
