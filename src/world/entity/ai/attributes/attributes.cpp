#include "world/entity/ai/attributes/attributes.hpp"

#include <algorithm>

#include "core/registries.hpp"
#include "generated/behaviour.hpp"
#include "network/friendly_byte_buf.hpp"
#include "util/log.hpp"

namespace mc::attributes {

std::optional<int> byName(std::string_view name) { return registries::id("minecraft:attribute", name); }

double playerBase(int attribute) {
    const auto& a = gen::kAttributes[attribute];
    return a.player ? a.playerBase : a.defaultValue;
}

double calculate(int attribute, double base, const std::vector<Modifier>& modifiers) {
    for (const auto& m : modifiers)
        if (m.operation == 0) base += m.amount;
    double result = base;
    for (const auto& m : modifiers)
        if (m.operation == 1) result += base * m.amount;
    for (const auto& m : modifiers)
        if (m.operation == 2) result *= 1.0 + m.amount;
    const auto& a = gen::kAttributes[attribute];
    return std::clamp(result, a.min, a.max); // RangedAttribute.sanitizeValue
}

bool slotGroupMatches(std::string_view group, EquipmentSlot slot) {
    bool hand = slot == EquipmentSlot::MainHand || slot == EquipmentSlot::OffHand;
    if (group == "any") return true;
    if (group == "hand") return hand;
    if (group == "armor") return !hand;
    switch (slot) {
    case EquipmentSlot::MainHand: return group == "mainhand";
    case EquipmentSlot::OffHand: return group == "offhand";
    case EquipmentSlot::Feet: return group == "feet";
    case EquipmentSlot::Legs: return group == "legs";
    case EquipmentSlot::Chest: return group == "chest";
    case EquipmentSlot::Head: return group == "head";
    }
    return false;
}

std::string_view operationName(int operation) {
    return operation == 1 ? "add_multiplied_base" : operation == 2 ? "add_multiplied_total" : "add_value";
}

int operationByName(std::string_view name) {
    return name == "add_multiplied_base" ? 1 : name == "add_multiplied_total" ? 2 : 0;
}

} // namespace mc::attributes

