#pragma once
// main()'s own settings (see Setting, base/settings.hpp). The command line
// overrides them for its run only. codec and link are no longer used (files
// written before may still hold them).

#include <string>

#include "base/settings.hpp"

namespace app::setting {

inline constexpr Setting<std::string> decoder_name{"decoder_name", "rkmpp"};
inline constexpr Setting<std::string> codec{"codec", ""};
inline constexpr Setting<std::string> link{"link", ""};
// The channel (1-16) a radio sends its keys on, in CRSF or SBUS into the
// box's UART (platform/rc_buttons.hpp); 0 is none. 16: the fpvOS Nav tool's
// mix on CH16, the radio's external module sending CH1-CH16.
inline constexpr Setting<int> rc_buttons_channel{"rc_buttons_channel", 16};

}  // namespace app::setting
