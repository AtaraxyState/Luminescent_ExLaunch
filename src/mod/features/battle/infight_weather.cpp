// InFightWeather
// Makes the in-battle weather visibly change the battle field itself, and keeps a memory of it:
// rain soaks the ground, hail freezes the puddles and covers them with snow, sun dries the puddles
// and melts the ice, sandstorm buries everything in sand. Once the weather ends, the field goes back
// to normal a little more every turn.
//
// How it works:
//   - Every frame of the battle view (hooked from BattleViewUISystem.OnUpdate), we read the current
//     battle weather and turn count.
//   - The field is modelled as 5 layers (wet, ice, snow, sand, dry). The active weather changes them
//     once when it starts and at every new turn; without weather, the "clear" rules make them fade
//     out turn after turn. All rules live in data/infight_weather.h.
//   - On the first usable frame of a battle we collect every material of every non-skinned
//     MeshRenderer of the active scene (the arena geometry; Pokémon and trainers are skinned and
//     therefore skipped) and remember their original "_Color" / "_Glossiness".
//   - The rendered layers smoothly chase the modelled ones, and are composited on top of those
//     original values.

#include "exlaunch.hpp"

#include <cstring>

#include "externals/Dpr/Battle/Logic/FieldStatus.h"
#include "externals/Dpr/Battle/View/BattleViewCore.h"
#include "externals/Dpr/Battle/View/Systems/BattleViewSystem.h"
#include "externals/UnityEngine/Color.h"
#include "externals/UnityEngine/Component.h"
#include "externals/UnityEngine/GameObject.h"
#include "externals/UnityEngine/Material.h"
#include "externals/UnityEngine/Renderer.h"
#include "externals/UnityEngine/SceneManagement/SceneManager.h"
#include "externals/UnityEngine/_Object.h"

#include "data/infight_weather.h"
#include "data/utils.h"
#include "data/weathers.h"

#include "features/battle/battle.h"

#include "logger/logger.h"

using Dpr::Battle::View::Systems::BattleViewSystem;

namespace {
    struct TrackedMaterial {
        UnityEngine::Material::Object* material;
        bool hasColor;
        bool hasGloss;
        UnityEngine::Color::Fields baseColor;
        float baseGloss;
    };

    struct Layers {
        float wet;
        float ice;
        float snow;
        float sand;
        float dry;

        bool IsZero() const {
            return wet <= 0.0f && ice <= 0.0f && snow <= 0.0f && sand <= 0.0f && dry <= 0.0f;
        }
    };

    enum class State {
        WAITING_FOR_BATTLE,  // No battle view yet, or objects not loaded
        READY,               // Materials collected, field follows the weather
        FINALIZED,           // Battle is ending, original values restored
    };

    // The Switch system counter runs at a fixed 19.2 MHz.
    constexpr double SYSTEM_TICK_FREQUENCY = 19200000.0;

    State sState = State::WAITING_FOR_BATTLE;
    void* sViewSystem = nullptr;
    uint64_t sLastUpdateTick = 0;

    nn::vector<TrackedMaterial> sMaterials;

    Layers sTarget {};                                        // Modelled field state
    Layers sShown {};                                         // What is currently rendered
    InFightWeatherKind sActiveKind = InFightWeatherKind::CLEAR;   // Weather the field reacts to
    InFightWeatherKind sPendingKind = InFightWeatherKind::CLEAR;  // New weather waiting for its delay
    float sDelay = 0.0f;
    uint32_t sLastTurn = 0;
    bool sDirty = false;

    float Clamp01(float v) {
        return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
    }

    float Lerp(float a, float b, float t) {
        return a + (b - a) * t;
    }

    float MoveTowards(float current, float target, float maxDelta) {
        if (current < target) return current + maxDelta >= target ? target : current + maxDelta;
        if (current > target) return current - maxDelta <= target ? target : current - maxDelta;
        return current;
    }

    double TicksToSeconds(uint64_t ticks) {
        return (double)ticks / SYSTEM_TICK_FREQUENCY;
    }

    InFightWeatherKind KindFromBattleWeather(uint8_t weather) {
        switch (weather) {
            case array_index(BATTLE_WEATHERS, "Harsh Sunlight"):
                return InFightWeatherKind::SUN;
            case array_index(BATTLE_WEATHERS, "Extremely Harsh Sunlight"):
                return InFightWeatherKind::EXTREME_SUN;
            case array_index(BATTLE_WEATHERS, "Rain"):
                return InFightWeatherKind::RAIN;
            case array_index(BATTLE_WEATHERS, "Heavy Rain"):
                return InFightWeatherKind::HEAVY_RAIN;
            case array_index(BATTLE_WEATHERS, "Hail"):
            case array_index(BATTLE_WEATHERS, "Snow"):
                return InFightWeatherKind::SNOW;
            case array_index(BATTLE_WEATHERS, "Sandstorm"):
                return InFightWeatherKind::SAND;
            case array_index(BATTLE_WEATHERS, "Strong Winds"):
                return InFightWeatherKind::WIND;
            default:
                return InFightWeatherKind::CLEAR;
        }
    }

