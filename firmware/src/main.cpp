// FCB1010-S3: firmware 0.2 pro Behringer FCB1010 prestaveny na ESP32-S3
// (nosna deska v0.3).
//
// USB MIDI (class compliant), 5pinove MIDI, 12 spinacu, 2 expression pedaly,
// puvodni LED pres MCP23017, displej OLED, 2 spinaci vystupy.
//
// Profily (uklada se do NVS):
//   1 Logic CC  (USB)  momentove CC, Logic Learn
//   2 MCU       (USB)  noty Mackie Control + zpetna vazba na LED [experimentalni]
//   3 GX-700    (DIN)  Program Change po bankach, pedaly CC
// Ovladani:
//   drzet UP + DOWN 1 s        -> menu: pedal 1-3 profil, 9 test, 10 kalibrace
//   drzet BOOT na DevKitu      -> ozivovaci rezim (test) a zpet
//   pri zapnuti drzet UP+DOWN  -> kalibrace pedalu
//
// Ladici vypis jde na UART0 (konektor "COM" na DevKitu), MIDI na konektor "USB".

#include <Arduino.h>
#include <Preferences.h>
#include "USB.h"
#include "USBMIDI.h"
#include "tusb.h"
#include "driver/uart.h"
#include "config.h"
#include "txstate.h"
#include "midistream.h"
#include "patchbank.h"
#include "ui.h"

#if ARDUINO_USB_MODE
#error "USB musi bezet v rezimu OTG/TinyUSB (ARDUINO_USB_MODE=0), viz platformio.ini"
#endif

enum Profile : uint8_t { PROFILE_CC = 0, PROFILE_MCU = 1, PROFILE_GX = 2, PROFILE_COUNT };
enum RunState : uint8_t { RUN_NORMAL, RUN_MENU, RUN_DIAG };

static const char *const PROFILE_NAME[PROFILE_COUNT] = {"Logic CC", "MCU", "GX-700"};

static USBMIDI MIDI("FCB1010-S3");
static Preferences prefs;

static Profile profile = PROFILE_CC;
static RunState runState = RUN_NORMAL;
static bool usbMounted = false;

// --- spinace ---------------------------------------------------------------
struct SwitchState {
    bool pressed = false;
    uint32_t lastEdge = 0;  // millis() posledni prijate hrany
};
static SwitchState sw[NUM_SWITCHES];
static const char *lastEventName = "";

// --- pedaly ----------------------------------------------------------------
struct PedalState {
    uint16_t calMin = 300;
    uint16_t calMax = 3700;
    float filtered = 0;
    float rawAtLastSend = -10000;
    int16_t lastValue = -1;
};
static PedalState pedal[NUM_PEDALS];

// --- LED a vystupy ---------------------------------------------------------
static bool ledFeedback[NUM_PATCH_SWITCHES];  // stav poslany z DAW
static bool outState[2];

// --- profil GX-700 ---------------------------------------------------------
static PatchBank bank;
static bool patchDirty = false;
static uint32_t patchChangedAt = 0;

// --- ozivovaci rezim -------------------------------------------------------
static uint32_t dinRxBytes = 0;
static uint32_t diagLoopOkAt = 0;
static bool diagLoopSeen = false;
static uint8_t diagLoopSeq = 0;

// ---------------------------------------------------------------------------
static inline bool readSwitchRaw(uint8_t i) {
    return digitalRead(SWITCH_PINS[i]) == LOW;
}

static uint16_t readAdc(uint8_t pin) {
    uint32_t sum = 0;
    for (uint8_t n = 0; n < PEDAL_OVERSAMPLE; n++) sum += analogRead(pin);
    return sum / PEDAL_OVERSAMPLE;
}

static void statusLed(uint8_t r, uint8_t g, uint8_t b) {
#ifdef RGB_BUILTIN
    if (STATUS_LED_ENABLED) rgbLedWrite(RGB_BUILTIN, r, g, b);
#endif
}

static void setOut(uint8_t i, bool on) {
    outState[i] = on;
    digitalWrite(OUT_PINS[i], on ? HIGH : LOW);
}

