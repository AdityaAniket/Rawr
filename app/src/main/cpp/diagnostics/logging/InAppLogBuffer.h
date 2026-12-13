#pragma once

#include <string>

namespace rawrcam::diagnostics {

// Copies the bounded in-process ring buffer of __android_log_print lines
// formatted in standard `logcat -v threadtime` format.
std::string copyInAppLogcat();

}  // namespace rawrcam::diagnostics
