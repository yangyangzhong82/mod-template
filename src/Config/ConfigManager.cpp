#include "ConfigManager.h"
#include "ConfigSerialization.h"
#include "I18n/I18n.h"
#include "mod/Global.h"
#include <Windows.h>
#include <exception>
#include <filesystem>
#include <fmt/std.h>
#include <fstream>
#include <functional>
#include <nlohmann/json.hpp>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace my_mod {

namespace {

struct RootObjectRange {
    size_t openBrace;
    size_t closeBrace;
};

using JsonPath = std::vector<std::string>;

struct MissingObjectEntries {
    JsonPath                                             objectPath;
    std::vector<std::pair<std::string, nlohmann::json>> entries;
};

std::optional<RootObjectRange> findRootObjectRange(std::string_view text) {
    enum class ParseState { Normal, String, LineComment, BlockComment };

    ParseState state   = ParseState::Normal;
    bool       escaped = false;
    int        depth   = 0;
    size_t     openPos = std::string_view::npos;

    for (size_t i = 0; i < text.size(); ++i) {
        const char ch   = text[i];
        const char next = i + 1 < text.size() ? text[i + 1] : '\0';

        switch (state) {
        case ParseState::Normal:
            if (ch == '"') {
                state   = ParseState::String;
                escaped = false;
                continue;
            }
            if (ch == '/' && next == '/') {
                state = ParseState::LineComment;
                ++i;
                continue;
            }
            if (ch == '/' && next == '*') {
                state = ParseState::BlockComment;
                ++i;
                continue;
            }
            if (ch == '{') {
                if (depth == 0) {
                    openPos = i;
                }
                ++depth;
                continue;
            }
            if (ch == '}') {
                if (depth <= 0) {
                    return std::nullopt;
                }
                --depth;
                if (depth == 0) {
                    if (openPos == std::string_view::npos) {
                        return std::nullopt;
                    }
                    return RootObjectRange{openPos, i};
                }
            }
            break;
        case ParseState::String:
            if (escaped) {
                escaped = false;
                continue;
            }
            if (ch == '\\') {
                escaped = true;
                continue;
            }
            if (ch == '"') {
                state = ParseState::Normal;
            }
            break;
        case ParseState::LineComment:
            if (ch == '\n') {
                state = ParseState::Normal;
            }
            break;
        case ParseState::BlockComment:
            if (ch == '*' && next == '/') {
                state = ParseState::Normal;
                ++i;
            }
            break;
        }
    }
    return std::nullopt;
}

std::string detectLineEnding(std::string_view text) {
    return text.find("\r\n") != std::string_view::npos ? "\r\n" : "\n";
}

std::string detectIndent(std::string_view text, size_t openBracePos, size_t closeBracePos) {
    size_t lineStart = openBracePos + 1;
    while (lineStart < closeBracePos) {
        size_t lineEnd = text.find('\n', lineStart);
        if (lineEnd == std::string_view::npos || lineEnd > closeBracePos) {
            lineEnd = closeBracePos;
        }

        auto   line = text.substr(lineStart, lineEnd - lineStart);
        size_t i    = 0;
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) {
            ++i;
        }
        if (i < line.size() && line[i] == '"') {
            return std::string(line.substr(0, i));
        }

        if (lineEnd == closeBracePos) {
            break;
        }
        lineStart = lineEnd + 1;
    }
    const auto fallbackLineStart = text.rfind('\n', openBracePos);
    const auto begin             = fallbackLineStart == std::string_view::npos ? 0 : fallbackLineStart + 1;
    size_t     i         = begin;
    while (i < openBracePos && (text[i] == ' ' || text[i] == '\t')) {
        ++i;
    }
    return std::string(text.substr(begin, i - begin)) + "    ";
}