// ---------------------------------------------------------------------------
// MIDI: smerovani
//
// V profilech Logic CC a GX-700 funguje pristroj zaroven jako rozhrani
// USB <-> DIN. V profilu MCU ne: jadro dava jen jeden USB port a do GX-700 by
// tekly zpravy urcene Logicu.
//
// SysEx se nesmi prerusit vlozenou zpravou. Vlastni zpravy proto cekaji,
// dokud pruchozi SysEx stejnym smerem neskonci.
// ---------------------------------------------------------------------------
static inline bool interfaceEnabled() { return profile != PROFILE_MCU && runState != RUN_DIAG; }

template <uint8_t N>
struct PacketQueue {
    MidiPacket buf[N];
    uint8_t head = 0, count = 0;
    bool empty() const { return count == 0; }
    bool full() const { return count == N; }
    bool push(const MidiPacket &p) {
        if (full()) return false;
        buf[(uint8_t)(head + count) % N] = p;
        count++;
        return true;
    }
    const MidiPacket &front() const { return buf[head]; }
    void pop() {
        head = (uint8_t)(head + 1) % N;
        count--;
    }
    void clear() { head = count = 0; }
};

static TxState txUsb;                 // spinace a pedaly -> USB (profily CC, MCU)
static TxState txDin;                 // pedaly -> DIN (profil GX-700)
static PacketQueue<16> dinOwnQueue;   // vlastni jednorazove zpravy -> DIN (Program Change)
static PacketQueue<128> usbFromDin;   // DIN -> USB (rozhrani)
static DinToUsb dinParser;
static bool usbSysexToDin = false;    // z USB na DIN prave tece SysEx
static uint32_t usbSysexAt = 0;
static uint32_t dinByteAt = 0;
static uint32_t droppedToUsb = 0;

static bool writeUsbPacket(const MidiPacket &p) {
    midiEventPacket_t e = {p.header, p.b1, p.b2, p.b3};
    return MIDI.writePacket(&e);  // false = FIFO plne, zkusi se v dalsim pruchodu
}

// Vlastni zprava na USB: ceka, dokud z DIN na USB tece SysEx nebo fronta.
static bool writeOwnUsb(const MidiPacket &p) {
    if (dinParser.inSysex() || !usbFromDin.empty()) return false;
    return writeUsbPacket(p);
}

static void dinWriteRaw(const MidiPacket &p) {
    const uint8_t b[3] = {p.b1, p.b2, p.b3};
    Serial1.write(b, usbPacketLength(p.header));
}

static inline bool dinFree() { return !usbSysexToDin && Serial1.availableForWrite() >= 3; }

// Vlastni zprava na DIN se stavem (pedaly): kdyz to nejde, zkusi se priste.
static bool writeOwnDin(const MidiPacket &p) {
    if (!dinFree() || !dinOwnQueue.empty()) return false;
    dinWriteRaw(p);
    return true;
}

// Vlastni jednorazova zprava na DIN (Program Change): do fronty.
static void sendOwnDin(const MidiPacket &p) {
    if (!dinOwnQueue.push(p)) Serial.println("DIN: fronta vlastnich zprav je plna, zprava zahozena");
}

struct UsbEncoder {
    bool switchPacket(uint8_t i, bool pressed, MidiPacket &p) const {
        if (i >= NUM_SWITCHES) return false;
        const SwitchMap &m = SWITCH_MAP[i];
        if (profile == PROFILE_CC) {
            if (!pressed && !CC_SEND_RELEASE) return false;
            p = ccPacket(MIDI_CHANNEL, m.cc, pressed ? 127 : 0);
            return true;
        }
        if (profile != PROFILE_MCU || m.mcuNote == 0xFF) return false;
        // MCU: tlacitko = Note On, stisk velocity 127, pusteni velocity 0 (kanal 1)
        p = noteOnPacket(1, m.mcuNote, pressed ? 127 : 0);
        return true;
    }
    bool pedalPacket(uint8_t i, uint8_t value, MidiPacket &p) const {
        if (i >= NUM_PEDALS) return false;
        if (profile == PROFILE_CC) {
            p = ccPacket(MIDI_CHANNEL, PEDAL_CC[i], value);
            return true;
        }
        if (profile != PROFILE_MCU || i != 0) return false;
        // MCU: pedal A = master fader (pitch bend na kanalu 9, 14 bitu). Experimentalni.
        p = pitchBendPacket(9, (uint16_t)((uint32_t)value * 16383UL / 127UL));
        return true;
    }
};

