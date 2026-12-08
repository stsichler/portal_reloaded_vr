// Updates keep the player's VR\config.txt: the release ships VR\config.default.txt (L4D2VR\config.txt
// of the repository), the mod makes config.txt from it if it's missing and adds the keys that are
// new in it, with their comments. The first line names the mod version whose defaults the file
// has; a migration (a value still at a former default gets the current default line, once) only
// runs for files older than the version that brought it. Taken over from Portal: Revolution VR.
#include "vr.h"
#include <iostream>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <string>
#include <vector>
#include <iterator>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace
{
    // A release tag as a list of its numbers: "v0.2.0p1-reloaded.4" is 0, 2, 0, 1, 4; compared
    // element by element, so later releases are greater as long as the tags keep this scheme.
    // Empty for names without numbers, like the "dev" of builds outside releases.
    using Version = std::vector<int>;

    Version ParseVersion(const std::string &text)
    {
        Version version;
        for (size_t i = 0; i < text.size();)
        {
            if (!isdigit((unsigned char)text[i]))
            {
                ++i;
                continue;
            }
            const size_t start = i;
            while (i < text.size() && isdigit((unsigned char)text[i]) && i - start < 6)
                ++i;
            version.push_back(std::stoi(text.substr(start, i - start)));
        }
        return version;
    }

    // The newest release whose defaults a file can be assumed to have without a version line
    // written by a release. Raise it to the release that brings a migration, with the migration.
    const char *const kNewestMigration = "v0.2.0p1-reloaded.5";
    const std::string kVersionPrefix = "# l4d2vr ", kVersionSuffix = " (do not edit this line!)";

    bool Read(const char *path, std::string &text)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file)
            return false;
        text.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        return true;
    }

    // The key as ParseConfigFile reads it; empty for comments and lines without one.
    std::string KeyOf(const std::string &line)
    {
        const size_t equals = line.find('=');
        return equals == std::string::npos || line[0] == '#' ? std::string() : line.substr(0, equals);
    }

    // The value of a line with a key, without a comment and surrounding spaces.
    std::string ValueOf(const std::string &line)
    {
        const size_t equals = line.find('=');
        std::string value = line.substr(equals + 1, line.find('#', equals) - equals - 1);
        value.erase(0, value.find_first_not_of(" \t"));
        value.erase(value.find_last_not_of(" \t") + 1);
        return value;
    }
}