std::optional<size_t> findMatchingObjectEnd(std::string_view text, size_t openBracePos) {
    enum class ParseState { Normal, String, LineComment, BlockComment };

    ParseState state   = ParseState::Normal;
    bool       escaped = false;
    int        depth   = 0;

    for (size_t i = openBracePos; i < text.size(); ++i) {
        const char ch   = text[i];
        const char next = i + 1 < text.size() ? text[i + 1] : '\0';

        switch (state) {
        case ParseState::Normal:
            if (ch == '"') {
                state   = ParseState::String;
                escaped = false;
            } else if (ch == '/' && next == '/') {
                state = ParseState::LineComment;
                ++i;
            } else if (ch == '/' && next == '*') {
                state = ParseState::BlockComment;
                ++i;
            } else if (ch == '{') {
                ++depth;
            } else if (ch == '}') {
                if (--depth == 0) {
                    return i;
                }
                if (depth < 0) {
                    return std::nullopt;
                }
            }
            break;
        case ParseState::String:
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                state = ParseState::Normal;
            }
            break;
        case ParseState::LineComment:
            if (ch == '\n') {
                state = ParseState::Normal;
            }
            break;
        case ParseState::BlockComment:
            if (ch == '*' && next == '/') {
                state = ParseState::Normal;
                ++i;
            }
            break;
        }
    }
    return std::nullopt;
}