namespace mc {

using attributes::Modifier;

// ---------------------------------------------------------------- AttributeInstance

AttributeInstance::AttributeInstance(int attribute, AttributeMap* owner)
    : attribute_(attribute), owner_(owner), base_(gen::kAttributes[attribute].defaultValue) {}

void AttributeInstance::setBaseValue(double value) {
    if (value == base_) return;
    base_ = value;
    setDirty();
}

const Modifier* AttributeInstance::modifier(std::string_view id) const {
    for (const auto& m : modifiers_)
        if (m.id == id) return &m;
    return nullptr;
}

std::vector<Modifier> AttributeInstance::permanentModifiers() const {
    std::vector<Modifier> out;
    for (const auto& m : modifiers_)
        if (std::find(permanent_.begin(), permanent_.end(), m.id) != permanent_.end()) out.push_back(m);
    return out;
}

void AttributeInstance::addModifier(Modifier m) {
    if (hasModifier(m.id)) { // vanilla throws: a programming error
        log::warn("Modifier {} is already applied on attribute {}", m.id, gen::kAttributes[attribute_].name);
        return;
    }
    modifiers_.push_back(std::move(m));
    setDirty();
}

void AttributeInstance::addOrUpdateTransientModifier(Modifier m) {
    for (auto& existing : modifiers_) {
        if (existing.id != m.id) continue;
        if (existing == m) return;
        existing = std::move(m); // (Object2ObjectArrayMap.put keeps the position)
        setDirty();
        return;
    }
    modifiers_.push_back(std::move(m));
    setDirty();
}

void AttributeInstance::addTransientModifier(Modifier m) { addModifier(std::move(m)); }

void AttributeInstance::addPermanentModifier(Modifier m) {
    std::string id = m.id;
    addModifier(std::move(m));
    if (std::find(permanent_.begin(), permanent_.end(), id) == permanent_.end()) permanent_.push_back(std::move(id));
}

void AttributeInstance::addOrReplacePermanentModifier(Modifier m) {
    removeModifier(m.id);
    addPermanentModifier(std::move(m));
}

bool AttributeInstance::removeModifier(std::string_view id) {
    auto it = std::find_if(modifiers_.begin(), modifiers_.end(), [&](const Modifier& m) { return m.id == id; });
    if (it == modifiers_.end()) return false;
    modifiers_.erase(it);
    std::erase(permanent_, std::string(id));
    setDirty();
    return true;
}

void AttributeInstance::removeModifiers() {
    for (const auto& m : std::vector<Modifier>(modifiers_)) removeModifier(m.id);
}

double AttributeInstance::value() const {
    if (dirty_) {
        cached_ = attributes::calculate(attribute_, base_, modifiers_);
        dirty_ = false;
    }
    return cached_;
}

void AttributeInstance::replaceFrom(const AttributeInstance& other) {
    base_ = other.base_;
    modifiers_ = other.modifiers_;
    permanent_ = other.permanent_;
    setDirty();
}

nbt::Compound AttributeInstance::pack() const {
    nbt::Compound c;
    c.put("id", std::string(gen::kAttributes[attribute_].name));
    c.put("base", base_);
    std::vector<Modifier> permanent = permanentModifiers();
    if (!permanent.empty()) { // optionalFieldOf("modifiers", List.of())
        nbt::List list{nbt::TagType::Compound, {}};
        for (const auto& m : permanent) {
            nbt::Compound mc;
            mc.put("id", m.id);
            mc.put("amount", m.amount);
            mc.put("operation", std::string(attributes::operationName(m.operation)));
            list.items.push_back(std::move(mc));
        }
        c.put("modifiers", std::move(list));
    }
    return c;
}

void AttributeInstance::apply(const nbt::Compound& packed) {
    base_ = packed.getDouble("base");
    if (const nbt::List* mods = packed.getList("modifiers")) {
        for (const auto& e : mods->items) {
            const nbt::Compound* m = e.asCompound();
            if (!m) continue;
            Modifier mod{m->getString("id"), m->getDouble("amount"), attributes::operationByName(m->getString("operation"))};
            std::string id = mod.id;
            bool replaced = false;
            for (auto& existing : modifiers_)
                if (existing.id == id) existing = mod, replaced = true;
            if (!replaced) modifiers_.push_back(std::move(mod));
            if (std::find(permanent_.begin(), permanent_.end(), id) == permanent_.end()) permanent_.push_back(std::move(id));
        }
    }
    setDirty();
}

void AttributeInstance::setDirty() {
    dirty_ = true;
    if (owner_) owner_->onAttributeModified(*this);
}

// ---------------------------------------------------------------- AttributeMap

AttributeMap::AttributeMap(std::span<const gen::EntityAttributeBase> supplier) : supplier_(supplier), instances_(gen::kAttributes.size()) {}

const gen::EntityAttributeBase* AttributeMap::supplied(int attribute) const {
    for (const auto& a : supplier_)
        if (a.attribute == attribute) return &a;
    return nullptr;
}

void AttributeMap::onAttributeModified(AttributeInstance& instance) {
    if (std::find(toUpdate_.begin(), toUpdate_.end(), &instance) == toUpdate_.end()) toUpdate_.push_back(&instance);
    if (gen::kAttributes[instance.attribute()].syncable && std::find(toSync_.begin(), toSync_.end(), &instance) == toSync_.end())
        toSync_.push_back(&instance);
}

AttributeInstance* AttributeMap::instance(int attribute) {
    if (attribute < 0 || static_cast<size_t>(attribute) >= instances_.size()) return nullptr;
    if (instances_[attribute]) return instances_[attribute].get();
    const gen::EntityAttributeBase* base = supplied(attribute);
    if (!base) return nullptr;
    // AttributeSupplier.createInstance: a copy of the supplier's template (replaceFrom marks it
    // changed, so a newly created instance is always synced).
    auto created = std::make_unique<AttributeInstance>(attribute, this);
    AttributeInstance template_(attribute, nullptr);
    template_.setBaseValue(base->base);
    created->replaceFrom(template_);
    created_.push_back(created.get());
    instances_[attribute] = std::move(created);
    return instances_[attribute].get();
}

bool AttributeMap::hasAttribute(int attribute) const {
    return (static_cast<size_t>(attribute) < instances_.size() && instances_[attribute]) || supplied(attribute);
}

bool AttributeMap::hasModifier(int attribute, std::string_view id) const {
    return static_cast<size_t>(attribute) < instances_.size() && instances_[attribute] && instances_[attribute]->hasModifier(id);
}

double AttributeMap::value(int attribute) const {
    if (static_cast<size_t>(attribute) < instances_.size() && instances_[attribute]) return instances_[attribute]->value();
    const gen::EntityAttributeBase* base = supplied(attribute);
    // (vanilla throws for an attribute the entity doesn't have)
    return attributes::calculate(attribute, base ? base->base : gen::kAttributes[attribute].defaultValue, {});
}

double AttributeMap::baseValue(int attribute) const {
    if (static_cast<size_t>(attribute) < instances_.size() && instances_[attribute]) return instances_[attribute]->baseValue();
    const gen::EntityAttributeBase* base = supplied(attribute);
    return base ? base->base : gen::kAttributes[attribute].defaultValue;
}

std::vector<AttributeInstance*> AttributeMap::syncableAttributes() const {
    std::vector<AttributeInstance*> out;
    for (AttributeInstance* i : created_)
        if (gen::kAttributes[i->attribute()].syncable) out.push_back(i);
    return out;
}

void AttributeMap::addTransientAttributeModifiers(const std::vector<std::pair<int, Modifier>>& modifiers) {
    for (const auto& [attribute, m] : modifiers) {
        if (AttributeInstance* i = instance(attribute)) {
            i->removeModifier(m.id);
            i->addTransientModifier(m);
        }
    }
}

void AttributeMap::removeAttributeModifiers(const std::vector<std::pair<int, Modifier>>& modifiers) {
    for (const auto& [attribute, m] : modifiers)
        if (static_cast<size_t>(attribute) < instances_.size() && instances_[attribute]) instances_[attribute]->removeModifier(m.id);
}

void AttributeMap::assignAllValues(const AttributeMap& other) {
    for (AttributeInstance* o : other.created_)
        if (AttributeInstance* self = instance(o->attribute())) self->replaceFrom(*o);
}

void AttributeMap::assignBaseValues(const AttributeMap& other) {
    for (AttributeInstance* o : other.created_)
        if (AttributeInstance* self = instance(o->attribute())) self->setBaseValue(o->baseValue());
}

void AttributeMap::assignPermanentModifiers(const AttributeMap& other) {
    for (AttributeInstance* o : other.created_)
        if (AttributeInstance* self = instance(o->attribute()))
            for (auto& m : o->permanentModifiers()) self->addPermanentModifier(m);
}

bool AttributeMap::resetBaseValue(int attribute) {
    const gen::EntityAttributeBase* base = supplied(attribute);
    if (!base) return false;
    if (static_cast<size_t>(attribute) < instances_.size() && instances_[attribute]) instances_[attribute]->setBaseValue(base->base);
    return true;
}

nbt::List AttributeMap::pack() const {
    nbt::List out{nbt::TagType::Compound, {}};
    for (AttributeInstance* i : created_) out.items.push_back(i->pack());
    return out;
}

void AttributeMap::apply(const nbt::List& packed) {
    for (const auto& e : packed.items) {
        const nbt::Compound* c = e.asCompound();
        if (!c) continue;
        auto id = attributes::byName(c->getString("id"));
        if (!id) continue;
        if (AttributeInstance* i = instance(*id)) i->apply(*c);
    }
}

void writeUpdateAttributes(ByteWriter& out, int entityId, const std::vector<AttributeInstance*>& instances) {
    out.writeVarInt(entityId);
    out.writeVarInt(static_cast<int32_t>(instances.size()));
    for (const AttributeInstance* i : instances) { // ClientboundUpdateAttributesPacket.AttributeSnapshot
        out.writeVarInt(i->attribute());
        out.writeDouble(i->baseValue());
        out.writeVarInt(static_cast<int32_t>(i->modifiers().size()));
        for (const auto& m : i->modifiers()) {
            out.writeUtf(m.id);
            out.writeDouble(m.amount);
            out.writeVarInt(m.operation);
        }
    }
}

} // namespace mc
