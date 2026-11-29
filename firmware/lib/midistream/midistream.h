// Prevod mezi proudem bajtu 5pinoveho MIDI a pakety USB MIDI, bez zavislosti
// na Arduinu (testuje se na PC).
//
// USB MIDI nese zpravy po ctyrbajtovych paketech: hlavicka (kabel + CIN) a az
// tri bajty MIDI. DIN je holy proud bajtu s "running status" a se SysEx
// libovolne delky. DinToUsb proud rozebere na pakety, usbPacketLength() rekne,
// kolik bajtu z paketu patri na DIN.
#pragma once
#include <stdint.h>
#include "txstate.h"

// Pocet bajtu MIDI v paketu USB podle CIN (dolni 4 bity hlavicky).
inline uint8_t usbPacketLength(uint8_t header) {
    static const uint8_t LEN[16] = {0, 0, 2, 3, 3, 1, 2, 3, 3, 3, 3, 3, 2, 2, 3, 1};
    return LEN[header & 0x0F];
}

// true = paket je cast SysEx, ktery jeste pokracuje (CIN 4)
inline bool usbPacketSysexContinues(uint8_t header) { return (header & 0x0F) == 0x04; }
// true = paket SysEx ukoncuje (CIN 5 az 7)
inline bool usbPacketSysexEnds(uint8_t header) {
    const uint8_t cin = header & 0x0F;
    return cin >= 0x05 && cin <= 0x07;
}

class DinToUsb {
public:
    // Prida jeden prijaty bajt. Vraci true, kdyz je hotovy paket v "out".
    bool feed(uint8_t b, MidiPacket &out) {
        if (b >= 0xF8) {  // realtime: jednobajtove, smi prijit kdykoli, stav nemeni
            out = {0x0F, b, 0, 0};
            return true;
        }
        if (b & 0x80) return feedStatus(b, out);
        return feedData(b, out);
    }

    // Probiha SysEx: do proudu USB se nesmi vlozit jina zprava.
    bool inSysex() const { return sysex_; }

    // Zahodi rozpracovanou zpravu (odpojeny kabel uprostred SysEx).
    void reset() {
        status_ = 0;
        count_ = 0;
        sysex_ = false;
        sxCount_ = 0;
    }

private:
    bool feedStatus(uint8_t b, MidiPacket &out) {
        if (b == 0xF7) {
            if (!sysex_) return false;  // konec bez zacatku
            sx_[sxCount_++] = 0xF7;
            out = {(uint8_t)(0x04 + sxCount_), sx_[0], sxCount_ > 1 ? sx_[1] : (uint8_t)0,
                   sxCount_ > 2 ? sx_[2] : (uint8_t)0};
            sysex_ = false;
            sxCount_ = 0;
            return true;
        }
        // Jakykoli jiny stavovy bajt rozpracovany SysEx ukonci (zbytek se zahodi).
        sysex_ = false;
        sxCount_ = 0;
        count_ = 0;
        if (b == 0xF0) {
            sysex_ = true;
            sx_[0] = 0xF0;
            sxCount_ = 1;
            status_ = 0;
            return false;
        }
        if (b == 0xF6) {  // Tune Request, bez dat
            status_ = 0;
            out = {0x05, b, 0, 0};
            return true;
        }
        if (b == 0xF4 || b == 0xF5) {  // nedefinovane
            status_ = 0;
            return false;
        }
        status_ = b;
        if (b >= 0xF0) need_ = (b == 0xF2) ? 2 : 1;  // F1, F3: 1 bajt; F2: 2 bajty
        else need_ = ((b & 0xF0) == 0xC0 || (b & 0xF0) == 0xD0) ? 1 : 2;
        return false;
    }

    bool feedData(uint8_t b, MidiPacket &out) {
        if (sysex_) {
            sx_[sxCount_++] = b;
            if (sxCount_ < 3) return false;
            out = {0x04, sx_[0], sx_[1], sx_[2]};
            sxCount_ = 0;
            return true;
        }
        if (status_ == 0) return false;  // data bez stavu
        data_[count_++] = b;
        if (count_ < need_) return false;
        count_ = 0;
        const uint8_t d2 = need_ == 2 ? data_[1] : (uint8_t)0;
        if (status_ >= 0xF0) {
            out = {(uint8_t)(need_ == 2 ? 0x03 : 0x02), status_, data_[0], d2};
            status_ = 0;  // systemove zpravy running status nemaji
        } else {
            out = {(uint8_t)(status_ >> 4), status_, data_[0], d2};
        }
        return true;
    }

    uint8_t status_ = 0;
    uint8_t data_[2] = {};
    uint8_t count_ = 0;
    uint8_t need_ = 0;
    bool sysex_ = false;
    uint8_t sx_[3] = {};
    uint8_t sxCount_ = 0;
};

// channel je 1-16
inline MidiPacket programChangePacket(uint8_t channel, uint8_t program) {
    return {0x0C, (uint8_t)(0xC0 | ((channel - 1) & 0x0F)), (uint8_t)(program & 0x7F), 0};
}