std::optional<std::string> parseJsonString(std::string_view text, size_t begin, size_t end) {
    try {
        return nlohmann::json::parse(text.substr(begin, end - begin + 1)).get<std::string>();
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

std::optional<RootObjectRange> findObjectRangeForPath(std::string_view text, JsonPath const& path) {
    auto current = findRootObjectRange(text);
    if (!current.has_value()) {
        return std::nullopt;
    }

    for (const auto& segment : path) {
        enum class ParseState { Normal, String, LineComment, BlockComment };

        ParseState state       = ParseState::Normal;
        bool       escaped     = false;
        int        objectDepth = 0;
        int        arrayDepth  = 0;
        bool       found       = false;

        for (size_t i = current->openBrace + 1; i < current->closeBrace && !found; ++i) {
            const char ch   = text[i];
            const char next = i + 1 < text.size() ? text[i + 1] : '\0';

            switch (state) {
            case ParseState::Normal:
                if (ch == '"') {
                    const size_t stringBegin = i;
                    state                    = ParseState::String;
                    escaped                  = false;
                    for (++i; i < current->closeBrace; ++i) {
                        if (escaped) {
                            escaped = false;
                        } else if (text[i] == '\\') {
                            escaped = true;
                        } else if (text[i] == '"') {
                            break;
                        }
                    }
                    if (i >= current->closeBrace) {
                        return std::nullopt;
                    }
                    state = ParseState::Normal;

                    if (objectDepth != 0 || arrayDepth != 0) {
                        break;
                    }

                    auto key = parseJsonString(text, stringBegin, i);
                    if (!key.has_value() || *key != segment) {
                        break;
                    }

                    size_t cursor = i + 1;
                    while (cursor < current->closeBrace) {
                        if (text[cursor] == ' ' || text[cursor] == '\t' || text[cursor] == '\r' || text[cursor] == '\n') {
                            ++cursor;
                        } else if (text[cursor] == '/' && cursor + 1 < current->closeBrace && text[cursor + 1] == '/') {
                            cursor += 2;
                            while (cursor < current->closeBrace && text[cursor] != '\n') {
                                ++cursor;
                            }
                        } else if (text[cursor] == '/' && cursor + 1 < current->closeBrace && text[cursor + 1] == '*') {
                            cursor += 2;
                            while (cursor + 1 < current->closeBrace && !(text[cursor] == '*' && text[cursor + 1] == '/')) {
                                ++cursor;
                            }
                            cursor += 2;
                        } else {
                            break;
                        }
                    }
                    if (cursor >= current->closeBrace || text[cursor] != ':') {
                        return std::nullopt;
                    }
                    ++cursor;
                    while (cursor < current->closeBrace && (text[cursor] == ' ' || text[cursor] == '\t' || text[cursor] == '\r' || text[cursor] == '\n')) {
                        ++cursor;
                    }
                    if (cursor >= current->closeBrace || text[cursor] != '{') {
                        return std::nullopt;
                    }
                    auto closeBrace = findMatchingObjectEnd(text, cursor);
                    if (!closeBrace.has_value()) {
                        return std::nullopt;
                    }
                    current = RootObjectRange{cursor, *closeBrace};
                    found   = true;
                } else if (ch == '/' && next == '/') {
                    state = ParseState::LineComment;
                    ++i;
                } else if (ch == '/' && next == '*') {
                    state = ParseState::BlockComment;
                    ++i;
                } else if (ch == '{') {
                    ++objectDepth;
                } else if (ch == '}') {
                    --objectDepth;
                } else if (ch == '[') {
                    ++arrayDepth;
                } else if (ch == ']') {
                    --arrayDepth;
                }
                break;
            case ParseState::String:
                if (escaped) {
                    escaped = false;
                } else if (ch == '\\') {
                    escaped = true;
                } else if (ch == '"') {
                    state = ParseState::Normal;
                }
                break;
            case ParseState::LineComment:
                if (ch == '\n') {
                    state = ParseState::Normal;
                }
                break;
            case ParseState::BlockComment:
                if (ch == '*' && next == '/') {
                    state = ParseState::Normal;
                    ++i;
                }
                break;
            }
        }

        if (!found) {
            return std::nullopt;
        }
    }

    return current;
}

bool appendMissingKeysPreserveComments(
    std::filesystem::path const& path,
    std::vector<MissingObjectEntries> const& missingObjects
) {
    if (missingObjects.empty()) {
        return true;
    }

    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return false;
    }
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();

    const std::string lineEnding = detectLineEnding(content);
    for (const auto& object : missingObjects) {
        auto range = findObjectRangeForPath(content, object.objectPath);
        if (!range.has_value()) {
            return false;
        }

        const auto indent = detectIndent(content, range->openBrace, range->closeBrace);
        bool       hasExistingMembers = false;
        for (size_t i = range->openBrace + 1; i < range->closeBrace; ++i) {
            if (content[i] == '"') {
                hasExistingMembers = true;
                break;
            }
            if (content[i] != ' ' && content[i] != '\t' && content[i] != '\r' && content[i] != '\n') {
                break;
            }
        }

        std::string patch;
        patch += hasExistingMembers ? "," : "";
        patch += lineEnding;
        for (size_t i = 0; i < object.entries.size(); ++i) {
            const auto& [key, value] = object.entries[i];
            patch += indent;
            patch += nlohmann::json(key).dump();
            patch += ": ";
            patch += value.dump();
            if (i + 1 < object.entries.size()) {
                patch += ",";
            }
            patch += lineEnding;
        }

        const auto lineStart = content.rfind('\n', range->closeBrace);
        const auto closeLineBegin = lineStart == std::string::npos ? 0 : lineStart + 1;
        bool       closeBraceIndented = true;
        for (size_t i = closeLineBegin; i < range->closeBrace; ++i) {
            if (content[i] != ' ' && content[i] != '\t' && content[i] != '\r') {
                closeBraceIndented = false;
                break;
            }
        }
        if (!closeBraceIndented) {
            const auto openLineStart = content.rfind('\n', range->openBrace);
            const auto openLineBegin = openLineStart == std::string::npos ? 0 : openLineStart + 1;
            size_t     baseEnd       = openLineBegin;
            while (baseEnd < range->openBrace && (content[baseEnd] == ' ' || content[baseEnd] == '\t')) {
                ++baseEnd;
            }
            patch += content.substr(openLineBegin, baseEnd - openLineBegin);
        }

        content.insert(range->closeBrace, patch);
    }

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    return out.good();
}

} // namespace

ConfigManager& ConfigManager::getInstance() {
    static ConfigManager instance;
    return instance;
}

ConfigManager::ConfigManager() : mConfig(std::make_unique<Config>()) {}

ConfigManager::~ConfigManager() = default;

