#pragma once
// The web server's settings (see Setting, base/settings.hpp), every receiver's.

#include "base/settings.hpp"

namespace httpd::setting {

// The web server runs (the VRX Pro's live view with it).
inline constexpr Setting<bool> web_stream{"web_stream", true};
inline constexpr Setting<int> web_port{"web_port", 80};

}  // namespace httpd::setting