    uint32_t GetTurnCount(BattleViewSystem::Object* viewSystem) {
        auto& entry = viewSystem->klass->vtable._64_GetTurnCount;
        using Fn = uint32_t (*)(BattleViewSystem::Object*, const MethodInfo*);
        // Mask: the managed return type may be narrower than 32 bits.
        return ((Fn)entry.methodPtr)(viewSystem, entry.method) & 0xFFFF;
    }

    uint8_t GetBattleWeather(BattleViewSystem::Object* viewSystem) {
        return viewSystem->virtual_GetFieldStatus()->GetWeather();
    }

    // --- Field model ---------------------------------------------------------------------------

    void ApplyRule(Layers& s, InFightWeatherKind kind, float scale) {
        const auto& r = INFIGHT_WEATHER_RULES[(int)kind];

        // Puddles freeze
        float frozen = s.wet * Clamp01(r.freezeRate * scale);
        s.wet -= frozen;
        s.ice += frozen;

        // Ice and snow melt back into water
        float iceMelted = s.ice < r.iceMelt * scale ? s.ice : r.iceMelt * scale;
        float snowMelted = s.snow < r.snowMelt * scale ? s.snow : r.snowMelt * scale;
        s.ice -= iceMelted;
        s.snow -= snowMelted;
        s.wet += (iceMelted + snowMelted) * INFIGHT_WEATHER_MELT_TO_WET;

        s.wet += (r.wetGain - r.wetLoss) * scale;
        s.snow += r.snowGain * scale;
        s.sand += (r.sandGain - r.sandLoss) * scale;
        s.dry += (r.dryGain - r.dryLoss) * scale;

        s.wet = Clamp01(s.wet);
        s.ice = Clamp01(s.ice);
        s.snow = Clamp01(s.snow);
        s.sand = Clamp01(s.sand);
        s.dry = Clamp01(s.dry);
    }

    void LogLayers(const char* reason) {
        Logger::log("[InFightWeather] %s (weather %d): wet=%.2f ice=%.2f snow=%.2f sand=%.2f dry=%.2f\n",
                    reason, (int)sActiveKind, sTarget.wet, sTarget.ice, sTarget.snow, sTarget.sand, sTarget.dry);
    }

    // --- Rendering -----------------------------------------------------------------------------

    bool IsExcludedName(const nn::string& name) {
        for (int i = 0; i < INFIGHT_WEATHER_EXCLUDED_NAME_COUNT; i++) {
            if (name.find(INFIGHT_WEATHER_EXCLUDED_NAMES[i]) != nn::string::npos)
                return true;
        }
        return false;
    }

    void CompositeLayer(float color[3], float& gloss, const InFightWeatherLayerLook& look, float amount) {
        if (amount <= 0.0f)
            return;

        for (int i = 0; i < 3; i++) {
            color[i] *= Lerp(1.0f, look.multiply[i], amount);
            color[i] = Lerp(color[i], look.overlay[i], look.overlayAmount * amount);
        }
        gloss = Lerp(gloss, look.gloss, look.glossAmount * amount);
    }

    // Returns false if the arena is gone.
    bool RenderLayers(const Layers& layers) {
        if (sMaterials.empty())
            return false;

        // Safety net: if the first material was destroyed, the arena is gone.
        if (UnityEngine::_Object::op_Equality((UnityEngine::_Object::Object*)sMaterials[0].material, nullptr)) {
            sMaterials.clear();
            return false;
        }

        auto colorName = System::String::Create(INFIGHT_WEATHER_COLOR_PROPERTY);
        auto glossName = System::String::Create(INFIGHT_WEATHER_GLOSS_PROPERTY);

        for (auto& tracked : sMaterials) {
            float color[3] = { tracked.baseColor.r, tracked.baseColor.g, tracked.baseColor.b };
            float gloss = tracked.baseGloss;

            // Bottom to top
            CompositeLayer(color, gloss, INFIGHT_WEATHER_LAYER_DRY, layers.dry);
            CompositeLayer(color, gloss, INFIGHT_WEATHER_LAYER_WET, layers.wet);
            CompositeLayer(color, gloss, INFIGHT_WEATHER_LAYER_SAND, layers.sand);
            CompositeLayer(color, gloss, INFIGHT_WEATHER_LAYER_ICE, layers.ice);
            CompositeLayer(color, gloss, INFIGHT_WEATHER_LAYER_SNOW, layers.snow);

            if (tracked.hasColor) {
                UnityEngine::Color::Object c {};
                c.fields.r = Clamp01(color[0]);
                c.fields.g = Clamp01(color[1]);
                c.fields.b = Clamp01(color[2]);
                c.fields.a = tracked.baseColor.a;
                tracked.material->SetColor(colorName, c);
            }

            if (tracked.hasGloss)
                tracked.material->SetFloat(glossName, Clamp01(gloss));
        }

        return true;
    }

