#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <type_traits>
#include <utility>
#include <vector>

#include "app.hpp"
#include "audio.hpp"
#include "devices.hpp"
#include "engine.hpp"
#include "platform/virtual_mic.hpp"
#include "sdl.hpp"
#ifdef _WIN32
#include <windows.h>
#endif

namespace {

constexpr ImVec4 kGood{0.45f, 0.85f, 0.5f, 1}, kBad{1.0f, 0.65f, 0.35f, 1};
constexpr int kScreenshotFrame = 240;  // by now the model choice is settled

// ---------------------------------------------------------------- libraries

struct Sdl {
    Sdl() {
        if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_CAMERA)) throw_sdl_error();
        // This may fail, because the camera part must work on a computer without sound.
        SDL_InitSubSystem(SDL_INIT_AUDIO);
    }
    Sdl(const Sdl&) = delete;
    Sdl& operator=(const Sdl&) = delete;
    ~Sdl() { SDL_Quit(); }
};

struct Window {
    Owned<SDL_Window, SDL_DestroyWindow> window;
    Owned<SDL_Renderer, SDL_DestroyRenderer> renderer;

    Window() {
        constexpr auto kFlags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
        window.reset(SDL_CreateWindow("Yaobcast", 1120, 640, kFlags));
        if (!window) throw_sdl_error();
        renderer.reset(SDL_CreateRenderer(window.get(), nullptr));
        if (!renderer) throw_sdl_error();
        SDL_SetRenderVSync(renderer.get(), 1);
    }
};

struct ImGuiSession {
    explicit ImGuiSession(const Window& w) {
        ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        ImGui::StyleColorsDark();
        auto& style = ImGui::GetStyle();
        style.FrameRounding = 5;
        style.FramePadding = {8, 6};
        style.ItemSpacing = {8, 9};
        style.WindowPadding = {16, 16};
        SDL_Window* const window = w.window.get();
        const float scale =
            std::max(1.0f, SDL_GetWindowDisplayScale(window) / SDL_GetWindowPixelDensity(window));
        style.ScaleAllSizes(scale);
        style.FontScaleDpi = scale;
        ImGui_ImplSDL3_InitForSDLRenderer(window, w.renderer.get());
        ImGui_ImplSDLRenderer3_Init(w.renderer.get());
    }
    ImGuiSession(const ImGuiSession&) = delete;
    ImGuiSession& operator=(const ImGuiSession&) = delete;
    ~ImGuiSession() {
        ImGui_ImplSDLRenderer3_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
    }
};

// A texture that takes the planes of a Frame as they are.
Owned<SDL_Texture, SDL_DestroyTexture> make_texture(SDL_Renderer* renderer, int w, int h) {
    struct Properties {
        const SDL_PropertiesID id = SDL_CreateProperties();
        ~Properties() { SDL_DestroyProperties(id); }
        void set(const char* name, Sint64 value) { SDL_SetNumberProperty(id, name, value); }
    } properties;
    properties.set(SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_IYUV);
    properties.set(SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER, SDL_COLORSPACE_BT601_LIMITED);
    properties.set(SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STREAMING);
    properties.set(SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, w);
    properties.set(SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, h);
    return Owned<SDL_Texture, SDL_DestroyTexture>{
        SDL_CreateTextureWithProperties(renderer, properties.id)};
}

// Windows slows down programs that other windows cover. During a call, that is always the case
// here.
void keep_full_speed() {
#ifdef _WIN32
    PROCESS_POWER_THROTTLING_STATE power{PROCESS_POWER_THROTTLING_CURRENT_VERSION,
                                         PROCESS_POWER_THROTTLING_VALID_FLAGS, 0};
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &power, sizeof power);
#endif
}

// ---------------------------------------------------------------- events

struct EventTypes {
    Uint32 frame, picture;  // a new preview frame, a picture from the file dialog
};
const EventTypes& event_types() {
    static const Uint32 first = SDL_RegisterEvents(2);
    static const EventTypes types{first, first + 1};
    return types;
}

// The file dialog answers on another thread, maybe after the window is gone. So the path waits
// here, and an event tells the window about it.
struct PickedPicture {
    std::mutex mutex;
    std::string path;

