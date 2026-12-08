// Vtables by RTTI name: type descriptor (vftable pointer, spare, ".?AVName@@"), complete object
// locator (signature 0, offset, cd offset, type descriptor, class descriptor: absolute addresses
// on x86), and the vtable right after a pointer to the locator.
#include "vtables.h"
#include <Windows.h>
#include <algorithm>
#include <iostream>
#include <string>
#include <vector>

namespace
{
    struct Section
    {
        uint8_t *begin;
        uint8_t *end;
    };

    // The module's sections that hold code or data (RTTI lives in .rdata).
    std::vector<Section> Sections(uint8_t *base, bool code)
    {
        std::vector<Section> sections;
        auto dos = reinterpret_cast<IMAGE_DOS_HEADER *>(base);
        auto nt = reinterpret_cast<IMAGE_NT_HEADERS32 *>(base + dos->e_lfanew);
        IMAGE_SECTION_HEADER *section = IMAGE_FIRST_SECTION(nt);
        for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
        {
            if (((section->Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0) != code)
                continue;
            uint8_t *begin = base + section->VirtualAddress;
            sections.push_back({ begin, begin + section->Misc.VirtualSize });
        }
        return sections;
    }
}

void **VTables::Find(const char *module, const char *className, uint32_t offset)
{
    auto base = reinterpret_cast<uint8_t *>(GetModuleHandleA(module));
    if (!base)
        return nullptr;
    const std::vector<Section> sections = Sections(base, false);

    const std::string name = std::string(".?AV") + className + "@@";
    const char *nameBegin = name.c_str(), *nameEnd = nameBegin + name.size() + 1; // with the terminating 0
    uint8_t *typeDescriptor = nullptr;
    for (const Section &section : sections)
    {
        uint8_t *found = std::search(section.begin, section.end, nameBegin, nameEnd);
        if (found != section.end)
        {
            typeDescriptor = found - 8;
            break;
        }
    }
    if (!typeDescriptor)
        return nullptr;

    uint8_t *locator = nullptr;
    for (const Section &section : sections)
    {
        for (uint8_t *p = section.begin; p + 20 <= section.end && !locator; p += 4)
        {
            auto fields = reinterpret_cast<const uint32_t *>(p);
            if (fields[0] == 0 && fields[1] == offset && fields[3] == reinterpret_cast<uint32_t>(typeDescriptor))
                locator = p;
        }
        if (locator)
            break;
    }
    if (!locator)
        return nullptr;

    for (const Section &section : sections)
    {
        for (uint8_t *p = section.begin; p + 8 <= section.end; p += 4)
        {
            if (*reinterpret_cast<uint8_t **>(p) == locator)
                return reinterpret_cast<void **>(p + 4);
        }
    }
    return nullptr;
}

int VTables::Length(void *const *vtable, const char *module)
{
    auto base = reinterpret_cast<uint8_t *>(GetModuleHandleA(module));
    if (!base || !vtable)
        return 0;
    const std::vector<Section> code = Sections(base, true);
    int length = 0;
    for (;; ++length)
    {
        const auto entry = static_cast<const uint8_t *>(vtable[length]);
        if (std::none_of(code.begin(), code.end(), [entry](const Section &section) { return entry >= section.begin && entry < section.end; }))
            return length;
    }
}

void **VTables::FindChecked(const char *module, const char *className, int length, uint32_t offset)
{
    void **vtable = Find(module, className, offset);
    if (!vtable)
    {
        std::cout << "[Hooks] " << className << " not found in " << module << ": the game has changed, what uses it stays off\n";
        return nullptr;
    }
    const int found = Length(vtable, module);
    if (found == length)
        return vtable;
    std::cout << "[Hooks] " << className << " in " << module << " has " << found << " vtable entries instead of " << length
              << ": the game has changed, what uses them stays off\n";
    return nullptr;
}

void *VTables::FollowJump(void *function)
{
    auto code = static_cast<uint8_t *>(function);
    return code && *code == 0xE9 ? code + 5 + *reinterpret_cast<int32_t *>(code + 1) : function;
}
