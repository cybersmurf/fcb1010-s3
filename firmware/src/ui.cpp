#include "ui.h"
#include <Wire.h>
#include <U8g2lib.h>
#include "config.h"

#if DISPLAY_TYPE == DISPLAY_SH1106
using Oled = U8G2_SH1106_128X64_NONAME_F_HW_I2C;
#else
using Oled = U8G2_SSD1309_128X64_NONAME0_F_HW_I2C;
#endif
static Oled oled(DISPLAY_ROTATE_180 ? U8G2_R2 : U8G2_R0, U8X8_PIN_NONE, PIN_SCL, PIN_SDA);

static SemaphoreHandle_t lock;
static UiState wanted;       // chranene zamkem
static volatile bool ledsFound = false;
static volatile bool displayFound = false;
static volatile bool busPulledUp = false;

// --- MCP23017 (IOCON.BANK = 0) ----------------------------------------------
constexpr uint8_t MCP_IODIRA = 0x00;
constexpr uint8_t MCP_GPPUA = 0x0C;
constexpr uint8_t MCP_OLATA = 0x14;

static bool mcpWrite2(uint8_t reg, uint8_t a, uint8_t b) {
    Wire.beginTransmission(MCP_ADDR);
    Wire.write(reg);
    Wire.write(a);  // port A
    Wire.write(b);  // port B (adresa registru se sama posune)
    return Wire.endTransmission() == 0;
}

// bit = 1 znamena vystup pro LED
static uint16_t ledPinMask() {
    uint16_t m = 0;
    for (uint8_t i = 0; i < NUM_LEDS; i++) m |= (uint16_t)1 << LED_MCP_PIN[i];
    return m;
}

static bool mcpWriteLeds(uint16_t leds) {
    uint16_t out = 0xFFFF;  // HIGH = zhasnuto
    for (uint8_t i = 0; i < NUM_LEDS; i++)
        if (leds & ((uint16_t)1 << i)) out &= (uint16_t)~((uint16_t)1 << LED_MCP_PIN[i]);
    return mcpWrite2(MCP_OLATA, (uint8_t)(out & 0xFF), (uint8_t)(out >> 8));
}

static bool i2cPresent(uint8_t addr);

static bool mcpInit(uint16_t leds) {
    // Nejdriv tichy dotaz na adresu: zapis s daty na nepritomny obvod vypise
    // do ladiciho vystupu chybu, a to by se pri hledani opakovalo kazdou sekundu.
    if (!i2cPresent(MCP_ADDR)) return false;
    // Nejdriv hodnoty, pak smer: LED pri startu neprobliknou.
    if (!mcpWriteLeds(leds)) return false;
    const uint16_t inputs = (uint16_t)~ledPinMask();  // nepouzite piny (J9) jako vstupy s pull-upem
    if (!mcpWrite2(MCP_IODIRA, (uint8_t)(inputs & 0xFF), (uint8_t)(inputs >> 8))) return false;
    return mcpWrite2(MCP_GPPUA, (uint8_t)(inputs & 0xFF), (uint8_t)(inputs >> 8));
}

static bool i2cPresent(uint8_t addr) {
    Wire.beginTransmission(addr);
    return Wire.endTransmission() == 0;
}

// Ma sbernice vnejsi pull-upy? Piny se na chvili prepnou na vnitrni pull-down
// (asi 45 kOhm): pull-up 4,7 kOhm na desce (nebo 10 kOhm na modulu displeje) je
// prevazi a cte se HIGH, bez nich se cte LOW. Samotny DevKit pull-upy nema, a na
// plovouci sbernici dava dotaz na adresu obcas falesny ACK.
// Jednou zjistene pull-upy uz se nekontroluji (sbernice pak muze byt v provozu).
static bool checkBus() {
    if (busPulledUp) return true;
    Wire.end();
    pinMode(PIN_SDA, INPUT_PULLDOWN);
    pinMode(PIN_SCL, INPUT_PULLDOWN);
    delayMicroseconds(50);
    const bool ok = digitalRead(PIN_SDA) == HIGH && digitalRead(PIN_SCL) == HIGH;
    pinMode(PIN_SDA, INPUT);
    pinMode(PIN_SCL, INPUT);
    Wire.begin(PIN_SDA, PIN_SCL, I2C_HZ);
    Wire.setTimeOut(20);
    busPulledUp = ok;
    return ok;
}

