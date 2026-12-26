// In place of src/StandaloneSettings.cpp, which asks JUCE's standalone app: there is none here.

#include "StandaloneSettings.h"

void StandaloneSettings::load() {}
bool StandaloneSettings::getSendMidiClock() { return false; }
void StandaloneSettings::setSendMidiClock(bool) {}
bool StandaloneSettings::getSendMidiTransport() { return false; }
void StandaloneSettings::setSendMidiTransport(bool) {}