bool ConfigManager::load(const std::filesystem::path& path) {
    mConfigPath = path;
    std::ifstream file(path);
    if (!file.is_open()) {
        // 文件不存在，创建默认配置
        logger.info(tr("config.not_found", path));
        if (!save()) {
            return false;
        }
        logger.setLevel(mConfig->logLevel);
        return true;
    }

    std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    file.close();

    nlohmann::json user_json;
    try {
        // 解析用户配置，允许注释
        user_json = nlohmann::json::parse(content, nullptr, true, true);
        // 填充内存中的配置对象。缺失的键将从结构体定义中获取默认值。
        *mConfig = user_json.get<Config>();
    } catch (const nlohmann::json::exception& e) {
        logger.error(tr("config.parse_error", e.what()));
        return false;
    }

    // 检查缺失和未知的键。
    nlohmann::json defaultJson = Config{};
    std::vector<MissingObjectEntries> missingObjects;
    std::vector<std::string>           missingKeys;
    std::vector<std::string>           unknownKeys;

    std::function<void(const nlohmann::json&, const nlohmann::json&, JsonPath)> collectMissingKeys =
        [&](const nlohmann::json& defaults, const nlohmann::json& user, JsonPath path) {
            if (!defaults.is_object() || !user.is_object()) {
                return;
            }

            MissingObjectEntries current{path, {}};
            for (const auto& item : defaults.items()) {
                if (!user.contains(item.key())) {
                    current.entries.emplace_back(item.key(), item.value());
                    auto keyPath = path;
                    keyPath.push_back(item.key());
                    missingKeys.push_back(std::accumulate(
                        keyPath.begin(), keyPath.end(), std::string{}, [](std::string result, std::string const& key) {
                            if (!result.empty()) {
                                result += ".";
                            }
                            return result + key;
                        }
                    ));
                } else if (item.value().is_object() && user.at(item.key()).is_object()) {
                    auto childPath = path;
                    childPath.push_back(item.key());
                    collectMissingKeys(item.value(), user.at(item.key()), std::move(childPath));
                }
            }
            if (!current.entries.empty()) {
                missingObjects.push_back(std::move(current));
            }
        };

    std::function<void(const nlohmann::json&, const nlohmann::json&, std::string)> collectUnknownKeys =
        [&](const nlohmann::json& defaults, const nlohmann::json& user, std::string path) {
            if (!defaults.is_object() || !user.is_object()) {
                return;
            }
            for (const auto& item : user.items()) {
                const auto keyPath = path.empty() ? item.key() : path + "." + item.key();
                if (!defaults.contains(item.key())) {
                    unknownKeys.push_back(keyPath);
                } else if (defaults.at(item.key()).is_object() && item.value().is_object()) {
                    collectUnknownKeys(defaults.at(item.key()), item.value(), keyPath);
                }
            }
        };

    collectMissingKeys(defaultJson, user_json, {});
    collectUnknownKeys(defaultJson, user_json, "");

    if (!missingKeys.empty()) {
        logger.warn(tr("config.missing_keys"));
        logger.warn(tr("config.missing_keys_hint"));
        for (const auto& key : missingKeys) {
            logger.warn(tr("config.missing_key_item", key));
        }
        logger.warn(tr("config.regenerate_hint"));

        if (appendMissingKeysPreserveComments(path, missingObjects)) {
            logger.info(tr("config.updated_missing_keys", missingKeys.size()));
        } else {
            logger.warn(tr("config.update_missing_keys_failed"));
        }
    }
    if (!unknownKeys.empty()) {
        logger.warn(tr("config.unknown_keys"));
        for (const auto& key : unknownKeys) {
            logger.warn(tr("config.unknown_key_item", key));
        }
    }
    logger.setLevel(mConfig->logLevel);

    return true;
}

bool ConfigManager::save() {
    try {
        const std::string content = nlohmann::json(*mConfig).dump(4);
        auto              tempPath = mConfigPath;
        tempPath += ".tmp";

        std::ofstream file;
        file.exceptions(std::ios::failbit | std::ios::badbit);
        file.open(tempPath, std::ios::binary | std::ios::trunc);
        file.write(content.data(), static_cast<std::streamsize>(content.size()));
        file.close();

        // 临时文件写入成功后再替换原配置，支持覆盖已有文件。
        if (!MoveFileExW(tempPath.c_str(), mConfigPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "replace config");
        }
    } catch (const std::exception& e) {
        logger.error(tr("config.save_error", e.what()));
        return false;
    }
    return true;
}


Config& ConfigManager::get() { return *mConfig; }

const Config& ConfigManager::get() const { return *mConfig; }

} // namespace my_mod
