#pragma once
#include <string>

// A small text file that says what went wrong, for hosts that show nothing:
//   Mac ~/Library/Logs, Windows %LOCALAPPDATA%, Linux ~/.cache
// It stays on this computer. A line that repeats is written once.
void logLine(const std::string& line);
// Notes the first good frame of each size and device.
void logFrame(const char* device, int w, int h);
