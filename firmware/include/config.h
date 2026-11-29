// Konfigurace FCB1010-S3 pro nosnou desku v0.3: piny, mapa MIDI, ladici konstanty.
// Co se pri ozivovani ukaze jinak (poradi spinacu a LED, smer pedalu), meni se tady.
#pragma once
#include <Arduino.h>

// ---------------------------------------------------------------------------
// Piny (ESP32-S3 DevKit 2x22, potisk shodny s DevKitC-1)
// Nepouzivat: 3, 45, 46 (strapping), 19/20 (nativni USB), 43/44 (UART0),
//             35-37 (oktalova PSRAM u modulu N16R8), 38/48 (RGB LED na desce)
// ---------------------------------------------------------------------------
constexpr uint8_t NUM_SWITCHES = 12;
constexpr uint8_t NUM_PATCH_SWITCHES = 10;  // pedaly 1-10, maji LED

// index 0..9 = pedaly 1..10, 10 = UP, 11 = DOWN
// Spinac spina proti GND (propojky JP1 a JP2 v poloze A), aktivni v nule.
// Poradi strednich vodicu svazku neni overene: ktery index reaguje na ktery
// pedal, ukaze oziovovaci rezim; pak staci prehazet cisla tady.
constexpr uint8_t SWITCH_PINS[NUM_SWITCHES] = {
    4, 5, 6, 7, 15,     // pedaly 1-5 (spodni rada, svazek J1)
    16, 17, 18, 8, 11,  // pedaly 6-10 (horni rada, svazek J2)
    41, 42              // UP, DOWN
};
constexpr uint8_t SW_UP = 10;
constexpr uint8_t SW_DOWN = 11;

// Expression pedaly: ADC1 (GPIO1 = ADC1_CH0, GPIO2 = ADC1_CH1), delic 10k / 15k.
constexpr uint8_t NUM_PEDALS = 2;
constexpr uint8_t PEDAL_PINS[NUM_PEDALS] = {1, 2};
constexpr bool PEDAL_INVERT[NUM_PEDALS] = {false, false};

// Zadni jacky ve variante vstup (J8). Zatim se jen ctou v ozivovacim rezimu.
constexpr uint8_t AUX_PINS[2] = {9, 10};

// Spinaci vystupy na zadni jacky (PhotoMOS K1, K2), sepnuto pri HIGH.
constexpr uint8_t OUT_PINS[2] = {39, 40};

// 5pinove MIDI pres puvodni destičku (X18): UART1, 31 250 Bd.
constexpr uint8_t PIN_MIDI_TX = 13;
constexpr uint8_t PIN_MIDI_RX = 14;
// Kdyby puvodni desticka signal obracela, ukaze to zkouska smyckou v ozivovacim
// rezimu (kabel z MIDI OUT do MIDI IN): pak prepnout tady.
constexpr bool MIDI_TX_INVERT = false;
constexpr bool MIDI_RX_INVERT = false;

// I2C: expander MCP23017 pro LED a displej OLED.
constexpr uint8_t PIN_SDA = 21;
constexpr uint8_t PIN_SCL = 47;
constexpr uint32_t I2C_HZ = 400000;
constexpr uint8_t MCP_ADDR = 0x20;
constexpr uint8_t OLED_ADDR = 0x3C;

// Data pro WS2812B (J6). Firmware 0.2 pasek neovlada, pin drzi v nule.
constexpr uint8_t PIN_LED_DATA = 12;

// Tlacitko BOOT na DevKitu: po startu obycejny vstup, drzenim se prepina
// ozivovaci rezim.
constexpr uint8_t PIN_BOOT = 0;

// ---------------------------------------------------------------------------
// LED pres MCP23017 (sviti pri LOW)
// index 0..9 = LED nad pedaly 1..10, 10 = LED u pedalu A (X13), 11 = u pedalu B (X14)
// hodnota = pin expanderu: 0-7 = GPA0-7, 8-15 = GPB0-7
// ---------------------------------------------------------------------------
constexpr uint8_t NUM_LEDS = 12;
constexpr uint8_t LED_MCP_PIN[NUM_LEDS] = {
    0, 1, 2, 3, 4,      // LED 1-5
    8, 9, 10, 11, 12,   // LED 6-10
    5, 13               // LED u pedalu A, B
};
constexpr uint8_t LED_PEDAL_A = 10;
constexpr uint8_t LED_PEDAL_B = 11;
// Neni overene, jestli jsou soucastky na X13/X14 jen kontrolky, nebo zdroj
// svetla pro opticke snimace pedalu. Dokud se to nezmeri, sviti trvale:
// kontrolce to nevadi a snimac by bez svetla nefungoval.
constexpr bool PEDAL_LEDS_ALWAYS_ON = true;

