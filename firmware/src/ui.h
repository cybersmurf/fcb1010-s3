// LED a displej. Oboje je na sbernici I2C a prekresleni displeje trva desitky
// milisekund, proto bezi ve vlastni uloze: hlavni smycka (spinace, MIDI) jen
// preda, co se ma zobrazit, a na sbernici nikdy neceka.
#pragma once
#include <Arduino.h>

struct UiState {
    uint16_t leds;    // bit i = LED i podle LED_MCP_PIN v config.h
    char title[22];   // horni radek
    char big[8];      // velky napis uprostred; prazdny = misto nej radky l1-l3
    char l1[22];      // s velkym napisem maly radek dole, jinak 1. radek
    char l2[22];
    char l3[22];
    bool bigBlink;    // velky napis blika
    uint8_t bar[2];   // sloupce pedalu po stranach, 0-127; 255 = nekreslit
    uint8_t reserved; // zarovnani: struktura se porovnava po bajtech, nesmi mit diry
};

static_assert(sizeof(UiState) == 2 + 22 + 8 + 22 * 3 + 1 + 2 + 1, "UiState nesmi mit vypln");

void uiBegin();
// Preda novy obsah. Vola se jen pri zmene, je levne.
void uiSet(const UiState &s);
// Co se na sbernici naslo (pro ozivovaci rezim a ladici vypis).
bool uiLedsFound();
bool uiDisplayFound();
// Sbernice I2C ma vnejsi pull-upy (deska nebo modul displeje). Bez nich se nic nehleda.
bool uiBusPulledUp();
