// Stav volby patche po bankach (profil GX-700), bez zavislosti na Arduinu.
//
// 10 bank po 10 patchich. UP/DOWN jen listuje bankou, patch se odesle az po
// slapnuti na pedal 1-10. Dokud se listuje, plati dal puvodni patch.
#pragma once
#include <stdint.h>

class PatchBank {
public:
    static constexpr uint8_t BANKS = 10;
    static constexpr uint8_t PER_BANK = 10;
    static constexpr uint8_t COUNT = BANKS * PER_BANK;

    // Cislo programu 0-99 (Program Change), ktery je prave zvoleny.
    uint8_t current() const { return current_; }
    // Banka 0-9, ve ktere se prave listuje.
    uint8_t bank() const { return bank_; }
    // true = listuje se jinou bankou, nez ve ktere je zvoleny patch
    bool browsing() const { return bank_ != current_ / PER_BANK; }
    // Pedal 0-9, jehoz LED ma svitit; -1 = zadny (listuje se jinde)
    int8_t litPedal() const { return browsing() ? (int8_t)-1 : (int8_t)(current_ % PER_BANK); }

    void bankUp() { bank_ = (uint8_t)((bank_ + 1) % BANKS); }
    void bankDown() { bank_ = (uint8_t)((bank_ + BANKS - 1) % BANKS); }

    // Slapnuti na pedal 0-9: vraci cislo programu k odeslani.
    uint8_t select(uint8_t pedal) {
        if (pedal >= PER_BANK) return current_;
        current_ = (uint8_t)(bank_ * PER_BANK + pedal);
        return current_;
    }

    // Patch zmeneny zvenku (Program Change z pristroje, obnova po zapnuti).
    // Vraci false pro program mimo rozsah 0-99.
    bool setProgram(uint8_t program) {
        if (program >= COUNT) return false;
        current_ = program;
        bank_ = program / PER_BANK;
        return true;
    }

private:
    uint8_t current_ = 0;
    uint8_t bank_ = 0;
};
