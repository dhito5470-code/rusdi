#pragma once
#include <bit>
#include <cstdint>
// Reads a macro file into notes.
//  .gdr2: GDReplayFormat 2 (binary)
//  .json: GDR JSON (.gdr.json) with "framerate" and "inputs"
//  .txt : one note per line: start end lane (seconds, lane 0 or 1)

#include <gdr/gdr.hpp>

struct HighwayReplay : gdr::Replay<HighwayReplay, gdr::Input<>> {
    HighwayReplay() : Replay("ClickHighway", 1) {}
};

inline std::string macroFolder() {
    return std::string(Mod::get()->getConfigDir(true).string());
}

// File names of all macros in the folder, sorted
inline std::vector<std::string> listMacros() {
    std::vector<std::string> names;
    std::error_code error;

    std::filesystem::directory_iterator it(macroFolder(), error), end;
    for (; !error && it != end; it.increment(error)) {
        auto name = it->path().filename().string();
        if (name.ends_with(".gdr2") || name.ends_with(".gdr") || name.ends_with(".json") || name.ends_with(".txt"))
            names.push_back(name);
    }

    std::sort(names.begin(), names.end());
    return names;
}

inline std::vector<Note> loadGdr2(std::string const& raw) {
    std::vector<Note> notes;
    std::vector<uint8_t> data(raw.begin(), raw.end());

    auto result = HighwayReplay::importData(data);
    if (result.isErr())
        return notes;

    auto replay = std::move(result).unwrap();
    if (replay.framerate <= 0.0)
        return notes;

    double pressed[2] = { -1.0, -1.0 };

    for (auto const& input : replay.inputs) {
        if (input.button != 1)
            continue; // jump only

        int lane = input.player2 ? 1 : 0;
        double time = input.frame / replay.framerate;

        if (input.down) {
            pressed[lane] = time;
        }
        else if (pressed[lane] >= 0.0) {
            notes.push_back({ pressed[lane], time, lane });
            pressed[lane] = -1.0;
        }
    }

    return notes;
}

// Turns presses and releases into notes
struct NoteBuilder {
    std::vector<Note> notes;
    double pressed[2] = { -1.0, -1.0 };

    void input(double time, bool down, int lane) {
        if (down) {
            pressed[lane] = time;
        }
        else if (pressed[lane] >= 0.0) {
            notes.push_back({ pressed[lane], time, lane });
            pressed[lane] = -1.0;
        }
    }
};

// Minimal MessagePack reader, for binary .gdr files
struct Pack {
    double number = 0.0;
    std::string text;
    std::vector<Pack> items; // array entries, or key, value, key, value
    bool map = false;

    Pack const* get(char const* key) const {
        for (size_t i = 0; map && i + 1 < items.size(); i += 2) {
            if (items[i].text == key)
                return &items[i + 1];
        }
        return nullptr;
    }

    double value(char const* key, double fallback) const {
        auto found = get(key);
        return found ? found->number : fallback;
    }
};

struct PackReader {
    std::string const& data;
    size_t at = 0;
    bool ok = true;

    unsigned long long take(size_t bytes) {
        if (bytes > data.size() - at) {
            ok = false;
            at = data.size();
            return 0;
        }
        unsigned long long value = 0;
        for (size_t i = 0; i < bytes; i++)
            value = (value << 8) | static_cast<unsigned char>(data[at++]);
        return value;
    }

    Pack string(size_t length) {
        Pack out;
        if (length > data.size() - at) {
            ok = false;
            return out;
        }
        out.text = data.substr(at, length);
        at += length;
        return out;
    }

    Pack list(size_t count, bool map, int depth) {
        Pack out;
        out.map = map;
        for (size_t i = 0; ok && i < count * (map ? 2 : 1); i++)
            out.items.push_back(read(depth + 1));
        return out;
    }

