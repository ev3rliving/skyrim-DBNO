#include "pch.h"
#include "Hooks.h"
#include "ReviveManager.h"
#include "Settings.h"
#include "DBNORules.h"
#include "DamageHook.h"
#include "HookValidation.h"

namespace Hooks
{
    using namespace RE;

    namespace
    {
        struct PlayerUpdateHook
        {
            static inline REL::Relocation<void (*)(PlayerCharacter*, float)> original;
            static inline DBNORules::HealthObserver healthObserver;
            static inline int generation = -1;
            static inline std::atomic<bool> gameReady{ false };
            static inline std::atomic<bool> monitorStarted{ false };
            static inline std::atomic<bool> pollPending{ false };

            static void Observe(PlayerCharacter* player, bool timerPoll)
            {
                if (!gameReady.load()) { healthObserver.Reset(); return; }
                if (auto* ui = RE::UI::GetSingleton(); ui && ui->GameIsPaused()) return;
                if (ReviveManager::UpdateEnvironment(player)) { healthObserver.Reset(); return; }
                auto& settings = Settings::GetSingleton();
                const int currentGeneration = ReviveManager::g_resetVersion.load();
                if (currentGeneration != generation) {
                    healthObserver.Reset();
                    generation = currentGeneration;
                }
                if (!ReviveManager::CanControlAnimation(player) || !player->Is3DLoaded() ||
                    settings.disableMod.load() || ReviveManager::g_postLoadPending.load() ||
                    ReviveManager::GetState() != ReviveManager::State::Idle || DamageHook::IsPostReviveInvuln()) {
                    healthObserver.Reset();
                    return;
                }
                const float hp = player->AsActorValueOwner()->GetActorValue(ActorValue::kHealth);
                const float maximum = player->GetActorValueMax(ActorValue::kHealth);
                const float threshold = settings.bleedoutThresholdPercent.load();
                if (healthObserver.Sample(hp, maximum, threshold)) {
                    SKSE::log::info("[SkyrimDBNO] {} observed surviving threshold damage: hp={}, max={}, threshold={}%",
                        timerPoll ? "Independent health monitor" : "Player update", hp, maximum, threshold);
                    ReviveManager::EnterBleedout(player);
                }
            }

            static void StartMonitor()
            {
                if (monitorStarted.exchange(true)) return;
                // The worker only schedules bounded game-thread tasks. It never reads actors.
                std::thread([]() {
                    for (;;) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(100));
                        if (!gameReady.load() || pollPending.exchange(true)) continue;
                        const int queuedGeneration = ReviveManager::g_resetVersion.load();
                        if (auto* tasks = SKSE::GetTaskInterface()) tasks->AddTask([queuedGeneration]() {
                            pollPending.store(false);
                            if (!gameReady.load() || ReviveManager::g_resetVersion.load() != queuedGeneration) return;
                            Observe(PlayerCharacter::GetSingleton(), true);
                        });
                        else pollPending.store(false);
                    }
                }).detach();
                SKSE::log::info("[SkyrimDBNO] Independent 100ms health monitor installed (TFC-compatible)");
            }