    static PickedPicture& instance() {
        static PickedPicture picked;
        return picked;
    }
    std::string take() {
        std::scoped_lock lock(mutex);
        return std::exchange(path, {});
    }
    static void SDLCALL on_answer(void*, const char* const* files, int) {
        if (!files || !files[0]) return;  // an error, or the user changed their mind
        {
            std::scoped_lock lock(instance().mutex);
            instance().path = files[0];
        }
        SDL_Event event{};
        event.type = event_types().picture;
        SDL_PushEvent(&event);
    }
};

// ---------------------------------------------------------------- widgets

// A drop-down list. Returns the index that the user picks, or -1.
template <class Items, class Label>
int pick(const char* id, const char* shown, const Items& items, int current, Label label) {
    int picked = -1;
    if (!ImGui::BeginCombo(id, shown)) return picked;
    for (int i = 0; i < int(items.size()); i++) {
        ImGui::PushID(i);
        if (ImGui::Selectable(label(items[i]), i == current)) picked = i;
        ImGui::PopID();
    }
    ImGui::EndCombo();
    return picked;
}

void message(const ImVec4& color, const std::string& text) {
    if (!text.empty()) ImGui::TextColored(color, "%s", text.c_str());
}

// ---------------------------------------------------------------- application

class App {
public:
    explicit App(const std::string& still) : still_(!still.empty()) {
        engine_.set(saved_.video);
        mic_engine_.set_strength(saved_.mic_strength);
        if (still_) engine_.start(load_image(still));
        refresh_cameras();
        refresh_mics();
    }

    void run(const std::string& screenshot);

private:
    // Devices
    void start_camera();
    void refresh_cameras();
    void refresh_mics();

    // One turn of the main loop
    void handle_events();
    void handle(const SDL_Event& event);
    void update_texture();
    void draw();
    void render(const SDL_FRect& preview);
    void save_screenshot(const std::string& path);

    // Parts of the window
    void draw_settings();
    void draw_camera();
    void draw_background();
    void draw_framing();
    void draw_microphone();
    void draw_performance();
    void draw_status();
    SDL_FRect draw_preview();

    // Each member needs some of those before it. The threads of the two engines stop first.
    Sdl sdl_;
    Window window_;
    ImGuiSession imgui_{window_};
    Runtime runtime_{SDL_GetBasePath()};

    SavedSettings saved_ = load_settings();
    Settings& video_ = saved_.video;
    bool changed_ = false;  // the settings, since the last save
    bool open_ = true;

    const bool still_;  // a picture file takes the place of the camera
    std::vector<Camera> cameras_;
    int camera_ = -1, mode_ = 0;
    std::vector<Microphone> mics_;
    SDL_AudioDeviceID mic_ = 0;  // the running one, 0 for none

    Frame preview_;
    Owned<SDL_Texture, SDL_DestroyTexture> texture_;
    int texture_w_ = 0, texture_h_ = 0;
    int shown_ = 0;  // preview frames so far
    Status status_;

    Engine engine_{runtime_, event_types().frame};
    MicEngine mic_engine_{runtime_};
};

void App::start_camera() {
    const Camera& camera = cameras_[camera_];
    saved_.camera = camera.name;
    SDL_CameraSpec spec{SDL_PIXELFORMAT_UNKNOWN,
                        SDL_COLORSPACE_UNKNOWN,
                        1280,
                        720,
                        30,
                        1};  // a camera without list
    if (!camera.modes.empty()) {
        saved_.mode = camera.modes[mode_].label;
        spec = camera.modes[mode_].spec;
    }
    engine_.start(camera.id, spec, camera.name);
}

void App::refresh_cameras() {
    // Keep the running camera if it is still there.
    const SDL_CameraID old = camera_ >= 0 ? cameras_[camera_].id : 0;
    cameras_ = list_cameras();
    camera_ = -1;
    for (size_t i = 0; i < cameras_.size(); i++)
        if (cameras_[i].id == old) camera_ = int(i);
    if (camera_ >= 0 || still_) return;

    engine_.stop();
    if (cameras_.empty()) return;

    // Otherwise take the camera and mode of the last time, if possible.
    camera_ = 0;
    for (size_t i = 0; i < cameras_.size(); i++)
        if (cameras_[i].name == saved_.camera) camera_ = int(i);
    const auto& modes = cameras_[camera_].modes;
    mode_ = default_mode(modes);
    for (size_t i = 0; i < modes.size(); i++)
        if (saved_.mode.starts_with(modes[i].label)) mode_ = int(i);
    start_camera();
}