struct GxEncoder {
    bool switchPacket(uint8_t, bool, MidiPacket &) const { return false; }
    bool pedalPacket(uint8_t i, uint8_t value, MidiPacket &p) const {
        if (i >= NUM_PEDALS) return false;
        p = ccPacket(GX_CHANNEL, GX_PEDAL_CC[i], value);
        return true;
    }
};

// Zpetna vazba z DAW: MCU posila stav LED tlacitek jako Note On (velocity 0 =
// zhasnuto). V profilu CC se stejne chova CC se shodnym cislem.
static void handleUsbFeedback(const midiEventPacket_t &p) {
    if (profile == PROFILE_GX) return;
    const uint8_t status = p.byte1 & 0xF0;
    const bool isNote = (status == 0x90 || status == 0x80);
    const bool isCc = (status == 0xB0);
    if (!isNote && !isCc) return;
    const bool on = (status != 0x80) && p.byte3 > 0;
    for (uint8_t i = 0; i < NUM_PATCH_SWITCHES; i++) {
        const bool match = (profile == PROFILE_MCU) ? (isNote && SWITCH_MAP[i].mcuNote == p.byte2)
                                                    : (isCc && SWITCH_MAP[i].cc == p.byte2);
        if (match) ledFeedback[i] = on;
    }
}

static void pollUsbIn(uint32_t now) {
    midiEventPacket_t p;
    for (;;) {
        // Kdyz DIN nestiha (31 250 Bd), paket se z USB necte a pocitac pocka.
        if (interfaceEnabled() && Serial1.availableForWrite() < 3) break;
        if (!MIDI.readPacket(&p)) break;
        handleUsbFeedback(p);
        if (!interfaceEnabled()) continue;
        const uint8_t n = usbPacketLength(p.header);
        if (n == 0) continue;
        const uint8_t b[3] = {p.byte1, p.byte2, p.byte3};
        Serial1.write(b, n);
        if (usbPacketSysexContinues(p.header)) {
            usbSysexToDin = true;
            usbSysexAt = now;
        } else if (usbPacketSysexEnds(p.header)) {
            usbSysexToDin = false;
        }
    }
    if (usbSysexToDin && now - usbSysexAt > SYSEX_TIMEOUT_MS) usbSysexToDin = false;
}

static void onDinMessage(const MidiPacket &p, uint32_t now) {
    if (runState == RUN_DIAG) {
        // zkouska smyckou: vraci se vlastni zprava poslana na MIDI OUT
        if (p.b1 == 0xBF && p.b2 == 119 && p.b3 == diagLoopSeq) {
            diagLoopOkAt = now;
            diagLoopSeen = true;
        }
        return;
    }
    // GX-700 hlasi zmenu patche provedenou na panelu
    if (profile == PROFILE_GX && p.b1 == (0xC0 | ((GX_CHANNEL - 1) & 0x0F))) {
        if (bank.setProgram(p.b2)) {
            patchDirty = true;
            patchChangedAt = now;
        }
    }
}

static void pollDinIn(uint32_t now) {
    while (Serial1.available()) {
        const uint8_t b = (uint8_t)Serial1.read();
        dinRxBytes++;
        dinByteAt = now;
        MidiPacket p;
        if (!dinParser.feed(b, p)) continue;
        onDinMessage(p, now);
        if (interfaceEnabled() && usbMounted && !usbFromDin.push(p)) droppedToUsb++;
    }
    if (dinParser.inSysex() && now - dinByteAt > SYSEX_TIMEOUT_MS) dinParser.reset();
}

static void flushMidi() {
    // DIN -> USB
    if (!usbMounted) usbFromDin.clear();
    while (!usbFromDin.empty() && writeUsbPacket(usbFromDin.front())) usbFromDin.pop();
    // vlastni zpravy -> DIN
    while (!dinOwnQueue.empty() && dinFree()) {
        dinWriteRaw(dinOwnQueue.front());
        dinOwnQueue.pop();
    }
    // Stav spinacu a pedalu. V menu a v ozivovacim rezimu se novy stav
    // nezapisuje (viz onSwitch, onPedal), takze se tu jen doposlou pusteni.
    if (profile == PROFILE_GX) {
        txDin.flush(GxEncoder{}, writeOwnDin);
        txUsb.sync();
    } else {
        if (usbMounted) txUsb.flush(UsbEncoder{}, writeOwnUsb);
        else txUsb.sync();  // bez hostitele se stav jen srovna, stare udalosti se neposilaji
        txDin.sync();
    }
}

