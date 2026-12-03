#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "generated/entities.hpp"
#include "network/friendly_byte_buf.hpp"
#include "core/direction.hpp"

namespace mc {

struct ItemStack;

// Port of net.minecraft.network.syncher.SynchedEntityData: an entity's values that clients see,
// each under an EntityDataAccessor (id + serializer, from gen::entity_data).
//
// Values are kept as their network encoding (the serializer's codec, without id and serializer
// id). Comparing encodings is how vanilla's equals() behaves for these types: records and boxed
// numbers compare by value (floats bitwise, like Float.equals). ItemStack has no equals() in
// vanilla, so a set() of one is always a change: pass force for those (setItem does).
//
// Vanilla's Builder: each class's constructor defines its own values in turn (superclass first),
// and the concrete class finishes with build(<Class>::kCount), which checks that nothing is missing.
class SynchedEntityData {
public:
    using Accessor = gen::entity_data::Accessor;
    using Bytes = std::vector<uint8_t>;

    void define(Accessor accessor, Bytes initial);
    // A subclass's different default for a value its superclass defined (vanilla calls the
    // overridden getter while defining, e.g. Dolphin.getMaxAirSupply).
    void redefine(Accessor accessor, Bytes initial);
    // SynchedEntityData.Builder.build: every id below `count` must be defined. Aborts otherwise,
    // like vanilla's IllegalStateException, since it's a porting mistake.
    void build(int count, std::string_view entityType);

    void set(Accessor accessor, Bytes value, bool force = false);
    // The value changed in place without a set() (vanilla mutating the very ItemStack it stores):
    // new values for snapshots, not dirty.
    void refresh(Accessor accessor, Bytes value);
    const Bytes& get(Accessor accessor) const;

    bool isDirty() const { return dirty_; }
    // packDirty: the changed values, clearing their dirty flags. Empty if none.
    struct DataValue {
        int id;
        int serializer;
        Bytes value;
    };
    std::vector<DataValue> packDirty();
    // getNonDefaultValues (empty if all are at their default).
    std::vector<DataValue> nonDefaultValues() const;
    // ClientboundSetEntityDataPacket's list: each value, then the 0xff terminator.
    static void writeValues(ByteWriter& out, const std::vector<DataValue>& values);

    // Encodings, by serializer.
    static Bytes byteValue(int8_t v) { return {static_cast<uint8_t>(v)}; } // BYTE
    static Bytes varInt(int32_t v);                                       // INT, POSE, DIRECTION, ...
    static Bytes floatValue(float v);                                     // FLOAT
    static Bytes boolValue(bool v) { return {static_cast<uint8_t>(v ? 1 : 0)}; } // BOOLEAN
    static Bytes itemStack(const ItemStack& stack);                       // ITEM_STACK
    static Bytes blockPos(BlockPos pos);                                  // BLOCK_POS
    static Bytes optionalBlockPos(const std::optional<BlockPos>& pos);    // OPTIONAL_BLOCK_POS
    static Bytes noComponent() { return boolValue(false); }               // OPTIONAL_COMPONENT empty

    // Typed access to the simple ones.
    int8_t getByte(Accessor a) const { return static_cast<int8_t>(get(a).at(0)); }
    void setByte(Accessor a, int8_t v) { set(a, byteValue(v)); }
    int32_t getInt(Accessor a) const;
    void setInt(Accessor a, int32_t v) { set(a, varInt(v)); }
    float getFloat(Accessor a) const;
    void setFloat(Accessor a, float v) { set(a, floatValue(v)); }
    bool getBool(Accessor a) const { return get(a).at(0) != 0; }
    void setBool(Accessor a, bool v) { set(a, boolValue(v)); }
    void setItem(Accessor a, const ItemStack& stack) { set(a, itemStack(stack), true); }

private:
    struct DataItem {
        int serializer = -1; // -1: not defined
        Bytes value, initial;
        bool dirty = false;
    };
    DataItem& item(Accessor accessor);
    const DataItem& item(Accessor accessor) const;

    std::vector<DataItem> items_; // by id
    bool dirty_ = false;
};

} // namespace mc