// --- displej ----------------------------------------------------------------
static void drawCentered(int y, const char *s) {
    oled.drawStr((128 - (int)oled.getStrWidth(s)) / 2, y, s);
}

static void draw(const UiState &s, bool blinkOff) {
    oled.clearBuffer();
    oled.setFont(u8g2_font_6x10_tr);
    oled.drawStr(0, 8, s.title);
    oled.drawHLine(0, 10, 128);
    if (s.big[0]) {
        if (!(s.bigBlink && blinkOff)) {
            oled.setFont(u8g2_font_logisoso32_tr);
            drawCentered(49, s.big);
            oled.setFont(u8g2_font_6x10_tr);
        }
        drawCentered(63, s.l1);
    } else {
        oled.drawStr(0, 24, s.l1);
        oled.drawStr(0, 38, s.l2);
        oled.drawStr(0, 52, s.l3);
    }
    for (uint8_t i = 0; i < 2; i++) {
        if (s.bar[i] > 127) continue;
        const int h = 1 + s.bar[i] * 38 / 127;
        oled.drawBox(i == 0 ? 0 : 125, 52 - h, 3, h);
    }
    oled.sendBuffer();
}

static void displayBegin() {
    oled.setI2CAddress(OLED_ADDR << 1);
    oled.setBusClock(I2C_HZ);
    oled.begin();
    displayFound = true;
}

// --- uloha ------------------------------------------------------------------
static void uiTask(void *) {
    UiState shown;
    memset(&shown, 0xFF, sizeof(shown));  // vynuti prvni prekresleni
    uint16_t ledsShown = 0;
    bool ledsValid = false;
    bool blinkShown = false;
    uint32_t lastProbe = 0, lastDisplayProbe = 0;

    for (;;) {
        UiState s;
        xSemaphoreTake(lock, portMAX_DELAY);
        s = wanted;
        xSemaphoreGive(lock);
        const uint32_t now = millis();

        if (!ledsFound) {
            // Expander se muze ozvat az pozdeji (zasunuti do patice pri ozivovani).
            if (now - lastProbe >= 1000) {
                lastProbe = now;
                if (checkBus() && mcpInit(s.leds)) {
                    ledsFound = true;
                    ledsShown = s.leds;
                    ledsValid = true;
                }
            }
        } else if (!ledsValid || s.leds != ledsShown) {
            if (mcpWriteLeds(s.leds)) {
                ledsShown = s.leds;
                ledsValid = true;
            } else {
                ledsFound = false;  // prestal odpovidat, zkusi se znovu nastavit
                ledsValid = false;
            }
        }

        if (!displayFound && now - lastDisplayProbe >= 2000) {
            // Displej pripojeny az za behu (ozivovani)
            lastDisplayProbe = now;
            if (checkBus() && i2cPresent(OLED_ADDR)) {
                displayBegin();
                memset(&shown, 0xFF, sizeof(shown));
            }
        }
        if (displayFound) {
            const bool blinkOff = s.bigBlink && ((now / 300) & 1);
            UiState cmp = s;
            cmp.leds = shown.leds;  // LED se displeje netykaji
            if (memcmp(&cmp, &shown, sizeof(cmp)) != 0 || blinkOff != blinkShown) {
                draw(s, blinkOff);
                shown = cmp;
                blinkShown = blinkOff;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void uiBegin() {
    lock = xSemaphoreCreateMutex();
    memset(&wanted, 0, sizeof(wanted));
    wanted.bar[0] = wanted.bar[1] = 255;

    if (checkBus()) {  // zaroven spusti Wire
        ledsFound = mcpInit(0);
        if (i2cPresent(OLED_ADDR)) displayBegin();
    }
    // Jadro 0: hlavni smycka na jadre 1 tak kreslenim neprijde o cas.
    xTaskCreatePinnedToCore(uiTask, "ui", 6144, nullptr, 1, nullptr, 0);
}

void uiSet(const UiState &s) {
    xSemaphoreTake(lock, portMAX_DELAY);
    wanted = s;
    xSemaphoreGive(lock);
}

bool uiLedsFound() { return ledsFound; }
bool uiDisplayFound() { return displayFound; }
bool uiBusPulledUp() { return busPulledUp; }
