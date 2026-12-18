#pragma once

// InFightWeather - tuning data.
//
// The battle field is described by 5 surface layers, each from 0 (absent) to 1 (full):
//   wet  - soaked ground / puddles      ice  - frozen puddles
//   snow - snow cover                   sand - sand cover
//   dry  - sun-baked, cracked ground
//
// The weather changes these layers when it starts and at the end of every turn. When the weather
// ends, the "clear" rules run each turn so the field returns to normal progressively
// (puddles dry, ice and snow melt into water, sand blows away).
//
// The rendered layers chase those targets smoothly (INFIGHT_WEATHER_FADE_SECONDS for a full 0 -> 1).

enum class InFightWeatherKind : int {
    CLEAR = 0,
    SUN,
    EXTREME_SUN,
    RAIN,
    HEAVY_RAIN,
    SNOW,       // Hail and Snow
    SAND,
    WIND,       // Strong Winds
    COUNT,
};

// What one turn of a weather does to the field. Every value is "per turn".
struct InFightWeatherTurnRule {
    float wetGain;       // + wet
    float wetLoss;       // - wet (evaporation, absorption)
    float freezeRate;    // part of wet turned into ice (puddles freezing)
    float iceMelt;       // - ice, turned into wet (x INFIGHT_WEATHER_MELT_TO_WET)
    float snowGain;      // + snow
    float snowMelt;      // - snow, turned into wet (x INFIGHT_WEATHER_MELT_TO_WET)
    float sandGain;      // + sand
    float sandLoss;      // - sand (washed or blown away)
    float dryGain;       // + dry
    float dryLoss;       // - dry
};

static constexpr InFightWeatherTurnRule INFIGHT_WEATHER_RULES[(int)InFightWeatherKind::COUNT] = {
    //  wetGain wetLoss freeze iceMelt snowGain snowMelt sandGain sandLoss dryGain dryLoss
    // CLEAR - everything slowly goes back to normal
    {  0.00f,  0.25f,  0.00f,  0.20f,  0.00f,  0.15f,  0.00f,  0.20f,  0.00f,  0.30f },
    // SUN - puddles dry up, ice and snow melt, ground bakes
    {  0.00f,  0.45f,  0.00f,  0.60f,  0.00f,  0.40f,  0.00f,  0.00f,  0.40f,  0.00f },
    // EXTREME_SUN
    {  0.00f,  0.75f,  0.00f,  1.00f,  0.00f,  0.70f,  0.00f,  0.00f,  0.65f,  0.00f },
    // RAIN - soaks, melts, washes sand away
    {  0.50f,  0.00f,  0.00f,  0.50f,  0.00f,  0.40f,  0.00f,  0.35f,  0.00f,  0.60f },
    // HEAVY_RAIN
    {  0.75f,  0.00f,  0.00f,  0.75f,  0.00f,  0.60f,  0.00f,  0.55f,  0.00f,  0.90f },
    // SNOW (Hail / Snow) - puddles freeze, snow piles up
    {  0.00f,  0.00f,  0.50f,  0.00f,  0.35f,  0.00f,  0.00f,  0.10f,  0.00f,  0.50f },
    // SAND - sand piles up and soaks up water
    {  0.00f,  0.30f,  0.00f,  0.10f,  0.00f,  0.15f,  0.40f,  0.00f,  0.10f,  0.00f },
    // WIND - dries a little, blows sand and snow away
    {  0.00f,  0.15f,  0.00f,  0.00f,  0.00f,  0.10f,  0.00f,  0.20f,  0.00f,  0.00f },
};

// When a weather starts, its rule is applied once right away, scaled by this factor,
// so Rain Dance already wets the ground before the end of the turn.
constexpr float INFIGHT_WEATHER_START_KICK = 1.2f;

// Weather already active when the battle starts (overworld weather, Drizzle lead...)
// is considered to have been going on for this many turns.
constexpr int INFIGHT_WEATHER_PRESET_TURNS = 3;

// Melting ice/snow gives back this much water (1 = all of it).
constexpr float INFIGHT_WEATHER_MELT_TO_WET = 0.8f;

// --- Rendering --------------------------------------------------------------------------------

// Seconds for a rendered layer to go from 0 to 1 (or back).
constexpr float INFIGHT_WEATHER_FADE_SECONDS = 1.5f;

// Seconds to wait after the battle logic changes weather before reacting,
// so the ground follows the weather animation instead of preceding it.
constexpr float INFIGHT_WEATHER_START_DELAY_SECONDS = 0.6f;

struct InFightWeatherLayerLook {
    float multiply[3];   // RGB multiplier on the color at full layer (darkening/warming)
    float overlay[3];    // RGB color the surface is pushed toward
    float overlayAmount; // How far toward the overlay at full layer
    float gloss;         // "_Glossiness" the surface is pushed toward
    float glossAmount;   // How far toward that gloss at full layer
};

// Layers are composited in this order: dry, wet, sand, ice, snow (snow ends up on top).
static constexpr InFightWeatherLayerLook INFIGHT_WEATHER_LAYER_DRY  = { {1.10f, 1.03f, 0.86f}, {0.95f, 0.78f, 0.55f}, 0.08f, 0.02f, 0.70f };
static constexpr InFightWeatherLayerLook INFIGHT_WEATHER_LAYER_WET  = { {0.58f, 0.62f, 0.70f}, {0.00f, 0.00f, 0.00f}, 0.00f, 0.90f, 0.65f };
static constexpr InFightWeatherLayerLook INFIGHT_WEATHER_LAYER_SAND = { {1.00f, 1.00f, 1.00f}, {0.85f, 0.71f, 0.49f}, 0.60f, 0.05f, 0.80f };
static constexpr InFightWeatherLayerLook INFIGHT_WEATHER_LAYER_ICE  = { {0.95f, 1.00f, 1.05f}, {0.78f, 0.88f, 0.97f}, 0.45f, 0.97f, 0.85f };
static constexpr InFightWeatherLayerLook INFIGHT_WEATHER_LAYER_SNOW = { {1.00f, 1.00f, 1.00f}, {0.93f, 0.96f, 1.00f}, 0.75f, 0.20f, 0.80f };

// If the per-frame update hasn't run for this long, we assume a new battle started
// and drop every cached object pointer.
constexpr float INFIGHT_WEATHER_NEW_BATTLE_GAP_SECONDS = 0.5f;

// Shader property names (BDSP shaders follow Unity Standard naming).
static constexpr const char* INFIGHT_WEATHER_COLOR_PROPERTY = "_Color";
static constexpr const char* INFIGHT_WEATHER_GLOSS_PROPERTY = "_Glossiness";

// GameObjects whose name contains one of these substrings (case-sensitive) are left untouched.
// Tune after checking the scene dump in the logs (Debug build).
static constexpr const char* INFIGHT_WEATHER_EXCLUDED_NAMES[] = {
    "sky",
    "Sky",
    "SKY",
    "shadow",
    "Shadow",
    "eff_",
    "Effect",
    "ball",
    "Ball",
};

constexpr int INFIGHT_WEATHER_EXCLUDED_NAME_COUNT = sizeof(INFIGHT_WEATHER_EXCLUDED_NAMES) / sizeof(INFIGHT_WEATHER_EXCLUDED_NAMES[0]);

// Safety cap on the number of materials we track per battle.
constexpr int INFIGHT_WEATHER_MAX_MATERIALS = 512;