// ---------------------------------------------------------------------------
// Nastaveni v NVS
// ---------------------------------------------------------------------------
static void loadSettings() {
    prefs.begin("fcb1010", false);
    const uint8_t m = prefs.getUChar("mode", PROFILE_CC);
    profile = m < PROFILE_COUNT ? (Profile)m : PROFILE_CC;
    bank.setProgram(prefs.getUChar("patch", 0));
    for (uint8_t i = 0; i < NUM_PEDALS; i++) {
        char key[8];
        snprintf(key, sizeof(key), "min%u", i);
        pedal[i].calMin = prefs.getUShort(key, pedal[i].calMin);
        snprintf(key, sizeof(key), "max%u", i);
        pedal[i].calMax = prefs.getUShort(key, pedal[i].calMax);
    }
}

static void setProfile(Profile p) {
    profile = p;
    prefs.putUChar("mode", p);
    memset(ledFeedback, 0, sizeof(ledFeedback));
    lastEventName = "";
    txUsb.sync();
    txDin.sync();
    Serial.printf("Profil: %s\n", PROFILE_NAME[p]);
}

// ---------------------------------------------------------------------------
// Zobrazeni: LED a displej podle stavu
// ---------------------------------------------------------------------------
static void diagCompose(UiState &s, uint32_t now);

static void composeUi(uint32_t now) {
    static UiState last;
    static bool first = true;
    UiState s;
    memset(&s, 0, sizeof(s));
    s.bar[0] = s.bar[1] = 255;
    if (PEDAL_LEDS_ALWAYS_ON) s.leds |= (1u << LED_PEDAL_A) | (1u << LED_PEDAL_B);

    if (runState == RUN_DIAG) {
        diagCompose(s, now);
    } else if (runState == RUN_MENU) {
        snprintf(s.title, sizeof(s.title), "MENU  (UP/DOWN zpet)");
        snprintf(s.l1, sizeof(s.l1), "1 Logic CC   2 MCU");
        snprintf(s.l2, sizeof(s.l2), "3 GX-700     9 test");
        snprintf(s.l3, sizeof(s.l3), "10 kalibrace pedalu");
        s.leds |= 1u << (uint8_t)profile;  // sviti prave zvoleny profil
    } else {
        for (uint8_t i = 0; i < NUM_PEDALS; i++) s.bar[i] = pedal[i].lastValue < 0 ? 0 : (uint8_t)pedal[i].lastValue;
        for (uint8_t i = 0; i < NUM_PATCH_SWITCHES; i++)
            if (sw[i].pressed) s.leds |= 1u << i;
        if (profile == PROFILE_GX) {
            snprintf(s.title, sizeof(s.title), "GX-700  DIN  kanal %u", GX_CHANNEL);
            if (bank.browsing()) {
                const uint8_t first1 = (uint8_t)(bank.bank() * PatchBank::PER_BANK + 1);
                snprintf(s.big, sizeof(s.big), "%u-%u", first1, first1 + PatchBank::PER_BANK - 1);
                snprintf(s.l1, sizeof(s.l1), "vyber pedal 1-10");
                s.bigBlink = true;
            } else {
                snprintf(s.big, sizeof(s.big), "%03u", bank.current() + 1);
                snprintf(s.l1, sizeof(s.l1), "banka %u", bank.bank() + 1);
                s.leds |= 1u << bank.litPedal();
            }
        } else {
            snprintf(s.title, sizeof(s.title), "%s  USB %s", PROFILE_NAME[profile], usbMounted ? "ok" : "--");
            snprintf(s.big, sizeof(s.big), "%s", profile == PROFILE_CC ? "CC" : "MCU");
            snprintf(s.l1, sizeof(s.l1), "%s", lastEventName);
            for (uint8_t i = 0; i < NUM_PATCH_SWITCHES; i++)
                if (ledFeedback[i]) s.leds |= 1u << i;
        }
    }
    if (first || memcmp(&s, &last, sizeof(s)) != 0) {
        uiSet(s);
        last = s;
        first = false;
    }
}

