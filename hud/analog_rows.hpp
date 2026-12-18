#pragma once
// The analog receiver's rows on the menu every receiver shares (ui/menu_rows.hpp
// lists them: analog_rows, and RADIO's Receiver): each as a control - its
// value and choices, read from the receiver's state - and what a change to it
// does. Its settings apply as they are stepped and the receiver keeps them;
// Receiver waits for OK (the box switches between HD and ANALOG, which the
// OSD does: analog_switch). Channel, Reset Picture, Diagnostic Capture and
// HUD Style are the OSD's too: they open its page, or need its state.
#include <string>

#include "system/gnd/analog.hpp"
#include "ui/backend_state.hpp"

namespace hud {

// Frequency's range, 1 MHz a step: the band table's lowest channel to the top of 5.8.
inline constexpr int kAnalogFreqMin = 4990, kAnalogFreqMax = 6000;

// The rows' controls from the receiver's state: Receiver (HD or ANALOG, as
// it is now) and, while it is on, the receiver's settings and readings, the
// Channel row's value included.
void analog_controls(kestrel_ui::BackendState& b, const gnd::AnalogState& s);
// A change to one of the receiver's own settings, told to it (false: not one
// of them - Receiver and the OSD's rows are not).
bool analog_apply(const std::string& id, int value, gnd::Analog& a);

}  // namespace hud
