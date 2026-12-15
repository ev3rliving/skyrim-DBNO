#pragma once
#include <cmath>
#include <initializer_list>
#include <string_view>

namespace DBNORules
{
    // A deferred entry is not a downed state: damage and regeneration remain native.
    struct DeferredEntry
    {
        bool pending{ false };
        void Reset() { pending = false; }
        bool Poll(float health, float maximum, float threshold, bool swimming, bool airborne)
        {
            if (!std::isfinite(health) || !std::isfinite(maximum) || !std::isfinite(threshold) ||
                health <= 0.0f || maximum <= 0.0f || health > maximum * threshold / 100.0f)
                pending = false;
            return pending && !swimming && !airborne;
        }
    };

    inline bool LeftApocrypha(bool episodeInApocrypha, bool currentlyInApocrypha, bool cellReady)
    {
        return cellReady && episodeInApocrypha && !currentlyInApocrypha;
    }

    inline float FilterHealthRegen(float value, bool enabled, bool downed,
        bool player, bool loading, bool healthRegenValue)
    {
        return enabled && downed && player && !loading && healthRegenValue ? 0.0f : value;
    }

    inline float DownedHealthRegenDelay(float existing, float delta)
    {
        // Leave a full second after this update, including unusually long frames.
        const float minimum = (std::isfinite(delta) && delta > 0.0f ? delta : 0.0f) + 1.0f;
        return std::isfinite(existing) && existing > minimum ? existing : minimum;
    }

    inline bool InstantRagdollOnDeath(bool original, bool enabled, bool option, bool downed, bool player, bool killmove = false)
    {
        return original || (enabled && option && downed && player && !killmove);
    }

    inline bool CanControlAnimation(bool deadOrDying, bool killmove, bool deathTransition, float health)
    {
        return !deadOrDying && !killmove && !deathTransition && std::isfinite(health) && health > 0.0f;
    }

    enum class LandingAction { None, Wait, Repair };
    struct LandingRecovery
    {
        bool pending{ false };
        double groundedSince{ -1.0 };
        void Reset() { pending = false; groundedSince = -1.0; }
        LandingAction Observe(bool downedAndAlive, bool airborne, double now)
        {
            if (!downedAndAlive || !std::isfinite(now)) { Reset(); return LandingAction::None; }
            if (airborne) { pending = true; groundedSince = -1.0; return LandingAction::Wait; }
            if (!pending) return LandingAction::None;
            if (groundedSince < 0.0 || now < groundedSince) groundedSince = now;
            // Let the landing transition finish before requesting the crawl idle.
            if (now - groundedSince < 0.25) return LandingAction::Wait;
            Reset();
            return LandingAction::Repair;
        }
    };

    inline bool ShouldBlockJump(bool enabled, bool downed, bool player, bool loading, bool canAnimate)
    {
        return enabled && downed && player && !loading && canAnimate;
    }

    inline bool IsJumpStart(std::string_view event)
    {
        for (const auto name : {std::string_view("jumpstart"), std::string_view("jumpstandingstart"), std::string_view("jumpdirectionalstart")}) {
            if (event.size() != name.size()) continue;
            bool match = true;
            for (std::size_t i = 0; i < name.size(); ++i) {
                char c = event[i];
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
                if (c != name[i]) { match = false; break; }
            }
            if (match) return true;
        }
        return false;
    }

    inline bool ShouldSuppressStagger(bool enabled, bool option, bool downed, bool player, std::string_view event)
    {
        if (!enabled || !option || !downed || !player) return false;
        constexpr std::string_view start = "staggerstart";
        if (event.size() != start.size()) return false;
        for (std::size_t i = 0; i < start.size(); ++i) {
            char c = event[i];
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
            if (c != start[i]) return false;
        }
        return true;
    }

    inline bool ShouldEnter(float before, float after, float maximum, float threshold)
    {
        return std::isfinite(before) && std::isfinite(after) && std::isfinite(maximum) &&
            std::isfinite(threshold) && maximum > 0.0f && after > 0.0f && after < before &&
            after <= maximum * threshold / 100.0f;
    }
    inline float ClampSetting(float value, float low, float high, float fallback)
    {
        if (!std::isfinite(value)) return fallback;
        return value < low ? low : value > high ? high : value;
    }

    // Keep a baseline across engine updates, independent of damage callback timing.
    struct HealthObserver
    {
        float previous{ 0.0f };
        bool valid{ false };
        void Reset() { valid = false; }
        bool Sample(float health, float maximum, float threshold)
        {
            const bool enter = valid && ShouldEnter(previous, health, maximum, threshold);
            previous = health;
            valid = std::isfinite(health) && health > 0.0f;
            return enter;
        }
    };
}
