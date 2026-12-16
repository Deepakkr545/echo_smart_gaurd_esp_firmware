#pragma once
struct FakeEeprom { unsigned char bytes[1024]; void begin(int) {} void write(int i, unsigned char v) { bytes[i] = v; } bool end() { return true; } };
inline FakeEeprom EEPROM;
