#pragma once

#include "nbt/tag.hpp"

namespace mc {

class ServerPlayer;

// net.minecraft.world.food.FoodData: a player's hunger, saturation and exhaustion.
struct FoodData {
    int foodLevel = 20;
    float saturationLevel = 5.0f;
    float exhaustionLevel = 0.0f;
    int tickTimer = 0;

    // FoodData.eat(food, saturationModifier): FoodConstants.saturationByModifier.
    void eat(int food, float saturationModifier) { add(food, static_cast<float>(food) * saturationModifier * 2.0f); }
    // FoodData.eat(FoodProperties): nutrition and saturation as the food component gives them.
    void eatProperties(int nutrition, float saturation) { add(nutrition, saturation); }
    // Exhaustion, saturation, food, natural regeneration and starving.
    void tick(ServerPlayer& player);

    bool hasEnoughFood() const { return static_cast<float>(foodLevel) > 6.0f; } // (sprinting)
    bool needsFood() const { return foodLevel < 20; }
    void addExhaustion(float amount);

    void read(const nbt::Compound& tag);
    void save(nbt::Compound& tag) const;

private:
    void add(int food, float saturation);
};

} // namespace mc