            static void Update(PlayerCharacter* player, float delta)
            {
                if (ReviveManager::UpdateEnvironment(player)) healthObserver.Reset();
                const auto state = ReviveManager::GetState();
                if (player && !Settings::GetSingleton().disableMod.load() &&
                    !ReviveManager::g_postLoadPending.load() &&
                    (state == ReviveManager::State::Downed || state == ReviveManager::State::DownedInvuln)) {
                    // Set this BEFORE the engine update can tick regeneration.
                    // Combat state is deliberately irrelevant. No persistent AV edits.
                    player->UpdateRegenDelay(ActorValue::kHealth,
                        DBNORules::DownedHealthRegenDelay(player->GetRegenDelay(ActorValue::kHealth), delta));
                }
                original(player, delta);
                Observe(player, false);
            }
        };

        bool IsPlayerBeastForm()
        {
            return ReviveManager::IsPlayerBeastRace();
        }

        bool IsPlayerDownedOrInvuln()
        {
            auto st = ReviveManager::g_state.load();
            return st == ReviveManager::State::Downed || st == ReviveManager::State::DownedInvuln;
        }

        bool BlockPlayerJump()
        {
            auto* player = PlayerCharacter::GetSingleton();
            return DBNORules::ShouldBlockJump(!Settings::GetSingleton().disableMod.load(),
                IsPlayerDownedOrInvuln(), player != nullptr, ReviveManager::g_postLoadPending.load(),
                ReviveManager::CanControlAnimation(player));
        }

        struct JumpInputHook
        {
            static inline REL::Relocation<bool (*)(JumpHandler*, InputEvent*)> original;
            static bool CanProcess(JumpHandler* handler, InputEvent* event)
            {
                // Reject only the player's jump action. Do not swallow the raw key:
                // free-camera movement and other input handlers still receive it.
                if (BlockPlayerJump()) return false;
                return original(handler, event);
            }
            static void Install()
            {
                REL::Relocation<std::uintptr_t> table{JumpHandler::VTABLE[0]};
                // CanProcess remains slot 1; later input methods shift on 1.7.
                if (!DBNOValidation::HookTarget(table.address(), 1)) {
                    SKSE::log::error("[SkyrimDBNO] Jump input guard unavailable: invalid handler target");
                    return;
                }
                original = table.write_vfunc(1, CanProcess);
                SKSE::log::info("[SkyrimDBNO] Downed jump input guard installed (including TFC)");
            }
        };

        struct HealthRegenHook
        {
            static inline REL::Relocation<float (*)(const ActorValueOwner*, ActorValue)> original;

            static float GetValue(const ActorValueOwner* owner, ActorValue value)
            {
                const float result = original(owner, value);
                if (value != ActorValue::kHealRate && value != ActorValue::kHealRateMult) return result;
                auto* player = PlayerCharacter::GetSingleton();
                // No actor-value queries in this guard: avoid recursive GetActorValue calls.
                return DBNORules::FilterHealthRegen(result, !Settings::GetSingleton().disableMod.load(),
                    IsPlayerDownedOrInvuln(), player && owner == player->AsActorValueOwner(),
                    ReviveManager::g_postLoadPending.load(), true);
            }

            static void Install()
            {
                auto* player = PlayerCharacter::GetSingleton();
                if (!player) {
                    SKSE::log::error("[SkyrimDBNO] Health regen hook unavailable: player singleton missing");
                    return;
                }
                // The ActorValueOwner base offset changes between Skyrim runtimes.
                // Resolve it through CommonLib's runtime accessor, never a static cast.
                auto* owner = player->AsActorValueOwner();
                const auto address = *reinterpret_cast<std::uintptr_t*>(owner);
                const REL::Relocation<std::uintptr_t> expected{ PlayerCharacter::VTABLE[5] };
                if (address != expected.address()) {
                    SKSE::log::error("[SkyrimDBNO] Health regen hook skipped: unexpected ActorValueOwner vtable");
                    return;
                }
                REL::Relocation<std::uintptr_t> vtable{ address };
                original = vtable.write_vfunc(0x1, GetValue);
                SKSE::log::info("[SkyrimDBNO] Player health regeneration rate filter installed");
            }
        };

        struct DeathHook
        {
            static inline REL::Relocation<void (*)(Actor*, Actor*, float, bool, bool)> original;

            static void Kill(Actor* victim, Actor* attacker, float damage, bool sendEvent, bool instantRagdoll)
            {
                auto& settings = Settings::GetSingleton();
                // Capture DBNO state before the original dispatches TESDeathEvent and clears it.
                const bool isPlayer = victim && victim->IsPlayerRef();
                const bool killmove = victim && victim->IsInKillMove();
                const bool wasTransition = isPlayer ? ReviveManager::g_deathTransition.exchange(true) : false;
                const bool selected = DBNORules::InstantRagdollOnDeath(instantRagdoll,
                    !settings.disableMod.load(), settings.ragdollOnDeathWhileDowned.load(),
                    IsPlayerDownedOrInvuln(), isPlayer, killmove);
                if (isPlayer && killmove && IsPlayerDownedOrInvuln())
                    SKSE::log::info("[SkyrimDBNO] Downed death during killmove: preserving engine execution behavior");
                if (selected && !instantRagdoll)
                    SKSE::log::info("[SkyrimDBNO] Downed death: requesting instant ragdoll");
                // Preserve the killer, damage, event flag, and the engine's existing ragdoll requests.
                original(victim, attacker, damage, sendEvent, selected);
                if (isPlayer) ReviveManager::g_deathTransition.store(wasTransition);
            }
        };

        struct StaggerHook
        {
            using Holder = IAnimationGraphManagerHolder;
            static inline REL::Relocation<bool (*)(Holder*, const BSFixedString&)> original;

            static bool Notify(Holder* holder, const BSFixedString& event)
            {
                auto* player = PlayerCharacter::GetSingleton();
                auto& settings = Settings::GetSingleton();
                // This interface is a TESObjectREFR base, not the versioned ActorValueOwner base.
                const bool isPlayer = player && holder == static_cast<Holder*>(player);
                const char* name = event.c_str();
                if (isPlayer && BlockPlayerJump() && DBNORules::IsJumpStart(name ? std::string_view(name) : std::string_view{})) {
                    if (settings.debug.load())
                        SKSE::log::debug("[SkyrimDBNO] Suppressed jump-start request while downed: {}", name);
                    return false;
                }
                if (DBNORules::ShouldSuppressStagger(!settings.disableMod.load(),
                        settings.ignoreStaggerWhileDowned.load(), IsPlayerDownedOrInvuln() && ReviveManager::CanControlAnimation(player),
                        isPlayer, name ? std::string_view(name) : std::string_view{})) {
                    if (settings.debug.load())
                        SKSE::log::debug("[SkyrimDBNO] Suppressed stagger-start request while downed: {}", name);
                    // Report the start request as rejected. Damage processing is untouched.
                    return false;
                }
                return original(holder, event);
            }

            static void Install()
            {
                auto* player = PlayerCharacter::GetSingleton();
                if (!player) {
                    SKSE::log::error("[SkyrimDBNO] Stagger hook unavailable: player singleton missing");
                    return;
                }
                auto* holder = static_cast<Holder*>(player);
                // Resolve the actual interface vtable rather than guessing an Actor offset.
                const auto address = *reinterpret_cast<std::uintptr_t*>(holder);
                const REL::Relocation<std::uintptr_t> expected{ PlayerCharacter::VTABLE[3] };
                if (address != expected.address()) {
                    SKSE::log::error("[SkyrimDBNO] Stagger hook skipped: unexpected animation-holder vtable");
                    return;
                }
                REL::Relocation<std::uintptr_t> vtable{ address };
                // IAnimationGraphManagerHolder::NotifyAnimationGraph is virtual slot 1.
                original = vtable.write_vfunc(0x1, Notify);
                SKSE::log::info("[SkyrimDBNO] Player stagger-start filter installed; enabled={}",
                    Settings::GetSingleton().ignoreStaggerWhileDowned.load());
            }
        };

        NiAVObject* Load3D(Character& a_this, bool a_arg1)
        {
            if (Settings::GetSingleton().disableMod.load() || IsPlayerBeastForm())
                return _Load3D(a_this, a_arg1);
            auto* ret = _Load3D(a_this, a_arg1);
            if (!a_this.IsPlayerRef() || !a_this.Is3DLoaded() || !ReviveManager::CanControlAnimation(&a_this)) return ret;
            if (ReviveManager::UpdateEnvironment(&a_this)) return ret;
            if (ReviveManager::g_postLoadPending.load()) {
                auto* idle = ReviveManager::GetBleedoutStop();
                auto* proc = a_this.GetActorRuntimeData().currentProcess;
                if (idle && proc) {
                    proc->PlayIdle(&a_this, idle, &a_this);
                    if (Settings::GetSingleton().debug.load())
                        SKSE::log::debug("[SkyrimDBNO] Load3D: post-load BleedoutStop");
                }
            } else if (IsPlayerDownedOrInvuln()) {
                // Use the normal repair loop so 3D reload cannot force crawling mid-fall.
                ReviveManager::RequestAnimationRepair();
            }
            return ret;
        }

    }

    void SetHealthMonitoringReady(bool ready)
    {
        PlayerUpdateHook::gameReady.store(ready);
        PlayerUpdateHook::healthObserver.Reset();
    }

    void Install()
    {
        REL::Relocation<std::uintptr_t> charVtbl{ PlayerCharacter::VTABLE[0] };
        _Load3D = charVtbl.write_vfunc(0x6A, Load3D);
        PlayerUpdateHook::original = charVtbl.write_vfunc(0xAD, PlayerUpdateHook::Update);
        // Actor::KillImpl on SE/AE; use the player's own original implementation.
        DeathHook::original = charVtbl.write_vfunc(0x10E, DeathHook::Kill);
        SKSE::log::info("[SkyrimDBNO] Downed-death ragdoll hook installed; enabled={}",
            Settings::GetSingleton().ragdollOnDeathWhileDowned.load());
        StaggerHook::Install();
        JumpInputHook::Install();
        HealthRegenHook::Install();
        PlayerUpdateHook::StartMonitor();


        SKSE::log::info("[SkyrimDBNO] 3D hook and post-update health observer installed");
    }
}