    void CollectFieldMaterials() {
        system_load_typeinfo(0x7deb);
        system_load_typeinfo(0x1e84);
        system_load_typeinfo(0x1e8d);

        auto colorName = System::String::Create(INFIGHT_WEATHER_COLOR_PROPERTY);
        auto glossName = System::String::Create(INFIGHT_WEATHER_GLOSS_PROPERTY);

        auto scene = UnityEngine::SceneManagement::SceneManager::GetActiveScene();
        auto roots = scene.GetRootGameObjects();
        if (roots == nullptr)
            return;

        Logger::log("[InFightWeather] Scanning scene %s (%d roots)\n",
                    scene.get_name()->asCString().c_str(), (int)roots->max_length);

        System::RuntimeTypeHandle::Object handle {};
        handle.fields.value = &UnityEngine::Component::getClass()->_1.byval_arg;
        auto componentType = System::Type::GetTypeFromHandle(handle);

        for (uint64_t r = 0; r < roots->max_length; r++) {
            auto root = roots->m_Items[r];
            if (root == nullptr || !root->get_activeSelf())
                continue;

            auto rootName = ((UnityEngine::_Object::Object*)root)->GetName()->asCString();
            Logger::log("[InFightWeather]  root %s\n", rootName.c_str());
            if (IsExcludedName(rootName))
                continue;

            // All components in children (recursive, active only)
            auto components = root->GetComponentsInternal<UnityEngine::Component>(componentType, true, true, false, false, nullptr);
            if (components == nullptr)
                continue;

            for (uint64_t c = 0; c < components->max_length; c++) {
                auto component = (Il2CppObject*)components->m_Items[c];
                if (component == nullptr)
                    continue;

                // Only static arena geometry. Pokémon/trainers use SkinnedMeshRenderer.
                const char* className = component->klass->_1.name;
                if (className == nullptr || strcmp(className, "MeshRenderer") != 0)
                    continue;

                auto renderer = (UnityEngine::Renderer::Object*)component;
                auto go = (UnityEngine::_Object::Object*)((UnityEngine::Component::Object*)renderer)->get_gameObject();
                auto goName = go->GetName()->asCString();
                if (IsExcludedName(goName))
                    continue;

                // Instanced materials, so we never modify shared assets
                auto materials = renderer->get_materials();
                if (materials == nullptr)
                    continue;

                for (uint64_t m = 0; m < materials->max_length; m++) {
                    auto material = materials->m_Items[m];
                    if (material == nullptr)
                        continue;

                    TrackedMaterial tracked {};
                    tracked.material = material;
                    tracked.hasColor = material->HasProperty(colorName);
                    tracked.hasGloss = material->HasProperty(glossName);
                    if (!tracked.hasColor && !tracked.hasGloss)
                        continue;

                    tracked.baseColor = tracked.hasColor ? material->GetColor(colorName).fields
                                                         : UnityEngine::Color::Fields { 1.0f, 1.0f, 1.0f, 1.0f };
                    tracked.baseGloss = tracked.hasGloss ? material->GetFloat(glossName) : 0.0f;

                    Logger::log("[InFightWeather]    %s / %s (color=%d gloss=%d)\n", goName.c_str(),
                                ((UnityEngine::_Object::Object*)material)->GetName()->asCString().c_str(),
                                tracked.hasColor, tracked.hasGloss);

                    sMaterials.push_back(tracked);
                    if ((int)sMaterials.size() >= INFIGHT_WEATHER_MAX_MATERIALS) {
                        Logger::log("[InFightWeather] Material cap reached\n");
                        return;
                    }
                }
            }
        }

        Logger::log("[InFightWeather] Tracking %d materials\n", (int)sMaterials.size());
    }

    // --- Lifecycle -----------------------------------------------------------------------------

    void RestoreOriginal() {
        if (!sShown.IsZero())
            RenderLayers(Layers {});
        sShown = Layers {};
    }

    // Forget every cached pointer. If the tracked arena is still alive (the update hook merely paused),
    // put the original values back first so the next scan doesn't record tinted colors as the base.
    void ResetForNewBattle(void* viewSystem) {
        if (sState == State::READY)
            RestoreOriginal(); // Checks the arena is still alive
        sMaterials.clear();
        sViewSystem = viewSystem;
        sState = State::WAITING_FOR_BATTLE;
        sTarget = Layers {};
        sShown = Layers {};
        sActiveKind = InFightWeatherKind::CLEAR;
        sPendingKind = InFightWeatherKind::CLEAR;
        sDelay = 0.0f;
        sLastTurn = 0;
        sDirty = false;
    }

