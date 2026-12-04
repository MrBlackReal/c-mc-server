#include "world/item/item_cooldowns.hpp"

#include <algorithm>

#include "world/item/item_logic.hpp"

namespace mc {

float ItemCooldowns::cooldownPercent(const ItemStack& stack, float partial) const {
    auto it = cooldowns_.find(cooldownGroup(stack));
    if (it == cooldowns_.end()) return 0.0f;
    float duration = static_cast<float>(it->second.end - it->second.start);
    float remaining = static_cast<float>(it->second.end) - (static_cast<float>(tickCount_) + partial);
    return std::clamp(remaining / duration, 0.0f, 1.0f);
}

void ItemCooldowns::tick() {
    tickCount_++;
    for (auto it = cooldowns_.begin(); it != cooldowns_.end();) {
        if (it->second.end <= tickCount_) {
            std::string group = it->first;
            it = cooldowns_.erase(it);
            if (onChanged) onChanged(group, 0);
        } else {
            ++it;
        }
    }
}

std::string ItemCooldowns::cooldownGroup(const ItemStack& stack) {
    std::string id(items::name(stack.item));
    auto useCooldown = items::effectiveComponent(stack, "minecraft:use_cooldown");
    if (!useCooldown) return id;
    const nbt::Compound* c = useCooldown->asCompound();
    if (!c || !c->contains("cooldown_group")) return id;
    std::string group = c->getString("cooldown_group");
    return group.find(':') == std::string::npos ? "minecraft:" + group : group;
}

void ItemCooldowns::addCooldown(const std::string& group, int ticks) {
    cooldowns_[group] = {tickCount_, tickCount_ + ticks};
    if (onChanged) onChanged(group, ticks);
}

void ItemCooldowns::removeCooldown(const std::string& group) {
    cooldowns_.erase(group);
    if (onChanged) onChanged(group, 0);
}

} // namespace mc
