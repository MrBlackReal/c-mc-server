#pragma once

#include <functional>
#include <map>
#include <string>

#include "world/item/item_stack.hpp"

namespace mc {

// net.minecraft.world.item.ItemCooldowns (with ServerItemCooldowns' notifications): cooldowns by
// group, the use_cooldown component's cooldown_group or else the item's id.
class ItemCooldowns {
public:
    // ServerItemCooldowns: ClientboundCooldownPacket(group, duration), 0 when a cooldown ends.
    std::function<void(const std::string& group, int duration)> onChanged;

    bool isOnCooldown(const ItemStack& stack) const { return cooldownPercent(stack, 0.0f) > 0.0f; }
    float cooldownPercent(const ItemStack& stack, float partial) const;
    void tick();
    static std::string cooldownGroup(const ItemStack& stack);
    void addCooldown(const ItemStack& stack, int ticks) { addCooldown(cooldownGroup(stack), ticks); }
    void addCooldown(const std::string& group, int ticks);
    void removeCooldown(const std::string& group);

private:
    struct Instance {
        int start, end;
    };
    // (A HashMap in vanilla: the order of ends in one tick can differ; only packets show it.)
    std::map<std::string, Instance> cooldowns_;
    int tickCount_ = 0;
};

} // namespace mc