// ---------------------------------------------------------------------------
// Kalibrace pedalu
// ---------------------------------------------------------------------------
static void calibratePedals() {
    Serial.println("KALIBRACE: seslapni oba pedaly nekolikrat z dorazu na doraz");
    uint16_t lo[NUM_PEDALS], hi[NUM_PEDALS];
    for (uint8_t i = 0; i < NUM_PEDALS; i++) { lo[i] = 4095; hi[i] = 0; }

    UiState s;
    memset(&s, 0, sizeof(s));
    s.bar[0] = s.bar[1] = 255;
    s.leds = (1u << LED_PEDAL_A) | (1u << LED_PEDAL_B);
    snprintf(s.title, sizeof(s.title), "KALIBRACE PEDALU");
    snprintf(s.l1, sizeof(s.l1), "Slapej oba pedaly");
    snprintf(s.l2, sizeof(s.l2), "z dorazu na doraz.");

    const uint32_t start = millis();
    uint32_t shownSec = 0xFFFF;
    while (millis() - start < CALIBRATION_MS) {
        for (uint8_t i = 0; i < NUM_PEDALS; i++) {
            const uint16_t v = readAdc(PEDAL_PINS[i]);
            lo[i] = min(lo[i], v);
            hi[i] = max(hi[i], v);
        }
        const uint32_t left = (CALIBRATION_MS - (millis() - start)) / 1000 + 1;
        if (left != shownSec) {
            shownSec = left;
            snprintf(s.l3, sizeof(s.l3), "zbyva %u s", (unsigned)left);
            uiSet(s);
        }
        statusLed(0, 0, ((millis() - start) / 250) % 2 ? 40 : 0);
        delay(5);
    }

    bool ok[NUM_PEDALS];
    for (uint8_t i = 0; i < NUM_PEDALS; i++) {
        ok[i] = hi[i] - lo[i] >= 400;
        if (!ok[i]) {
            Serial.printf("  pedal %c: rozsah %u-%u je prilis maly, nechavam puvodni\n", 'A' + i, lo[i], hi[i]);
            continue;
        }
        pedal[i].calMin = lo[i];
        pedal[i].calMax = hi[i];
        char key[8];
        snprintf(key, sizeof(key), "min%u", i);
        prefs.putUShort(key, lo[i]);
        snprintf(key, sizeof(key), "max%u", i);
        prefs.putUShort(key, hi[i]);
        Serial.printf("  pedal %c: %u-%u ulozeno\n", 'A' + i, lo[i], hi[i]);
    }
    snprintf(s.l1, sizeof(s.l1), "A %u-%u %s", lo[0], hi[0], ok[0] ? "ok" : "MALO");
    snprintf(s.l2, sizeof(s.l2), "B %u-%u %s", lo[1], hi[1], ok[1] ? "ok" : "MALO");
    s.l3[0] = 0;
    uiSet(s);
    delay(2500);
    for (uint8_t i = 0; i < NUM_PEDALS; i++) {
        pedal[i].filtered = readAdc(PEDAL_PINS[i]);
        pedal[i].lastValue = -1;
        pedal[i].rawAtLastSend = -10000;
    }
}

// ---------------------------------------------------------------------------
// Ozivovaci rezim: ukaze, co ktery vstup dela, a rozsviti, co ma svitit.
//   spinac          -> na displeji a rozsviti svou LED (UP/DOWN prepinaji vystupy)
//   bez stisku      -> LED bezi dokola, at je videt poradi
//   MIDI OUT -> IN  -> kabelem propojene zasuvky ukazou "smycka ok"
// ---------------------------------------------------------------------------
static void releaseAllSwitches() {
    for (uint8_t i = 0; i < NUM_SWITCHES; i++) txUsb.setSwitch(i, false);  // v DAW nic nezustane viset
}

static void diagEnter() {
    releaseAllSwitches();
    runState = RUN_DIAG;
    diagLoopSeen = false;
    Serial.println("OZIVOVACI REZIM (konec: drzet BOOT)");
    Serial.printf("  expander LED (0x%02X): %s, displej (0x%02X): %s\n", MCP_ADDR, uiLedsFound() ? "ok" : "NENALEZEN",
                  OLED_ADDR, uiDisplayFound() ? "ok" : "NENALEZEN");
}

