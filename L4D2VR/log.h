#pragma once

// l4d2vr_debug.log is std::cout (dllmain.cpp). Diagnostic events that come often in normal play
// (walking in the room, at walls) are only logged if this is true: in Debug and RelWithDebInfo, in
// Release with the launch option -l4d2vr_verbose. Otherwise the log grows all the time while playing.
bool VerboseLog();