    Pack read(int depth = 0) {
        Pack out;
        if (depth > 16 || at >= data.size()) {
            ok = false;
            return out;
        }
        unsigned type = static_cast<unsigned>(take(1));

        if (type <= 0x7f) out.number = type;
        else if (type >= 0xe0) out.number = static_cast<int>(type) - 256;
        else if (type <= 0x8f) return list(type & 0x0f, true, depth);
        else if (type <= 0x9f) return list(type & 0x0f, false, depth);
        else if (type <= 0xbf) return string(type & 0x1f);
        else switch (type) {
            case 0xc0: case 0xc2: break;
            case 0xc3: out.number = 1; break;
            case 0xc4: case 0xd9: return string(take(1));
            case 0xc5: case 0xda: return string(take(2));
            case 0xc6: case 0xdb: return string(take(4));
            case 0xc7: return string(take(1) + 1);
            case 0xc8: return string(take(2) + 1);
            case 0xc9: return string(take(4) + 1);
            case 0xca: out.number = std::bit_cast<float>(static_cast<uint32_t>(take(4))); break;
            case 0xcb: out.number = std::bit_cast<double>(static_cast<uint64_t>(take(8))); break;
            case 0xcc: out.number = static_cast<double>(take(1)); break;
            case 0xcd: out.number = static_cast<double>(take(2)); break;
            case 0xce: out.number = static_cast<double>(take(4)); break;
            case 0xcf: out.number = static_cast<double>(take(8)); break;
            case 0xd0: out.number = static_cast<int8_t>(take(1)); break;
            case 0xd1: out.number = static_cast<int16_t>(take(2)); break;
            case 0xd2: out.number = static_cast<int32_t>(take(4)); break;
            case 0xd3: out.number = static_cast<double>(static_cast<int64_t>(take(8))); break;
            case 0xd4: return string(2);
            case 0xd5: return string(3);
            case 0xd6: return string(5);
            case 0xd7: return string(9);
            case 0xd8: return string(17);
            case 0xdc: return list(take(2), false, depth);
            case 0xdd: return list(take(4), false, depth);
            case 0xde: return list(take(2), true, depth);
            case 0xdf: return list(take(4), true, depth);
            default: ok = false;
        }
        return out;
    }
};

inline std::vector<Note> loadPackedGdr(std::string const& raw) {
    PackReader reader{ raw };
    auto root = reader.read();
    auto inputs = root.get("inputs");
    double fps = root.value("framerate", 240.0);
    if (!reader.ok || !inputs || fps <= 0.0)
        return {};

    NoteBuilder builder;
    for (auto const& in : inputs->items) {
        if (in.value("btn", 1) != 1)
            continue; // jump only
        builder.input(
            in.value("frame", 0) / fps, in.value("down", 0) != 0,
            in.value("2p", 0) != 0 ? 1 : 0
        );
    }
    return builder.notes;
}

// Two kinds of text file:
//  "start end lane" on every line (seconds)
//  the frame rate first, then "frame down button player1" lines
inline std::vector<Note> loadText(std::string const& raw) {
    std::stringstream lines(raw);
    std::string line;
    NoteBuilder builder;
    double fps = 0.0;
    bool first = true;

    while (std::getline(lines, line)) {
        std::stringstream words(line);
        std::vector<double> v;
        double number;
        while (words >> number)
            v.push_back(number);

        if (first && v.size() == 1)
            fps = v[0];
        else if (fps > 0.0 && v.size() == 4 && v[2] == 1)
            builder.input(v[0] / fps, v[1] != 0, v[3] != 0 ? 0 : 1);
        else if (fps <= 0.0 && v.size() == 3 && v[1] >= v[0] && (v[2] == 0 || v[2] == 1))
            builder.notes.push_back({ v[0], v[1], static_cast<int>(v[2]) });
        first = false;
    }
    return builder.notes;
}

// GDR JSON (.gdr.json, or .gdr saved as JSON) and Mega Hack (.mhr.json)
inline std::vector<Note> loadJson(std::string const& raw) {
    auto parsed = matjson::parse(raw);
    if (!parsed)
        return {};

    auto json = parsed.unwrap();
    bool mega = json.contains("events");
    double fps = mega
        ? json["meta"]["fps"].asDouble().unwrapOr(240.0)
        : json["framerate"].asDouble().unwrapOr(240.0);
    if (fps <= 0.0)
        return {};

    NoteBuilder builder;
    for (auto const& input : json[mega ? "events" : "inputs"]) {
        if (mega && !input.contains("down"))
            continue;
        if (!mega && input["btn"].asInt().unwrapOr(1) != 1)
            continue; // jump only

        builder.input(
            input["frame"].asDouble().unwrapOr(0.0) / fps,
            input["down"].asBool().unwrapOr(false),
            input[mega ? "p2" : "2p"].asBool().unwrapOr(false) ? 1 : 0
        );
    }
    return builder.notes;
}

// The format is worked out from the contents, not the file name
inline std::vector<Note> loadMacro(std::string const& name) {
    std::ifstream file(name, std::ios::binary);
    if (!file)
        return {};

    std::stringstream buffer;
    buffer << file.rdbuf();
    auto raw = buffer.str();
    if (raw.empty())
        return {};

    auto first = static_cast<unsigned char>(raw[0]);
    auto start = raw.find_first_not_of(" \t\r\n\xEF\xBB\xBF");

    std::vector<Note> notes;
    if (raw.starts_with("GDR"))
        notes = loadGdr2(raw);
    else if ((first >= 0x80 && first <= 0x8f) || first == 0xde || first == 0xdf)
        notes = loadPackedGdr(raw);
    else if (start != std::string::npos && raw[start] == '{')
        notes = loadJson(raw);
    else
        notes = loadText(raw);

    std::sort(notes.begin(), notes.end(), [](Note const& a, Note const& b) {
        return a.start < b.start;
    });
    return notes;
}
