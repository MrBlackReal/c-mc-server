#include "world/food/food_data.hpp"

#include <algorithm>

#include "server/level/server_level.hpp"
#include "server/level/server_player.hpp"
#include "world/damagesource/damage_source.hpp"

namespace mc {

void FoodData::add(int food, float saturation) {
    foodLevel = std::clamp(food + foodLevel, 0, 20);
    saturationLevel = std::clamp(saturation + saturationLevel, 0.0f, static_cast<float>(foodLevel));
}

void FoodData::tick(ServerPlayer& player) {
    ServerLevel& level = player.level();
    int difficulty = level.difficulty; // (0 peaceful, 1 easy, 2 normal, 3 hard)
    if (exhaustionLevel > 4.0f) {
        exhaustionLevel -= 4.0f;
        if (saturationLevel > 0.0f) saturationLevel = std::max(saturationLevel - 1.0f, 0.0f);
        else if (difficulty != 0) foodLevel = std::max(foodLevel - 1, 0);
    }
    bool naturalRegen = level.gameRules().getBool(GameRules::NaturalHealthRegeneration);
    bool hurt = player.isHurt();
    if (naturalRegen && saturationLevel > 0.0f && hurt && foodLevel >= 20) {
        if (++tickTimer >= 10) { // saturated: fast healing, paid with saturation
            float saturationSpent = std::min(saturationLevel, 6.0f);
            player.heal(saturationSpent / 6.0f);
            addExhaustion(saturationSpent);
            tickTimer = 0;
        }
    } else if (naturalRegen && foodLevel >= 18 && hurt) {
        if (++tickTimer >= 80) {
            player.heal(1.0f);
            addExhaustion(6.0f);
            tickTimer = 0;
        }
    } else if (foodLevel <= 0) {
        if (++tickTimer >= 80) {
            float health = player.health();
            if (health > 10.0f || difficulty == 3 || (health > 1.0f && difficulty == 2))
                player.hurt(level, damage_sources::starve(), 1.0f);
            tickTimer = 0;
        }
    } else {
        tickTimer = 0;
    }
}

void FoodData::addExhaustion(float amount) { exhaustionLevel = std::min(exhaustionLevel + amount, 40.0f); }

void FoodData::read(const nbt::Compound& tag) {
    foodLevel = tag.getInt("foodLevel", 20);
    tickTimer = tag.getInt("foodTickTimer", 0);
    saturationLevel = static_cast<float>(tag.getDouble("foodSaturationLevel", 5.0f));
    exhaustionLevel = static_cast<float>(tag.getDouble("foodExhaustionLevel", 0.0f));
}

void FoodData::save(nbt::Compound& tag) const {
    tag.put("foodLevel", foodLevel);
    tag.put("foodTickTimer", tickTimer);
    tag.put("foodSaturationLevel", saturationLevel);
    tag.put("foodExhaustionLevel", exhaustionLevel);
}

} // namespace mc
