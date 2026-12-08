#pragma once
#include <cstdint>

// Vtables of the game's classes by their RTTI names (x86 MSVC). Taken over from Portal: Revolution
// VR (5deccc1), there for x64.
namespace VTables
{
    // The vtable of className in module (the one of its subobject at offset), nullptr if missing.
    void **Find(const char *module, const char *className, uint32_t offset = 0);

    // Its number of entries: those that point into the module's code.
    int Length(void *const *vtable, const char *module);

    // Find, but nullptr (and a line in the log) if the vtable doesn't have length entries: the game
    // has changed, the indices into it may be wrong.
    void **FindChecked(const char *module, const char *className, int length, uint32_t offset = 0);

    // Where a function starting with a jmp rel32 (E9) goes, else the function itself.
    void *FollowJump(void *function);
}