static void diagLeave() {
    runState = RUN_NORMAL;
    setOut(0, false);
    setOut(1, false);
    Serial.println("Konec ozivovaciho rezimu");
}

static void diagCompose(UiState &s, uint32_t now) {
    static const char SW_CHAR[NUM_SWITCHES + 1] = "1234567890UD";
    char sws[NUM_SWITCHES + 1];
    bool any = false;
    for (uint8_t i = 0; i < NUM_SWITCHES; i++) {
        sws[i] = sw[i].pressed ? SW_CHAR[i] : '.';
        any = any || sw[i].pressed;
        if (sw[i].pressed && i < NUM_PATCH_SWITCHES) s.leds |= 1u << i;
    }
    sws[NUM_SWITCHES] = 0;
    if (!any) s.leds = 1u << ((now / 250) % NUM_LEDS);  // bezici svetlo vcetne LED u pedalu

    const bool loopOk = diagLoopSeen && now - diagLoopOkAt < 1500;
    snprintf(s.title, sizeof(s.title), "TEST LED:%s USB:%s", uiLedsFound() ? "ok" : "--", usbMounted ? "ok" : "--");
    snprintf(s.l1, sizeof(s.l1), "SW %s", sws);
    // surove hodnoty ADC zaokrouhlene na desitky, at displej neprekresluje kvuli sumu
    snprintf(s.l2, sizeof(s.l2), "A%4u B%4u O:%u%u", (unsigned)(pedal[0].filtered / 10) * 10,
             (unsigned)(pedal[1].filtered / 10) * 10, outState[0], outState[1]);
    snprintf(s.l3, sizeof(s.l3), "DIN rx%4u smycka %s", (unsigned)(dinRxBytes % 10000), loopOk ? "ok" : "--");
}

static void diagTick(uint32_t now) {
    static uint32_t lastSend = 0, lastPrint = 0;
    if (now - lastSend >= 500) {
        lastSend = now;
        diagLoopSeq = (uint8_t)((diagLoopSeq + 1) & 0x7F);
        sendOwnDin(ccPacket(16, 119, diagLoopSeq));
    }
    if (now - lastPrint >= 1000) {
        lastPrint = now;
        Serial.printf("TEST pedal A=%4u B=%4u  AUX1=%4u AUX2=%4u  DIN rx=%u smycka=%s  USB=%s\n",
                      (unsigned)pedal[0].filtered, (unsigned)pedal[1].filtered, readAdc(AUX_PINS[0]),
                      readAdc(AUX_PINS[1]), (unsigned)dinRxBytes,
                      (diagLoopSeen && now - diagLoopOkAt < 1500) ? "ok" : "--", usbMounted ? "ok" : "--");
    }
}

// ---------------------------------------------------------------------------
// Udalosti
// ---------------------------------------------------------------------------
static void menuSelect(uint8_t i) {
    if (i == SW_UP || i == SW_DOWN) {
        runState = RUN_NORMAL;  // zpet beze zmeny
    } else if (i < PROFILE_COUNT) {
        setProfile((Profile)i);
        runState = RUN_NORMAL;
    } else if (i == 8) {
        diagEnter();
    } else if (i == 9) {
        calibratePedals();
        runState = RUN_NORMAL;
    }
}

static void onSwitch(uint8_t i, bool pressed, uint32_t now) {
    Serial.printf("SW %2u %s\n", i + 1, pressed ? "DOWN" : "up");
    if (runState == RUN_DIAG) {
        if (pressed && i == SW_UP) setOut(0, !outState[0]);
        if (pressed && i == SW_DOWN) setOut(1, !outState[1]);
        return;
    }
    if (runState == RUN_MENU) {
        if (pressed) menuSelect(i);
        return;
    }
    if (profile == PROFILE_GX) {
        if (!pressed) return;
        if (i == SW_UP) bank.bankUp();
        else if (i == SW_DOWN) bank.bankDown();
        else {
            sendOwnDin(programChangePacket(GX_CHANNEL, bank.select(i)));
            patchDirty = true;
            patchChangedAt = now;
            Serial.printf("GX-700: patch %u\n", bank.current() + 1);
        }
        return;
    }
    if (pressed) lastEventName = SWITCH_MAP[i].name;
    txUsb.setSwitch(i, pressed);
}