    void StartBattle(BattleViewSystem::Object* viewSystem) {
        CollectFieldMaterials();
        sState = State::READY;
        sLastTurn = GetTurnCount(viewSystem);

        // Weather already active when the battle starts (overworld rain, Drizzle lead...):
        // the field has been under it for a while, and is shown that way right away.
        sActiveKind = KindFromBattleWeather(GetBattleWeather(viewSystem));
        sPendingKind = sActiveKind;
        if (sActiveKind != InFightWeatherKind::CLEAR) {
            for (int i = 0; i < INFIGHT_WEATHER_PRESET_TURNS; i++)
                ApplyRule(sTarget, sActiveKind, 1.0f);
            sShown = sTarget;
            sDirty = true;
            LogLayers("Battle start");
        }
    }

    void UpdateModel(BattleViewSystem::Object* viewSystem, float deltaTime) {
        // New turns: the weather that was in effect acts on the field (or the field recovers).
        uint32_t turn = GetTurnCount(viewSystem);
        if (turn > sLastTurn) {
            for (uint32_t t = sLastTurn; t < turn; t++)
                ApplyRule(sTarget, sActiveKind, 1.0f);
            LogLayers("New turn");
        }
        sLastTurn = turn;

        // Weather change: wait a bit so the ground follows the weather animation, then kick it off.
        auto wanted = KindFromBattleWeather(GetBattleWeather(viewSystem));
        if (wanted != sPendingKind) {
            Logger::log("[InFightWeather] Weather %d -> %d\n", (int)sPendingKind, (int)wanted);
            sPendingKind = wanted;
            sDelay = INFIGHT_WEATHER_START_DELAY_SECONDS;
        }

        if (sPendingKind != sActiveKind) {
            sDelay -= deltaTime;
            if (sDelay <= 0.0f) {
                sActiveKind = sPendingKind;
                // The end of a weather doesn't reset anything: the "clear" rules take over turn by turn.
                if (sActiveKind != InFightWeatherKind::CLEAR)
                    ApplyRule(sTarget, sActiveKind, INFIGHT_WEATHER_START_KICK);
                LogLayers("Weather started");
            }
        }
    }

    void UpdateShown(float deltaTime) {
        float step = deltaTime / INFIGHT_WEATHER_FADE_SECONDS;
        Layers previous = sShown;

        sShown.wet = MoveTowards(sShown.wet, sTarget.wet, step);
        sShown.ice = MoveTowards(sShown.ice, sTarget.ice, step);
        sShown.snow = MoveTowards(sShown.snow, sTarget.snow, step);
        sShown.sand = MoveTowards(sShown.sand, sTarget.sand, step);
        sShown.dry = MoveTowards(sShown.dry, sTarget.dry, step);

        if (memcmp(&previous, &sShown, sizeof(Layers)) != 0)
            sDirty = true;

        if (sDirty) {
            RenderLayers(sShown);
            sDirty = false;
        }
    }
}

void InFightWeather_OnUpdate(float deltaTime) {
    Dpr::Battle::View::BattleViewCore::getClass()->initIfNeeded();
    auto core = Dpr::Battle::View::BattleViewCore::get_Instance();
    if (core == nullptr)
        return;

    auto viewSystem = core->fields._ViewSystem_k__BackingField;
    if (viewSystem == nullptr)
        return;

    // Detect a new battle: different view system, or the hook hasn't run for a while.
    uint64_t nowTick = svcGetSystemTick();
    if ((void*)viewSystem != sViewSystem || sLastUpdateTick == 0 ||
        TicksToSeconds(nowTick - sLastUpdateTick) > INFIGHT_WEATHER_NEW_BATTLE_GAP_SECONDS)
        ResetForNewBattle(viewSystem);
    sLastUpdateTick = nowTick;

    auto& f = viewSystem->fields;
    if (f.m_isFinalize) {
        if (sState == State::READY) {
            RestoreOriginal();
            sState = State::FINALIZED;
        }
        return;
    }

    if (sState == State::FINALIZED)
        return;

    if (sState == State::WAITING_FOR_BATTLE) {
        if (!f.m_isFinishLoadObjects)
            return;
        StartBattle(viewSystem);
    }

    if (sMaterials.empty())
        return;

    UpdateModel(viewSystem, deltaTime);
    UpdateShown(deltaTime);
}

void exl_infight_weather_main() {
    // Per-frame update is driven by the shared BattleViewUISystem.OnUpdate hook.
    InstallHooks_BattleViewUISystem_OnUpdate();
}
