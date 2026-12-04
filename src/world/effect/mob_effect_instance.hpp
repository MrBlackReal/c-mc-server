#pragma once

#include <memory>
#include <optional>

#include "nbt/tag.hpp"

namespace mc {

class ByteWriter;

// Port of net.minecraft.world.effect.MobEffectInstance: an effect (minecraft:mob_effect id) with
// its amplifier and remaining duration, and the weaker but longer effects it hides
// (hiddenEffect), which take over when it runs out.
//
// Copies are deep (the hidden chain is copied too); vanilla's copy constructor, which leaves the
// hidden effect out, is detailsOf.
struct MobEffectInstance {
    static constexpr int kInfiniteDuration = -1;

    int effect = 0;
    int duration = 0;
    int amplifier = 0; // 0-255
    bool ambient = false, visible = true, showIcon = true;
    std::unique_ptr<MobEffectInstance> hiddenEffect;

    MobEffectInstance() = default;
    MobEffectInstance(int effect, int duration, int amplifier = 0, bool ambient = false, bool visible = true);
    MobEffectInstance(int effect, int duration, int amplifier, bool ambient, bool visible, bool showIcon);
    MobEffectInstance(const MobEffectInstance& o);
    MobEffectInstance& operator=(const MobEffectInstance& o);
    MobEffectInstance(MobEffectInstance&&) = default;
    MobEffectInstance& operator=(MobEffectInstance&&) = default;
    // new MobEffectInstance(copy): the details without the hidden effects.
    static MobEffectInstance detailsOf(const MobEffectInstance& o);

    // MobEffectInstance.update: `takeOver` (the same effect) replaces a weaker or shorter one,
    // keeping it hidden underneath if it lasts longer. True if anything changed.
    bool update(const MobEffectInstance& takeOver);
    bool isInfiniteDuration() const { return duration == kInfiniteDuration; }
    bool isShorterDurationThan(const MobEffectInstance& other) const {
        return !isInfiniteDuration() && (duration < other.duration || other.isInfiniteDuration());
    }
    bool endsWithin(int ticks) const { return !isInfiniteDuration() && duration <= ticks; }
    bool hasRemainingDuration() const { return isInfiniteDuration() || duration > 0; }
    void tickDownDuration();
    // The hidden effect takes over once this one ran out; true if it did.
    bool downgradeToHiddenEffect();

    // ClientboundUpdateMobEffectPacket (after the entity id).
    void writeUpdatePacket(ByteWriter& out, bool blend) const;
    // getParticleOptions as a ParticleTypes.STREAM_CODEC value (DATA_EFFECT_PARTICLES entries).
    void writeParticle(ByteWriter& out) const;

    // MobEffectInstance.CODEC ("active_effects" entries).
    nbt::Compound save() const;
    static std::optional<MobEffectInstance> load(const nbt::Compound& tag);

private:
    void setDetailsFrom(const MobEffectInstance& o);
    void saveDetails(nbt::Compound& tag) const;
    static MobEffectInstance loadDetails(int effect, const nbt::Compound& tag);
};

} // namespace mc