static void onPedal(uint8_t i, uint8_t value) {
    if (runState != RUN_NORMAL) return;
    txUsb.setPedal(i, value);
    txDin.setPedal(i, value);
}

// ---------------------------------------------------------------------------
// Cteni vstupu
// ---------------------------------------------------------------------------
static void scanSwitches(uint32_t now) {
    for (uint8_t i = 0; i < NUM_SWITCHES; i++) {
        const bool raw = readSwitchRaw(i);
        // Hrana se hlasi okamzite (nulova latence), potom se spinac na DEBOUNCE_MS zamkne.
        // Rozdil bez znamenka je spravne i po preteceni millis() (49,7 dne).
        if (raw != sw[i].pressed && (uint32_t)(now - sw[i].lastEdge) >= DEBOUNCE_MS) {
            sw[i].pressed = raw;
            sw[i].lastEdge = now;
            onSwitch(i, raw, now);
        }
    }

    // UP + DOWN drzene zaroven -> menu
    static uint32_t bothSince = 0;
    static bool bothArmed = false;  // plati az po uvolneni: kombinace drzena pri zapnuti menu neotevre
    const bool both = sw[SW_UP].pressed && sw[SW_DOWN].pressed;
    if (!both) {
        bothSince = now;
        bothArmed = true;
    } else if (bothArmed && runState == RUN_NORMAL && now - bothSince >= MENU_HOLD_MS) {
        bothArmed = false;
        releaseAllSwitches();
        runState = RUN_MENU;
        Serial.println("MENU");
    }

    // BOOT drzeny -> ozivovaci rezim a zpet
    static uint32_t bootSince = 0;
    static bool bootArmed = false;
    if (digitalRead(PIN_BOOT) == HIGH) {
        bootSince = now;
        bootArmed = true;
    } else if (bootArmed && now - bootSince >= BOOT_HOLD_MS) {
        bootArmed = false;
        if (runState == RUN_DIAG) diagLeave();
        else diagEnter();
    }
}

static void scanPedals() {
    for (uint8_t i = 0; i < NUM_PEDALS; i++) {
        PedalState &p = pedal[i];
        const float raw = readAdc(PEDAL_PINS[i]);
        p.filtered += (raw - p.filtered) * PEDAL_SMOOTHING;

        const float span = (float)p.calMax - (float)p.calMin;
        if (span < 100) continue;  // nezkalibrovano nebo odpojeny senzor
        const float lo = p.calMin + span * PEDAL_EDGE_MARGIN;
        const float hi = p.calMax - span * PEDAL_EDGE_MARGIN;
        float t = (p.filtered - lo) / (hi - lo);
        t = constrain(t, 0.0f, 1.0f);
        if (PEDAL_INVERT[i]) t = 1.0f - t;
        const int16_t value = (int16_t)lroundf(t * 127.0f);

        if (value == p.lastValue) continue;
        // Hystereze proti kmitani mezi dvema sousednimi hodnotami;
        // krajni hodnoty 0 a 127 projdou vzdy, aby pedal dojel na doraz.
        const float step = (hi - lo) / 127.0f;
        const bool edge = (value == 0 || value == 127);
        if (!edge && fabsf(p.filtered - p.rawAtLastSend) < step * 0.75f) continue;

        p.lastValue = value;
        p.rawAtLastSend = p.filtered;
        onPedal(i, (uint8_t)value);
    }
}