void App::refresh_mics() {
    mics_ = list_microphones();
    const Microphone* wanted = mics_.empty() ? nullptr : &mics_[0];
    for (const Microphone& m : mics_)
        if (m.name == saved_.mic) wanted = &m;
    const SDL_AudioDeviceID id = wanted && saved_.mic_on ? wanted->id : 0;
    if (id == mic_) return;
    mic_ = id;
    if (mic_)
        mic_engine_.start(mic_);
    else
        mic_engine_.stop();
}

// ---------------------------------------------------------------- main loop

void App::run(const std::string& screenshot) {
    while (open_) {
        handle_events();
        // Nobody sees the window, so the preview costs nothing. The virtual camera runs on.
        const auto hidden = SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED;
        if (SDL_GetWindowFlags(window_.window.get()) & hidden) continue;

        update_texture();
        status_ = engine_.status();
        draw();
        if (!screenshot.empty() && shown_ >= kScreenshotFrame) return save_screenshot(screenshot);
        SDL_RenderPresent(window_.renderer.get());
    }
    if (screenshot.empty()) save_settings(saved_);
}

void App::handle_events() {
    // Sleep until something happens. The timeout keeps the status text and the sound level current.
    SDL_Event event;
    for (bool more = SDL_WaitEventTimeout(&event, mic_ ? 50 : 500); more;
         more = SDL_PollEvent(&event)) {
        ImGui_ImplSDL3_ProcessEvent(&event);
        handle(event);
    }
}

void App::handle(const SDL_Event& event) {
    auto use_picture = [&](std::string path) {
        if (path.empty()) return;
        video_.picture = std::move(path);
        video_.background = Background::Picture;
        changed_ = true;
    };
    switch (event.type) {
        case SDL_EVENT_QUIT:
            open_ = false;
            break;
        case SDL_EVENT_CAMERA_DEVICE_ADDED:
        case SDL_EVENT_CAMERA_DEVICE_REMOVED:
            refresh_cameras();
            break;
        case SDL_EVENT_AUDIO_DEVICE_ADDED:
        case SDL_EVENT_AUDIO_DEVICE_REMOVED:
            refresh_mics();
            break;
        case SDL_EVENT_DROP_FILE:
            use_picture(event.drop.data ? event.drop.data : "");
            break;
        default:
            if (event.type == event_types().picture) use_picture(PickedPicture::instance().take());
    }
}

// Copies a new preview frame to the GPU.
void App::update_texture() {
    if (!engine_.take_preview(preview_)) return;
    shown_++;
    const int w = preview_.w, h = preview_.h;
    if (!texture_ || texture_w_ != w || texture_h_ != h) {
        texture_ = make_texture(window_.renderer.get(), w, h);
        texture_w_ = w;
        texture_h_ = h;
    }
    if (texture_)
        SDL_UpdateYUVTexture(texture_.get(), nullptr, preview_.y(), w, preview_.u(), w / 2,
                             preview_.v(), w / 2);
}

void App::draw() {
    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    draw_settings();
    const SDL_FRect preview = draw_preview();

    if (changed_) engine_.set(video_);
    // Save when the user lets go, not on every slider step.
    if (changed_ && !ImGui::IsAnyItemActive()) {
        save_settings(saved_);
        changed_ = false;
    }
    ImGui::Render();
    render(preview);
}

void App::render(const SDL_FRect& preview) {
    SDL_Renderer* const renderer = window_.renderer.get();
    SDL_SetRenderDrawColor(renderer, 20, 20, 22, 255);
    SDL_RenderClear(renderer);
    // Drawn by SDL and not by ImGui: the software renderer cuts YUV triangles.
    if (preview.w > 0) SDL_RenderTexture(renderer, texture_.get(), nullptr, &preview);
    const ImVec2 density = ImGui::GetIO().DisplayFramebufferScale;
    SDL_SetRenderScale(renderer, density.x, density.y);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
    SDL_SetRenderScale(renderer, 1, 1);
}

void App::save_screenshot(const std::string& path) {
    const SdlSurface shot{SDL_RenderReadPixels(window_.renderer.get(), nullptr)};
    if (!shot || !SDL_SavePNG(shot.get(), path.c_str())) throw_sdl_error();
}

