#pragma once

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace quad_views {
    namespace fs = std::filesystem;

    inline std::string read_settings(const fs::path& path)
    {
        std::ifstream file;
        file.exceptions(std::ios::failbit | std::ios::badbit);
        file.open(path);
        file.exceptions(std::ios::badbit);

        std::string text;
        for (std::string line; std::getline(file, line);) {
            if (line.ends_with('\r')) {
                line.pop_back();
            }
            text += line + '\n';
        }

        if (text.starts_with("\xef\xbb\xbf")) {
            text.erase(0, 3);
        }

        return text;
    }

    inline std::string merge_settings(std::string_view defaults, const std::string& plugin, const std::string& local)
    {
        struct Setting {
            std::string_view source;
            std::string section;
            std::string key;
            std::string value;
            bool overridden = false;
        };

        std::vector<Setting> settings;
        auto parse = [&](std::string_view source, const std::string& text) {
            std::istringstream input(text);
            std::string section;
            for (std::string line; std::getline(input, line);) {
                auto trim = [](std::string_view s) {
                    const auto first = s.find_first_not_of(" \t\r");
                    return first == s.npos ? std::string_view { } : s.substr(first, s.find_last_not_of(" \t\r") - first + 1);
                };
                const auto entry = trim(line);
                if (entry.empty() || entry.starts_with('#') || entry.starts_with("//") || entry.starts_with(';')) {
                    continue;
                }
                if (entry.starts_with('[') && entry.ends_with(']')) {
                    section = entry == "[]" ? "" : entry;
                    continue;
                }
                const auto equal = entry.find('=');
                if (equal == entry.npos) {
                    continue;
                }
                const auto key = trim(entry.substr(0, equal));
                const auto value = trim(entry.substr(equal + 1));
                if (!key.empty() && !value.empty()) {
                    settings.push_back({ source, section, std::string(key), std::string(value) });
                }
            }
        };

        parse("openRBRVR defaults (settings-quadviews.cfg)", std::string(defaults));
        parse("Plugins/openRBRVR/quad-views-foveated/settings.cfg", plugin);
        parse(R"(%LOCALAPPDATA%\quad-views-foveated\settings.cfg)", local);

        // Replace headset-specific settings from an earlier files
        std::set<std::pair<std::string, std::string>> seen;
        for (auto it = settings.rbegin(); it != settings.rend(); ++it) {
            it->overridden = seen.contains({ "", it->key }) || !seen.emplace(it->section, it->key).second;
        }

        std::stable_partition(settings.begin(), settings.end(), [](const Setting& s) { return s.section.empty(); });
        std::ostringstream output;
        output << "# Edit this file directly. The old settings.cfg files were imported once.\n"
                  "# Commented settings were overridden during import.\n";

        std::string_view source;
        std::string_view section;
        for (const auto& setting : settings) {
            if (setting.source != source || setting.section.empty() != section.empty()) {
                source = setting.source;
                output << "\n# " << (setting.section.empty() ? "Global" : "Conditional") << " settings from " << source << '\n';
                section = { };
            }

            if (section != setting.section) {
                section = setting.section;
                output << section << '\n';
            }

            if (setting.overridden) {
                output << "# ";
            }

            output << setting.key << '=' << setting.value << '\n';
        }

        return output.str();
    }

    inline void migrate_settings(const fs::path& directory, const fs::path& local_app_data, std::string_view defaults)
    {
        const auto legacy = directory / "settings.cfg";
        const auto target = directory / "settings-quadviews.cfg";
        if (!fs::exists(legacy) || (fs::exists(target) && read_settings(target) != defaults)) {
            return;
        }

        const auto local = local_app_data / "quad-views-foveated" / "settings.cfg";
        const auto merged = merge_settings(defaults, read_settings(legacy),
            !local_app_data.empty() && fs::exists(local) ? read_settings(local) : "");

        const auto temp = directory / "settings-quadviews.cfg.tmp";
        std::ofstream file;
        file.exceptions(std::ios::failbit | std::ios::badbit);
        file.open(temp);
        file << merged;
        file.close();
        fs::rename(temp, target);
        fs::remove(legacy);
    }
}
