#pragma once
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
        if (name.ends_with(".gdr2") || name.ends_with(".json") || name.ends_with(".txt"))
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

inline std::vector<Note> loadMacro(std::string const& name) {
    std::vector<Note> notes;

    std::ifstream file(name, std::ios::binary);
    if (!file)
        return notes;

    std::stringstream buffer;
    buffer << file.rdbuf();

    if (buffer.str().starts_with("GDR")) { // gdr2, whatever the file is called
        notes = loadGdr2(buffer.str());
    }
    else if (!name.ends_with(".json")) {
        std::string line;
        while (std::getline(buffer, line)) {
            double start, end;
            int lane;
            if (std::sscanf(line.c_str(), "%lf %lf %d", &start, &end, &lane) == 3
                && end >= start && (lane == 0 || lane == 1))
                notes.push_back({ start, end, lane });
        }
    }
    else {
        auto parsed = matjson::parse(buffer.str());
        if (!parsed)
            return notes;

        auto json = parsed.unwrap();
        double fps = json["framerate"].asDouble().unwrapOr(240.0);
        if (fps <= 0.0)
            return notes;

        double pressed[2] = { -1.0, -1.0 };

        for (auto const& input : json["inputs"]) {
            if (input["btn"].asInt().unwrapOr(1) != 1)
                continue; // jump only

            int lane = input["2p"].asBool().unwrapOr(false) ? 1 : 0;
            double time = input["frame"].asDouble().unwrapOr(0.0) / fps;

            if (input["down"].asBool().unwrapOr(false)) {
                pressed[lane] = time;
            }
            else if (pressed[lane] >= 0.0) {
                notes.push_back({ pressed[lane], time, lane });
                pressed[lane] = -1.0;
            }
        }
    }

    std::sort(notes.begin(), notes.end(), [](Note const& a, Note const& b) {
        return a.start < b.start;
    });
    return notes;
}
