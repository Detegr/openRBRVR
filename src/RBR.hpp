#pragma once

#include "VR.hpp"

#include <cstdint>
#include <d3d9.h>
#include <string>

namespace rbr {
    enum GameMode : uint32_t {
        NotSet = 0,
        Driving = 1,
        Pause = 2,
        MainMenu = 3,
        Blackout = 4,
        Loading = 5,
        Exiting = 6,
        Quit = 7,
        Replay = 8,
        End = 9,
        PreStage = 10,
        Starting = 12,
    };

    uintptr_t get_address(uintptr_t target);
    uintptr_t get_hedgehog_address(uintptr_t target);
    uintptr_t get_render_function_addr();
    std::array<uintptr_t, 4> get_render_particles_function_addrs();
    GameMode get_game_mode();
    uint32_t get_current_stage_id();

    // Position of the car on the stage, read from the game's car info struct (offsets from the RBR plugin SDK)
    struct CarProgress {
        float speed_kmh = 0.0f;
        float dist_from_start_m = 0.0f; // position along the stage, starts at the start line offset
        float dist_to_finish_m = 0.0f;  // to the end of the stage data (stop control), not the finish line
        float race_time_s = 0.0f;       // stage clock including penalties (e.g. call for help)
    };
    bool get_car_progress(CarProgress& out);

    // Conditions of the prepared stage from the RallySimFans plugin (RSF plugin interface 5 or newer).
    // -1 or empty when RSF is not loaded or no stage is prepared.
    struct Conditions {
        int time_of_day = -1;      // 0 morning, 1 noon, 2 evening, 3 night
        int sky_type = -1;         // 0 crisp, 1 hazy, 2 no rain, 3 light rain, 4 heavy rain, 5 no snow,
                                   // 6 light snow, 7 heavy snow, 8 light fog, 9 heavy fog
        int sky_cloud_type = -1;   // 0 clear, 1 part cloud, 2 light cloud, 3 heavy cloud
        std::string track_setting; // RSF track setting name, e.g. "130O_E_heavyrain_heavycloud_night"
    };
    bool get_conditions(Conditions& out);

    bool is_rendering_3d();
    bool is_using_cockpit_camera();
    bool is_car_texture(IDirect3DBaseTexture9* tex);
    bool is_rendering_wet_windscreen();
    bool is_rendering_cube_map();
    bool is_rendering_car();
    bool is_rendering_car_shadow();

    void change_camera(void* p, uint32_t cameraType);
    const M4& get_horizon_lock_matrix();
    double calculate_lowpass_alpha();

    // Hookable functions
    void __fastcall render(void* p);
    uint32_t __stdcall load_texture(void* p, const char* texName, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f, uint32_t g, uint32_t h, uint32_t i, uint32_t j, uint32_t k, IDirect3DTexture9** ppTexture);
    void __stdcall render_car(void* car, uint32_t mode);
    void __fastcall render_particles(void* This);
    void __fastcall render_particles_2(void* This);
    void __fastcall render_particles_3(void* This);
    void __fastcall render_particles_4(void* This);
    void __fastcall render_windscreen_effects(void* a);
    void __attribute__((regparm(1))) render_cube_map(void* world);
    void __attribute__((regparm(1))) render_car_shadow(void* world);
    void __fastcall hedgehog_render(void* world, void* edx);
    void* set_camera_target(void* a, float* cam_pos, float* cam_target);
}

namespace rbrhud {
    bool is_loaded();
}
