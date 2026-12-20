#include "settings.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <sstream>

#include "sdl.hpp"

namespace {

// Calls `field` for each setting. Reading and writing share this list, so they always agree.
template <class Saved, class Field>
void each_field(Saved& v, Field&& field) {
    auto& s = v.video;
    field("background", s.background, 0, 3);
    field("blur", s.blur, 0, 1);
    field("red", s.color[0], 0, 1);
    field("green", s.color[1], 0, 1);
    field("blue", s.color[2], 0, 1);
    field("picture", s.picture);
    field("track", s.track, 0, 1);
    field("zoom", s.zoom, 1, 2.5f);
    field("full_rate", s.full_rate, 0, 1);
    field("half_rate", s.half_rate, 0, 1);
    field("device", s.device, 0, 2);
    field("quality", s.quality, 0, 4);
    field("camera", v.camera);
    field("mode", v.mode);
    field("mic", v.mic);
    field("mic_on", v.mic_on, 0, 1);
    field("mic_strength", v.mic_strength, 0, 1);
}

struct Writer {
    std::ostringstream out;

    void operator()(const char* name, const std::string& value) {
        out << name << '=' << value << '\n';
    }
    template <class T>
    void operator()(const char* name, T value, float, float) {
        out << name << '=' << float(value) << '\n';
    }
};

struct Reader {
    std::map<std::string, std::string> values;

    void operator()(const char* name, std::string& value) { value = values[name]; }
    template <class T>
    void operator()(const char* name, T& value, float low, float high) {
        const auto it = values.find(name);
        if (it == values.end()) return;
        const float number = std::strtof(it->second.c_str(), nullptr);
        if (std::isfinite(number)) value = static_cast<T>(std::clamp(number, low, high));
    }
};

std::string settings_path() {
    const SdlMemory<char> dir{SDL_GetPrefPath("", "yaobcast")};
    return dir ? std::string(dir.get()) + "settings.txt" : "";
}

}  // namespace

std::string to_text(const SavedSettings& settings) {
    Writer writer;
    each_field(settings, writer);
    return writer.out.str();
}

SavedSettings from_text(const std::string& text) {
    Reader reader;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);)
        if (const auto at = line.find('='); at != std::string::npos)
            reader.values[line.substr(0, at)] = line.substr(at + 1);
    SavedSettings out;
    each_field(out, reader);
    return out;
}

SavedSettings load_settings() {
    size_t size = 0;
    const SdlMemory<void> file{SDL_LoadFile(settings_path().c_str(), &size)};
    return from_text(file ? std::string(static_cast<const char*>(file.get()), size) : "");
}

void save_settings(const SavedSettings& settings) {
    const std::string text = to_text(settings);
    SDL_SaveFile(settings_path().c_str(), text.data(), text.size());
}