void VR::CompleteConfigFile()
{
    // The line for a file of fileVersion (its text, empty without one): never older than it, this
    // build or the newest migration.
    const auto versionLine = [](const std::string &fileVersion)
    {
        std::string newest = kNewestMigration;
        for (const std::string &candidate : { fileVersion, std::string(L4D2VR_VERSION) })
            if (ParseVersion(candidate) > ParseVersion(newest))
                newest = candidate;
        return kVersionPrefix + newest + kVersionSuffix;
    };

    std::string defaults;
    if (!Read("VR\\config.default.txt", defaults))
    {
        std::cout << "VR\\config.default.txt missing, config.txt not checked\n";
        return;
    }
    std::string text;
    if (!Read("VR\\config.txt", text))
    {
        std::ofstream file("VR\\config.txt", std::ios::binary);
        file << versionLine("") << (defaults.find("\r\n") != std::string::npos ? "\r\n" : "\n") << defaults;
        std::cout << (file ? "VR\\config.txt made from config.default.txt" : "Can't make VR\\config.txt") << "\n";
        return;
    }

    std::unordered_map<std::string, std::string> defaultLines;
    std::vector<std::string> defaultKeys;
    {
        std::istringstream lines(defaults);
        for (std::string line; std::getline(lines, line);)
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            const std::string key = KeyOf(line);
            if (!key.empty() && defaultLines.emplace(key, line).second)
                defaultKeys.push_back(key);
        }
    }

    const char *newline = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    std::vector<std::string> lines;
    std::unordered_map<std::string, bool> keys;
    std::string fileVersion; // empty: written before the version line, up to v0.2.0p1-reloaded.4
    std::vector<std::string> versionLines; // normally one, the first line
    bool versionLineFirst = false;
    {
        std::istringstream stream(text);
        for (std::string line; std::getline(stream, line);)
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.compare(0, kVersionPrefix.size(), kVersionPrefix) == 0)
            {
                if (versionLines.empty())
                {
                    const size_t start = kVersionPrefix.size();
                    fileVersion = line.substr(start, line.find(' ', start) - start);
                    versionLineFirst = lines.empty();
                }
                versionLines.push_back(line);
                continue;
            }
            if (const std::string key = KeyOf(line); !key.empty())
                keys[key] = true;
            lines.push_back(line);
        }
    }

    // Migrations go here: for files with ParseVersion(fileVersion) older than the release that
    // changes a default, replace the line of a value still at the former default with
    // defaultLines[key], and raise kNewestMigration to that release.
    bool migrated = false;
    const auto migrate = [&](const char *release, const char *key, const char *formerDefault)
    {
        if (!(ParseVersion(fileVersion) < ParseVersion(release)) || !defaultLines.count(key))
            return;
        for (std::string &line : lines)
        {
            if (KeyOf(line) == key && ValueOf(line) == formerDefault && line != defaultLines[key])
            {
                std::cout << "config.txt: " << key << " was " << formerDefault << ", the former default: now "
                          << ValueOf(defaultLines[key]) << "\n";
                line = defaultLines[key];
                migrated = true;
            }
        }
    };
    // SeatedHeightOffset (source units above the game's eye height 64) becomes BodyHeight with the
    // eye height the player had, in meters at the file's VRScale. The defaults (43.2 with 4) give
    // the default line. Without BodyHeight in config.default.txt (older package files) it stays.
    if (keys.count("SeatedHeightOffset") && defaultLines.count("BodyHeight"))
    {
        float oldScale = 43.2f;
        for (const std::string &line : lines)
            if (KeyOf(line) == "VRScale")
                oldScale = std::strtof(ValueOf(line).c_str(), nullptr);
        const std::string &defaultLine = defaultLines["BodyHeight"];
        for (auto line = lines.begin(); line != lines.end();)
        {
            if (KeyOf(*line) != "SeatedHeightOffset")
            {
                ++line;
                continue;
            }
            migrated = true;
            if (keys.count("BodyHeight"))
            {
                std::cout << "config.txt: SeatedHeightOffset removed, BodyHeight replaces it\n";
                line = lines.erase(line);
                continue;
            }
            const std::string offsetText = ValueOf(*line);
            char *end = nullptr;
            const float offset = std::strtof(offsetText.c_str(), &end);
            if (offsetText.empty() || *end != '\0' || !(oldScale > 0) || (oldScale == 43.2f && offset == 4.0f))
                *line = defaultLine;
            else
            {
                const size_t comment = defaultLine.find(" #");
                *line = "BodyHeight=" + std::to_string(std::lround((64 + offset) / oldScale * 100 + VR::kEyeBelowCrown))
                    + (comment == std::string::npos ? "" : defaultLine.substr(comment));
            }
            keys["BodyHeight"] = true;
            std::cout << "config.txt: SeatedHeightOffset became " << KeyOf(*line) << "=" << ValueOf(*line) << "\n";
            ++line;
        }
    }
    // Defaults of Portal: Revolution VR (Stefan, 2026-12-08); CameraUprightRecoverySpeed is
    // replaced by CameraUprightRecoveryTime, a stale line of it is ignored. VRScale 44.7: the
    // player 1.70 m tall; keyboards and desks fit, railings and doors would want more.
    migrate("v0.2.0p1-reloaded.5", "VRScale", "43.2");
    migrate("v0.2.0p1-reloaded.5", "SnapTurnAngle", "45.0");
    migrate("v0.2.0p1-reloaded.5", "ApplyPitchAndRollPortalRotationOffset", "false");
    // The aim dot instead of the laser (Stefan, 2026-12-08), as in Portal: Revolution VR.
    migrate("v0.2.0p1-reloaded.5", "AimMode", "2");

    const std::string newVersionLine = versionLine(fileVersion);
    const bool changed = migrated || !versionLineFirst || versionLines.size() != 1 || versionLines[0] != newVersionLine;
    if (changed)
    {
        std::cout << "config.txt: version line " << newVersionLine << "\n";
        std::string updated = newVersionLine + newline;
        for (const std::string &line : lines)
            updated += line + newline;
        text = updated;
    }

    std::string added;
    for (const std::string &key : defaultKeys)
    {
        if (keys.count(key))
            continue;
        added += defaultLines[key] + newline;
        std::cout << "Config entry '" << key << "' added to config.txt\n";
    }
    if (added.empty() && !changed)
        return;
    if (!text.empty() && text.back() != '\n')
        text += newline;
    std::ofstream file("VR\\config.txt", std::ios::binary | std::ios::trunc);
    file << text << added;
    if (!file)
        std::cout << "Can't write VR\\config.txt\n";
}
