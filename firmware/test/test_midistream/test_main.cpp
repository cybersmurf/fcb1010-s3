// Testy prevodu DIN <-> USB MIDI (lib/midistream). Bezi na PC: pio test -e native
#include <unity.h>
#include <vector>
#include "midistream.h"

namespace {

std::vector<MidiPacket> parse(const std::vector<uint8_t> &bytes) {
    DinToUsb p;
    std::vector<MidiPacket> out;
    for (uint8_t b : bytes) {
        MidiPacket m;
        if (p.feed(b, m)) out.push_back(m);
    }
    return out;
}

// Pakety zpet na bajty tak, jak je firmware posila na DIN.
std::vector<uint8_t> toBytes(const std::vector<MidiPacket> &packets) {
    std::vector<uint8_t> out;
    for (const MidiPacket &m : packets) {
        const uint8_t b[3] = {m.b1, m.b2, m.b3};
        for (uint8_t i = 0; i < usbPacketLength(m.header); i++) out.push_back(b[i]);
    }
    return out;
}

void expectPacket(const MidiPacket &m, uint8_t h, uint8_t b1, uint8_t b2, uint8_t b3) {
    TEST_ASSERT_EQUAL_HEX8(h, m.header);
    TEST_ASSERT_EQUAL_HEX8(b1, m.b1);
    TEST_ASSERT_EQUAL_HEX8(b2, m.b2);
    TEST_ASSERT_EQUAL_HEX8(b3, m.b3);
}

void test_channel_messages() {
    auto r = parse({0x90, 60, 100, 0xB2, 7, 127, 0xC0, 42, 0xE1, 0x00, 0x40});
    TEST_ASSERT_EQUAL(4, r.size());
    expectPacket(r[0], 0x09, 0x90, 60, 100);
    expectPacket(r[1], 0x0B, 0xB2, 7, 127);
    expectPacket(r[2], 0x0C, 0xC0, 42, 0);
    expectPacket(r[3], 0x0E, 0xE1, 0x00, 0x40);
}

void test_running_status() {
    auto r = parse({0xB0, 7, 1, 7, 2, 7, 3, 0xC0, 5, 6});
    TEST_ASSERT_EQUAL(5, r.size());
    expectPacket(r[0], 0x0B, 0xB0, 7, 1);
    expectPacket(r[2], 0x0B, 0xB0, 7, 3);
    expectPacket(r[3], 0x0C, 0xC0, 5, 0);
    expectPacket(r[4], 0x0C, 0xC0, 6, 0);
}

void test_realtime_inside_message() {
    // hodiny uprostred Note On nesmi zpravu rozbit ani zrusit running status
    auto r = parse({0x90, 60, 0xF8, 100, 61, 0xFE, 0});
    TEST_ASSERT_EQUAL(4, r.size());
    expectPacket(r[0], 0x0F, 0xF8, 0, 0);
    expectPacket(r[1], 0x09, 0x90, 60, 100);
    expectPacket(r[2], 0x0F, 0xFE, 0, 0);
    expectPacket(r[3], 0x09, 0x90, 61, 0);
}

void test_data_without_status_ignored() {
    auto r = parse({1, 2, 3, 0xF7, 0x80, 10, 20});
    TEST_ASSERT_EQUAL(1, r.size());
    expectPacket(r[0], 0x08, 0x80, 10, 20);
}

void test_sysex_lengths() {
    // delky 2 az 7 bajtu pokryji vsechny tri zpusoby ukonceni (CIN 5, 6, 7)
    auto r2 = parse({0xF0, 0xF7});
    TEST_ASSERT_EQUAL(1, r2.size());
    expectPacket(r2[0], 0x06, 0xF0, 0xF7, 0);

    auto r3 = parse({0xF0, 0x41, 0xF7});
    TEST_ASSERT_EQUAL(1, r3.size());
    expectPacket(r3[0], 0x07, 0xF0, 0x41, 0xF7);

    auto r4 = parse({0xF0, 0x41, 0x10, 0xF7});
    TEST_ASSERT_EQUAL(2, r4.size());
    expectPacket(r4[0], 0x04, 0xF0, 0x41, 0x10);
    expectPacket(r4[1], 0x05, 0xF7, 0, 0);

    auto r5 = parse({0xF0, 1, 2, 3, 0xF7});
    TEST_ASSERT_EQUAL(2, r5.size());
    expectPacket(r5[1], 0x06, 3, 0xF7, 0);

    auto r6 = parse({0xF0, 1, 2, 3, 4, 0xF7});
    TEST_ASSERT_EQUAL(2, r6.size());
    expectPacket(r6[1], 0x07, 3, 4, 0xF7);
}

void test_sysex_roundtrip_long() {
    std::vector<uint8_t> in = {0xF0, 0x41, 0x00, 0x79, 0x12};
    for (int i = 0; i < 301; i++) in.push_back((uint8_t)(i & 0x7F));
    in.push_back(0xF7);
    auto packets = parse(in);
    auto out = toBytes(packets);
    TEST_ASSERT_EQUAL(in.size(), out.size());
    TEST_ASSERT_EQUAL_UINT8_ARRAY(in.data(), out.data(), in.size());
    for (size_t i = 0; i + 1 < packets.size(); i++) TEST_ASSERT_TRUE(usbPacketSysexContinues(packets[i].header));
    TEST_ASSERT_TRUE(usbPacketSysexEnds(packets.back().header));
}

void test_sysex_flag_and_realtime() {
    DinToUsb p;
    MidiPacket m;
    TEST_ASSERT_FALSE(p.inSysex());
    TEST_ASSERT_FALSE(p.feed(0xF0, m));
    TEST_ASSERT_TRUE(p.inSysex());
    TEST_ASSERT_FALSE(p.feed(0x41, m));
    TEST_ASSERT_TRUE(p.feed(0xF8, m));  // hodiny uprostred SysEx
    expectPacket(m, 0x0F, 0xF8, 0, 0);
    TEST_ASSERT_TRUE(p.inSysex());
    TEST_ASSERT_TRUE(p.feed(0x10, m));
    expectPacket(m, 0x04, 0xF0, 0x41, 0x10);
    TEST_ASSERT_TRUE(p.feed(0xF7, m));
    expectPacket(m, 0x05, 0xF7, 0, 0);
    TEST_ASSERT_FALSE(p.inSysex());
}

void test_sysex_aborted_by_status() {
    // SysEx bez konce, po nem normalni zprava: SysEx se zahodi, zprava projde
    auto r = parse({0xF0, 1, 0x90, 60, 100});
    TEST_ASSERT_EQUAL(1, r.size());
    expectPacket(r[0], 0x09, 0x90, 60, 100);
}

void test_reset_drops_partial() {
    DinToUsb p;
    MidiPacket m;
    p.feed(0xF0, m);
    p.feed(1, m);
    p.reset();
    TEST_ASSERT_FALSE(p.inSysex());
    TEST_ASSERT_FALSE(p.feed(2, m));
    TEST_ASSERT_FALSE(p.feed(3, m));
}

void test_system_common() {
    auto r = parse({0xF1, 0x23, 0xF2, 0x10, 0x20, 0xF3, 5, 0xF6, 9});
    TEST_ASSERT_EQUAL(4, r.size());
    expectPacket(r[0], 0x02, 0xF1, 0x23, 0);
    expectPacket(r[1], 0x03, 0xF2, 0x10, 0x20);
    expectPacket(r[2], 0x02, 0xF3, 5, 0);
    expectPacket(r[3], 0x05, 0xF6, 0, 0);  // posledni datovy bajt 9 uz nema stav
}

void test_packet_length() {
    TEST_ASSERT_EQUAL(3, usbPacketLength(0x09));
    TEST_ASSERT_EQUAL(3, usbPacketLength(0x1B));  // jiny kabel, stejny CIN
    TEST_ASSERT_EQUAL(2, usbPacketLength(0x0C));
    TEST_ASSERT_EQUAL(2, usbPacketLength(0x0D));
    TEST_ASSERT_EQUAL(1, usbPacketLength(0x0F));
    TEST_ASSERT_EQUAL(1, usbPacketLength(0x05));
    TEST_ASSERT_EQUAL(0, usbPacketLength(0x00));
    TEST_ASSERT_EQUAL(0, usbPacketLength(0x01));
}

void test_program_change_packet() {
    expectPacket(programChangePacket(1, 42), 0x0C, 0xC0, 42, 0);
    expectPacket(programChangePacket(16, 99), 0x0C, 0xCF, 99, 0);
}

}  // namespace

void setUp() {}
void tearDown() {}

int main(int, char **) {
    UNITY_BEGIN();
    RUN_TEST(test_channel_messages);
    RUN_TEST(test_running_status);
    RUN_TEST(test_realtime_inside_message);
    RUN_TEST(test_data_without_status_ignored);
    RUN_TEST(test_sysex_lengths);
    RUN_TEST(test_sysex_roundtrip_long);
    RUN_TEST(test_sysex_flag_and_realtime);
    RUN_TEST(test_sysex_aborted_by_status);
    RUN_TEST(test_reset_drops_partial);
    RUN_TEST(test_system_common);
    RUN_TEST(test_packet_length);
    RUN_TEST(test_program_change_packet);
    return UNITY_END();
}