// ---------------------------------------------------------------------------
// Displej. Typ se voli pri prekladu:
//   1 = OLED 2,42" SSD1309 (vychozi), 2 = OLED 1,3" SH1106
// (prostredi "fcb1010-sh1106" v platformio.ini nastavuje 2)
// ---------------------------------------------------------------------------
#define DISPLAY_SSD1309 1
#define DISPLAY_SH1106 2
#ifndef DISPLAY_TYPE
#define DISPLAY_TYPE DISPLAY_SSD1309
#endif
constexpr bool DISPLAY_ROTATE_180 = false;

// Stavova RGB LED primo na DevKitu. V hotovem FCB vypnout (false) nebo prelepit,
// kdyby svitila do optickych snimacu pedalu.
constexpr bool STATUS_LED_ENABLED = true;

// ---------------------------------------------------------------------------
// MIDI: profily Logic CC a Mackie Control (USB)
// ---------------------------------------------------------------------------
constexpr uint8_t MIDI_CHANNEL = 1;  // 1-16

// Rezim CC: momentove CC (stisk = 127, pusteni = 0) pro Logic "Learn".
// Kdyz Logic pri uceni zlobi kvuli hodnote 0, nastav na false.
constexpr bool CC_SEND_RELEASE = true;

struct SwitchMap {
    const char *name;   // na displej a do ladiciho vypisu
    uint8_t cc;         // profil CC
    uint8_t mcuNote;    // profil MCU (Mackie Control), 0xFF = nic
};

// CC 20-31 jsou v MIDI specifikaci nedefinovana, takze s nicim nekoliduji.
// Cisla not MCU jsou overena proti dvema popisum protokolu (TouchMCU,
// libMackieControl); proti Logicu zatim nezkouseno.
constexpr SwitchMap SWITCH_MAP[NUM_SWITCHES] = {
    {"Record",    20, 95},
    {"Play",      21, 94},
    {"Stop",      22, 93},
    {"Undo",      23, 81},
    {"Rewind",    24, 91},
    {"Cycle",     25, 86},
    {"Click",     26, 89},
    {"Forward",   27, 92},
    {"Punch",     28, 87},
    {"Replace",   29, 88},
    {"Up/Save",   30, 80},
    {"Down/Mark", 31, 84},
};

// Expression pedaly v profilu CC (CC 85/86 jsou take nedefinovana).
constexpr uint8_t PEDAL_CC[NUM_PEDALS] = {85, 86};

// ---------------------------------------------------------------------------
// MIDI: profil GX-700 (5pinove MIDI)
// ---------------------------------------------------------------------------
constexpr uint8_t GX_CHANNEL = 1;                     // 1-16
constexpr uint8_t GX_PEDAL_CC[NUM_PEDALS] = {7, 1};   // pedal A = hlasitost, B = volitelne

// ---------------------------------------------------------------------------
// Ladeni
// ---------------------------------------------------------------------------
constexpr uint32_t DEBOUNCE_MS = 20;       // po zmene stavu se spinac na tuhle dobu "zamkne"
constexpr uint32_t PEDAL_PERIOD_MS = 4;    // perioda cteni pedalu
constexpr uint8_t PEDAL_OVERSAMPLE = 8;    // pocet vzorku ADC na jedno cteni
constexpr float PEDAL_SMOOTHING = 0.25f;   // EMA: 1.0 = bez filtru, mensi = hladsi a pomalejsi
constexpr float PEDAL_EDGE_MARGIN = 0.04f; // mrtva zona na obou koncich drahy (podil rozsahu)
constexpr uint32_t CALIBRATION_MS = 6000;  // delka kalibrace pedalu
constexpr uint32_t MENU_HOLD_MS = 1000;    // jak dlouho drzet UP + DOWN pro menu
constexpr uint32_t BOOT_HOLD_MS = 600;     // jak dlouho drzet BOOT pro ozivovaci rezim
constexpr uint32_t SYSEX_TIMEOUT_MS = 1000; // nedokonceny SysEx se po teto dobe zahodi
constexpr uint32_t PATCH_SAVE_MS = 3000;   // patch se ulozi az po teto dobe klidu (setri flash)