// ---------------------------------------------------------------------------
void setup() {
    Serial.begin(115200);

    for (uint8_t i = 0; i < NUM_SWITCHES; i++) pinMode(SWITCH_PINS[i], INPUT_PULLUP);
    pinMode(PIN_BOOT, INPUT_PULLUP);
    for (uint8_t i = 0; i < 2; i++) {
        pinMode(OUT_PINS[i], OUTPUT);
        setOut(i, false);
    }
    pinMode(PIN_LED_DATA, OUTPUT);
    digitalWrite(PIN_LED_DATA, LOW);
    analogReadResolution(12);
    // Vychozi utlum pro vsechny kanaly. analogSetPinAttenuation() v jadru 3.x funguje
    // az po prvnim analogRead() daneho pinu, predtim jen vypise chybu.
    analogSetAttenuation(ADC_11db);

    statusLed(40, 20, 0);  // oranzova = startuje

    Serial1.setRxBufferSize(2048);
    Serial1.setTxBufferSize(1024);
    Serial1.begin(31250, SERIAL_8N1, PIN_MIDI_RX, PIN_MIDI_TX);
    if (MIDI_TX_INVERT || MIDI_RX_INVERT) {
        uart_set_line_inverse(UART_NUM_1, (MIDI_TX_INVERT ? UART_SIGNAL_TXD_INV : 0) |
                                              (MIDI_RX_INVERT ? UART_SIGNAL_RXD_INV : 0));
    }

    uiBegin();
    loadSettings();
    delay(50);  // ustaleni pull-upu pred ctenim startovni kombinace

    Serial.printf("FCB1010-S3 firmware 0.2, profil %s\n", PROFILE_NAME[profile]);
    Serial.printf("  expander LED: %s, displej: %s\n", uiLedsFound() ? "ok" : "NENALEZEN",
                  uiDisplayFound() ? "ok" : "NENALEZEN");
    if (!uiBusPulledUp()) Serial.println("  I2C: chybi pull-upy na SDA/SCL (DevKit mimo desku?), nic se nehleda");

    if (readSwitchRaw(SW_UP) && readSwitchRaw(SW_DOWN)) calibratePedals();

    // Spinace drzene pri startu nesmi po nabehu poslat MIDI udalost.
    const uint32_t bootTime = millis();
    for (uint8_t i = 0; i < NUM_SWITCHES; i++) {
        sw[i].pressed = readSwitchRaw(i);
        sw[i].lastEdge = bootTime - DEBOUNCE_MS;  // prvni stisk projde hned
    }
    for (uint8_t i = 0; i < NUM_PEDALS; i++) pedal[i].filtered = readAdc(PEDAL_PINS[i]);

    USB.manufacturerName("FCB1010-S3 project");
    USB.productName("FCB1010-S3");
    MIDI.begin();
    USB.begin();
}

void loop() {
    static uint32_t lastSwitchScan = 0, lastPedalScan = 0, lastUi = 0;
    static int8_t lastMounted = -1;  // -1 = jeste nevyhodnoceno, at se stav ukaze i bez zmeny
    static uint8_t lastStatus = 0xFF;
    const uint32_t now = millis();

    if (now != lastSwitchScan) {  // 1 kHz
        lastSwitchScan = now;
        scanSwitches(now);
    }
    if (now - lastPedalScan >= PEDAL_PERIOD_MS) {
        lastPedalScan = now;
        scanPedals();
    }

    usbMounted = tud_mounted();
    pollUsbIn(now);
    pollDinIn(now);
    if (runState == RUN_DIAG) diagTick(now);
    flushMidi();

    if ((int8_t)usbMounted != lastMounted) {
        lastMounted = (int8_t)usbMounted;
        Serial.println(usbMounted ? "USB pripojeno" : "USB odpojeno");
        if (!usbMounted) memset(ledFeedback, 0, sizeof(ledFeedback));
    }

    // Stavova LED: bila = test, zluta = GX-700 (pocitac neni potreba),
    // zelena = CC, modra = MCU, cervena = profil pro USB, ale pocitac ho nevidi
    const uint8_t status = runState == RUN_DIAG ? 4 : profile == PROFILE_GX ? 3 : !usbMounted ? 0 : 1 + (uint8_t)profile;
    if (status != lastStatus) {
        lastStatus = status;
        static const uint8_t RGB[5][3] = {{40, 0, 0}, {0, 30, 0}, {0, 0, 40}, {30, 20, 0}, {20, 20, 20}};
        statusLed(RGB[status][0], RGB[status][1], RGB[status][2]);
    }

    if (patchDirty && now - patchChangedAt >= PATCH_SAVE_MS) {
        patchDirty = false;
        prefs.putUChar("patch", bank.current());
    }
    if (droppedToUsb) {
        Serial.printf("DIN->USB: zahozeno %u paketu (pocitac necte)\n", (unsigned)droppedToUsb);
        droppedToUsb = 0;
    }

    if (now - lastUi >= 10) {
        lastUi = now;
        composeUi(now);
    }
}