// ---------------------------------------------------------------- settings panel

constexpr auto kFixedWindow =
    ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;

float panel_width() {
    return std::min(ImGui::GetFontSize() * 26, ImGui::GetIO().DisplaySize.x * 0.5f);
}

void App::draw_settings() {
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize({panel_width(), ImGui::GetIO().DisplaySize.y});
    ImGui::Begin("Settings", nullptr, kFixedWindow & ~ImGuiWindowFlags_NoScrollbar);
    ImGui::PushItemWidth(-1);
    ImGui::PushTextWrapPos(0);
    draw_camera();
    draw_background();
    draw_framing();
    draw_microphone();
    draw_performance();
    draw_status();
    ImGui::PopTextWrapPos();
    ImGui::PopItemWidth();
    ImGui::End();
}

void App::draw_camera() {
    ImGui::SeparatorText("Camera");
    const char* name = still_ ? "Test picture" : "No camera found";
    if (camera_ >= 0) name = cameras_[camera_].name.c_str();
    const int camera =
        pick("##camera", name, cameras_, camera_, [](const Camera& c) { return c.name.c_str(); });
    if (camera >= 0) {
        camera_ = camera;
        mode_ = default_mode(cameras_[camera].modes);
        start_camera();
        changed_ = true;
    }

    if (camera_ >= 0 && !cameras_[camera_].modes.empty()) {
        const auto& modes = cameras_[camera_].modes;
        const int mode = pick("##mode", modes[mode_].label.c_str(), modes, mode_,
                              [](const CameraMode& m) { return m.label.c_str(); });
        if (mode >= 0) {
            mode_ = mode;
            start_camera();
            changed_ = true;
        }
    }

#ifndef __APPLE__  // macOS offers no such control
    changed_ |= ImGui::Checkbox("Full speed in dim light", &video_.full_rate);
    ImGui::SetItemTooltip(
        "Many cameras halve their frame rate in dim light.\n"
        "This keeps the rate, with a darker picture.");
#endif
}

void App::draw_background() {
    ImGui::SeparatorText("Background");
    auto choice = [&](const char* label, Background value) {
        if (!ImGui::RadioButton(label, video_.background == value)) return;
        video_.background = value;
        changed_ = true;
    };
    choice("Keep", Background::Keep);
    ImGui::SameLine();
    choice("Blur", Background::Blur);
    ImGui::SameLine();
    choice("Remove", Background::Color);
    ImGui::SameLine();
    choice("Picture", Background::Picture);

    switch (video_.background) {
        case Background::Keep:
            break;
        case Background::Blur:
            changed_ |= ImGui::SliderFloat("##blur", &video_.blur, 0.05f, 1.0f, "Strength %.2f");
            break;
        case Background::Color:
            changed_ |= ImGui::ColorEdit3("##color", video_.color, ImGuiColorEditFlags_DisplayHex);
            break;
        case Background::Picture:
            if (ImGui::Button("Choose picture...", {-1, 0})) {
                static constexpr SDL_DialogFileFilter kFilter{"Pictures", "jpg;jpeg;png;bmp"};
                SDL_ShowOpenFileDialog(PickedPicture::on_answer, nullptr, window_.window.get(),
                                       &kFilter, 1, nullptr, false);
            }
            const std::string& path = video_.picture;
            const char* file_name = path.c_str() + path.find_last_of("/\\") + 1;
            ImGui::TextDisabled("%s",
                                path.empty() ? "You can also drop a picture here." : file_name);
            break;
    }
}

void App::draw_framing() {
    ImGui::SeparatorText("Framing");
    changed_ |= ImGui::Checkbox("Follow my face", &video_.track);
    if (video_.track)
        changed_ |= ImGui::SliderFloat("##zoom", &video_.zoom, 1.0f, 2.5f, "Zoom %.1fx");
}

