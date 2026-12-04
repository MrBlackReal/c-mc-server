#pragma once

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "generated/entities.hpp"
#include "nbt/tag.hpp"
#include "world/entity/player/inventory.hpp"

namespace mc {
class ByteWriter;
}

// AttributeModifier helpers and lookups.
namespace mc::attributes {

struct Modifier {
    std::string id;
    double amount;
    int operation; // AttributeModifier.Operation: 0 add_value, 1 add_multiplied_base, 2 add_multiplied_total
    bool operator==(const Modifier&) const = default;
};

std::optional<int> byName(std::string_view name); // minecraft:attribute id
// The player's base value (DefaultAttributes for the player), or the attribute's default.
double playerBase(int attribute);
// AttributeInstance.calculateValue, sanitized to the attribute's range.
double calculate(int attribute, double base, const std::vector<Modifier>& modifiers);
// EquipmentSlotGroup.test
bool slotGroupMatches(std::string_view group, EquipmentSlot slot);
std::string_view operationName(int operation); // AttributeModifier.Operation serialized name
int operationByName(std::string_view name);

} // namespace mc::attributes

namespace mc {

class AttributeMap;

// Port of net.minecraft.world.entity.ai.attributes.AttributeInstance: a base value and modifiers
// (by id, in the order they were added, like modifierById), some of them permanent (saved).
//
// addOrUpdateTransientModifier only counts as a change when the modifier differs: vanilla
// compares object identity, which for its constant modifiers (creative reach, sprinting) is
// the same thing.
class AttributeInstance {
public:
    AttributeInstance(int attribute, AttributeMap* owner);
    AttributeInstance(const AttributeInstance&) = delete;
    AttributeInstance& operator=(const AttributeInstance&) = delete;

    int attribute() const { return attribute_; }
    double baseValue() const { return base_; }
    void setBaseValue(double value);
    const attributes::Modifier* modifier(std::string_view id) const;
    bool hasModifier(std::string_view id) const { return modifier(id) != nullptr; }
    const std::vector<attributes::Modifier>& modifiers() const { return modifiers_; }
    std::vector<attributes::Modifier> permanentModifiers() const;
    void addOrUpdateTransientModifier(attributes::Modifier m);
    void addTransientModifier(attributes::Modifier m);
    void addPermanentModifier(attributes::Modifier m);
    void addOrReplacePermanentModifier(attributes::Modifier m);
    bool removeModifier(std::string_view id);
    void removeModifiers();
    double value() const;
    void replaceFrom(const AttributeInstance& other);
    // AttributeInstance.Packed (the "attributes" list entries).
    nbt::Compound pack() const;
    void apply(const nbt::Compound& packed);

private:
    void addModifier(attributes::Modifier m);
    void setDirty();

    int attribute_;
    AttributeMap* owner_;
    double base_;
    std::vector<attributes::Modifier> modifiers_;
    std::vector<std::string> permanent_;
    mutable bool dirty_ = true;
    mutable double cached_ = 0;
};

// Port of AttributeMap: an entity's attributes, created on first use from its type's default
// attributes (AttributeSupplier). Only the created instances are synced to clients and saved.
class AttributeMap {
public:
    explicit AttributeMap(std::span<const gen::EntityAttributeBase> supplier);
    AttributeMap(const AttributeMap&) = delete;
    AttributeMap& operator=(const AttributeMap&) = delete;

    // getInstance: created (and marked changed) on first use; null if the entity doesn't have it.
    AttributeInstance* instance(int attribute);
    bool hasAttribute(int attribute) const;
    bool hasModifier(int attribute, std::string_view id) const;
    double value(int attribute) const;
    double baseValue(int attribute) const;
    // getSyncableAttributes: the created instances clients know about.
    std::vector<AttributeInstance*> syncableAttributes() const;
    // getAttributesToSync / getAttributesToUpdate (callers clear them).
    std::vector<AttributeInstance*>& attributesToSync() { return toSync_; }
    std::vector<AttributeInstance*>& attributesToUpdate() { return toUpdate_; }
    void addTransientAttributeModifiers(const std::vector<std::pair<int, attributes::Modifier>>& modifiers);
    void removeAttributeModifiers(const std::vector<std::pair<int, attributes::Modifier>>& modifiers);
    void assignAllValues(const AttributeMap& other);
    void assignBaseValues(const AttributeMap& other);
    void assignPermanentModifiers(const AttributeMap& other);
    bool resetBaseValue(int attribute);
    nbt::List pack() const;
    void apply(const nbt::List& packed);

private:
    friend class AttributeInstance;
    void onAttributeModified(AttributeInstance& instance);
    const gen::EntityAttributeBase* supplied(int attribute) const;

    std::span<const gen::EntityAttributeBase> supplier_;
    std::vector<std::unique_ptr<AttributeInstance>> instances_; // by attribute id
    std::vector<AttributeInstance*> created_;                  // in creation order
    std::vector<AttributeInstance*> toSync_, toUpdate_;
};

// ClientboundUpdateAttributesPacket's body: the entity and each instance's snapshot.
void writeUpdateAttributes(ByteWriter& out, int entityId, const std::vector<AttributeInstance*>& instances);

} // namespace mc
