#pragma once

#include <atomic>

// l4d2vr_debug.log is std::cout (dllmain.cpp). Diagnostic events that come often in normal play
// (walking in the room, at walls) are only logged if this is true: in Debug and RelWithDebInfo, in
// Release with the launch option -l4d2vr_verbose. Otherwise the log grows all the time while playing.
bool VerboseLog();

// For a message that can come again and again (an event, a state changing back and forth, two
// players): at most `times` per map, also with VerboseLog; the last one says so (More()).
//   static LogLimit limit(10);
//   if (limit.Take()) std::cout << "[X] something" << limit.More() << "\n";
class LogLimit
{
public:
    explicit LogLimit(int times) : m_Times(times) {}

    bool Take()
    {
        const unsigned map = s_Map;
        if (m_Map != map)
        {
            m_Map = map;
            m_Left = m_Times;
        }
        if (m_Left <= 0)
            return false;
        --m_Left;
        return true;
    }

    const char *More() const { return m_Left == 0 ? " (no more of these on this map)" : ""; }

    // A map begins to load: all limits start anew.
    static void NewMap() { ++s_Map; }

private:
    int m_Times, m_Left = 0;
    unsigned m_Map = ~0u;
    static inline std::atomic<unsigned> s_Map = 0;
};