void App::draw_microphone() {
    ImGui::SeparatorText("Microphone");
    if (ImGui::Checkbox("Remove noise", &saved_.mic_on)) {
        refresh_mics();
        changed_ = true;
    }
    if (!saved_.mic_on) return;

    const auto running =
        std::find_if(mics_.begin(), mics_.end(), [&](const Microphone& m) { return m.id == mic_; });
    const bool found = running != mics_.end();
    const int mic = pick("##mic", found ? running->name.c_str() : "No microphone found", mics_,
                         found ? int(running - mics_.begin()) : -1,
                         [](const Microphone& m) { return m.name.c_str(); });
    if (mic >= 0) {
        saved_.mic = mics_[mic].name;
        refresh_mics();
        changed_ = true;
    }

    float percent = saved_.mic_strength * 100;
    if (ImGui::SliderFloat("##strength", &percent, 0, 100, "Strength %.0f%%")) {
        saved_.mic_strength = std::clamp(percent / 100, 0.0f, 1.0f);
        mic_engine_.set_strength(saved_.mic_strength);
        changed_ = true;
    }

    if (!mic_) return;
    const MicStatus status = mic_engine_.status();
    if (status.running) {
        // Square root, so that normal speech fills a good part of the bar.
        const ImVec2 bar{-1, ImGui::GetFontSize()};
        ImGui::ProgressBar(std::sqrt(status.in), bar, "In");
        ImGui::ProgressBar(std::sqrt(status.out), bar, "Out");
        ImGui::TextDisabled("Choose \"%s\" as the microphone in your call program.",
                            VirtualMic::public_name());
    }
    message(kBad, status.error);
}

void App::draw_performance() {
    ImGui::SeparatorText("Performance");
    static constexpr const char* kQualities[] = {"Quality: automatic", "Quality: best",
                                                 "Quality: high", "Quality: medium",
                                                 "Quality: low power"};
    static constexpr const char* kDevices[] = {"Run on: automatic", "Run on: GPU", "Run on: CPU"};
    auto choice = [&](const char* id, auto& value, const auto& names) {
        int index = int(value);
        if (!ImGui::Combo(id, &index, names, IM_ARRAYSIZE(names))) return;
        value = std::remove_reference_t<decltype(value)>(index);
        changed_ = true;
    };
    choice("##quality", video_.quality, kQualities);
    choice("##device", video_.device, kDevices);
    if (video_.device != Device::Gpu) {
        changed_ |= ImGui::Checkbox("Save CPU: fewer mask updates", &video_.half_rate);
        ImGui::SetItemTooltip(
            "On a CPU, updates the mask on every second frame while you move little.");
    }
}

void App::draw_status() {
    ImGui::SeparatorText("Status");
    message(kBad, status_.message);
    if (!status_.w) return;
    ImGui::Text("%d x %d, %.0f fps, %.1f ms per frame", status_.w, status_.h, status_.fps,
                status_.ms);
    ImGui::Text("Camera sends %.0f fps", status_.camera_fps);
    ImGui::Text("Mask model: %s", status_.model.c_str());
    if (!status_.output.empty()) message(kGood, "Sending to " + status_.output);
    message(kBad, status_.output_error);
    message(kBad, status_.warning);
}

// ---------------------------------------------------------------- preview

// Returns where the picture goes, in pixels. The width is 0 when there is none.
SDL_FRect App::draw_preview() {
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    const float left = panel_width();
    ImGui::SetNextWindowPos({left, 0});
    ImGui::SetNextWindowSize({size.x - left, size.y});
    ImGui::Begin("Preview", nullptr, kFixedWindow | ImGuiWindowFlags_NoBackground);
    const ImVec2 at = ImGui::GetCursorScreenPos(), room = ImGui::GetContentRegionAvail();
    const bool show = texture_ && status_.w && room.x > 0 && room.y > 0;
    if (!show)
        ImGui::TextDisabled("%s", cameras_.empty() && !still_ ? "Connect a camera to begin."
                                                              : "Waiting for the camera...");
    ImGui::End();
    if (!show) return {};

    // As large as possible, in the middle, with the proportions of the video.
    const ImVec2 density = ImGui::GetIO().DisplayFramebufferScale;
    const float k = std::min(room.x / texture_w_, room.y / texture_h_);
    const float w = texture_w_ * k, h = texture_h_ * k;
    return {(at.x + (room.x - w) / 2) * density.x, (at.y + (room.y - h) / 2) * density.y,
            w * density.x, h * density.y};
}

}  // namespace

int run_gui(const std::string& still, const std::string& screenshot) {
    keep_full_speed();
    App(still).run(screenshot);
    return 0;
}
