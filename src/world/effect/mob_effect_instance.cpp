#include "world/effect/mob_effect_instance.hpp"

#include <algorithm>

#include "core/registries.hpp"
#include "generated/behaviour.hpp"
#include "network/friendly_byte_buf.hpp"

namespace mc {

MobEffectInstance::MobEffectInstance(int effect, int duration, int amplifier, bool ambient, bool visible)
    : MobEffectInstance(effect, duration, amplifier, ambient, visible, visible) {}

MobEffectInstance::MobEffectInstance(int effect, int duration, int amplifier, bool ambient, bool visible, bool showIcon)
    : effect(effect), duration(duration), amplifier(std::clamp(amplifier, 0, 255)), ambient(ambient), visible(visible), showIcon(showIcon) {}

MobEffectInstance::MobEffectInstance(const MobEffectInstance& o)
    : effect(o.effect), duration(o.duration), amplifier(o.amplifier), ambient(o.ambient), visible(o.visible), showIcon(o.showIcon),
      hiddenEffect(o.hiddenEffect ? std::make_unique<MobEffectInstance>(*o.hiddenEffect) : nullptr) {}

MobEffectInstance& MobEffectInstance::operator=(const MobEffectInstance& o) {
    if (this != &o) *this = MobEffectInstance(o);
    return *this;
}

MobEffectInstance MobEffectInstance::detailsOf(const MobEffectInstance& o) {
    MobEffectInstance copy;
    copy.effect = o.effect;
    copy.setDetailsFrom(o);
    return copy;
}

void MobEffectInstance::setDetailsFrom(const MobEffectInstance& o) {
    duration = o.duration;
    amplifier = o.amplifier;
    ambient = o.ambient;
    visible = o.visible;
    showIcon = o.showIcon;
}

bool MobEffectInstance::update(const MobEffectInstance& takeOver) {
    bool changed = false;
    if (takeOver.amplifier > amplifier) {
        if (takeOver.isShorterDurationThan(*this)) {
            auto prevHidden = std::move(hiddenEffect);
            hiddenEffect = std::make_unique<MobEffectInstance>(detailsOf(*this));
            hiddenEffect->hiddenEffect = std::move(prevHidden);
        }
        amplifier = takeOver.amplifier;
        duration = takeOver.duration;
        changed = true;
    } else if (isShorterDurationThan(takeOver)) {
        if (takeOver.amplifier == amplifier) {
            duration = takeOver.duration;
            changed = true;
        } else if (!hiddenEffect) {
            hiddenEffect = std::make_unique<MobEffectInstance>(detailsOf(takeOver));
        } else {
            hiddenEffect->update(takeOver);
        }
    }
    if ((!takeOver.ambient && ambient) || changed) {
        ambient = takeOver.ambient;
        changed = true;
    }
    if (takeOver.visible != visible) {
        visible = takeOver.visible;
        changed = true;
    }
    if (takeOver.showIcon != showIcon) {
        showIcon = takeOver.showIcon;
        changed = true;
    }
    return changed;
}

void MobEffectInstance::tickDownDuration() {
    if (hiddenEffect) hiddenEffect->tickDownDuration();
    if (!isInfiniteDuration() && duration != 0) duration--; // mapDuration(d -> d - 1)
}

bool MobEffectInstance::downgradeToHiddenEffect() {
    if (duration != 0 || !hiddenEffect) return false;
    setDetailsFrom(*hiddenEffect);
    hiddenEffect = std::move(hiddenEffect->hiddenEffect);
    return true;
}

void MobEffectInstance::writeUpdatePacket(ByteWriter& out, bool blend) const {
    out.writeVarInt(effect); // Holder<MobEffect>
    out.writeVarInt(amplifier);
    out.writeVarInt(duration);
    out.writeByte(static_cast<uint8_t>((ambient ? 1 : 0) | (visible ? 2 : 0) | (showIcon ? 4 : 0) | (blend ? 8 : 0)));
}

void MobEffectInstance::writeParticle(ByteWriter& out) const {
    const gen::EffectParticle& p = gen::kEffectParticles[effect][ambient ? 1 : 0];
    out.writeVarInt(p.type);
    if (p.hasColor) out.writeInt(p.color); // ColorParticleOption
}

void MobEffectInstance::saveDetails(nbt::Compound& tag) const {
    // Details.MAP_CODEC: defaults are left out, except show_icon (optionalFieldOf, always present)
    if (amplifier != 0) tag.put("amplifier", static_cast<int8_t>(amplifier));
    if (duration != 0) tag.put("duration", duration);
    if (ambient) tag.put("ambient", nbt::byteTag(true));
    if (!visible) tag.put("show_particles", nbt::byteTag(false));
    tag.put("show_icon", nbt::byteTag(showIcon));
    if (hiddenEffect) {
        nbt::Compound hidden;
        hiddenEffect->saveDetails(hidden);
        tag.put("hidden_effect", std::move(hidden));
    }
}

nbt::Compound MobEffectInstance::save() const {
    nbt::Compound tag;
    tag.put("id", std::string(registries::name("minecraft:mob_effect", effect)));
    saveDetails(tag);
    return tag;
}

MobEffectInstance MobEffectInstance::loadDetails(int effect, const nbt::Compound& tag) {
    bool visible = tag.getBool("show_particles", true);
    MobEffectInstance e(effect, tag.getInt("duration"), tag.getInt("amplifier") & 0xFF, tag.getBool("ambient"), visible,
                        tag.getBool("show_icon", visible)); // Details.create: show_icon defaults to show_particles
    if (const nbt::Compound* hidden = tag.getCompound("hidden_effect"))
        e.hiddenEffect = std::make_unique<MobEffectInstance>(loadDetails(effect, *hidden));
    return e;
}

std::optional<MobEffectInstance> MobEffectInstance::load(const nbt::Compound& tag) {
    auto id = registries::id("minecraft:mob_effect", tag.getString("id"));
    if (!id) return std::nullopt;
    return loadDetails(*id, tag);
}

} // namespace mc
