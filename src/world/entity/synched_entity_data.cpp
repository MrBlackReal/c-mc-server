#include "world/entity/synched_entity_data.hpp"

#include <cstdlib>

#include "util/log.hpp"
#include "world/item/item_stack.hpp"

namespace mc {

SynchedEntityData::DataItem& SynchedEntityData::item(Accessor a) {
    if (a.id < 0 || a.id >= static_cast<int>(items_.size()) || items_[a.id].serializer < 0) {
        log::error("SynchedEntityData: value {} is not defined", a.id);
        std::abort();
    }
    return items_[a.id];
}

const SynchedEntityData::DataItem& SynchedEntityData::item(Accessor a) const { return const_cast<SynchedEntityData*>(this)->item(a); }

void SynchedEntityData::define(Accessor a, Bytes initial) {
    if (a.id >= static_cast<int>(items_.size())) items_.resize(a.id + 1);
    if (items_[a.id].serializer >= 0) {
        log::error("SynchedEntityData: duplicate id value for {}", a.id);
        std::abort();
    }
    items_[a.id] = {a.serializer, initial, std::move(initial), false};
}

void SynchedEntityData::redefine(Accessor a, Bytes initial) {
    DataItem& it = item(a);
    it.value = initial;
    it.initial = std::move(initial);
}

void SynchedEntityData::build(int count, std::string_view entityType) {
    bool ok = static_cast<int>(items_.size()) == count;
    for (int i = 0; ok && i < count; i++) ok = items_[i].serializer >= 0;
    if (!ok) {
        log::error("SynchedEntityData: {} defines {} values, expected {} (ids 0..{})", entityType, items_.size(), count, count - 1);
        std::abort();
    }
}

void SynchedEntityData::set(Accessor a, Bytes value, bool force) {
    DataItem& it = item(a);
    if (!force && value == it.value) return;
    it.value = std::move(value);
    it.dirty = true;
    dirty_ = true;
}

void SynchedEntityData::refresh(Accessor a, Bytes value) { item(a).value = std::move(value); }

const SynchedEntityData::Bytes& SynchedEntityData::get(Accessor a) const { return item(a).value; }

std::vector<SynchedEntityData::DataValue> SynchedEntityData::packDirty() {
    std::vector<DataValue> out;
    if (!dirty_) return out;
    dirty_ = false;
    for (size_t i = 0; i < items_.size(); i++) {
        if (!items_[i].dirty) continue;
        items_[i].dirty = false;
        out.push_back({static_cast<int>(i), items_[i].serializer, items_[i].value});
    }
    return out;
}

std::vector<SynchedEntityData::DataValue> SynchedEntityData::nonDefaultValues() const {
    std::vector<DataValue> out;
    for (size_t i = 0; i < items_.size(); i++)
        if (items_[i].value != items_[i].initial) out.push_back({static_cast<int>(i), items_[i].serializer, items_[i].value});
    return out;
}

void SynchedEntityData::writeValues(ByteWriter& out, const std::vector<DataValue>& values) {
    for (const DataValue& v : values) { // DataValue.write
        out.writeByte(static_cast<uint8_t>(v.id));
        out.writeVarInt(v.serializer);
        out.writeBytes(v.value);
    }
    out.writeByte(0xff);
}

SynchedEntityData::Bytes SynchedEntityData::varInt(int32_t v) {
    ByteWriter w;
    w.writeVarInt(v);
    return std::move(w.data());
}

SynchedEntityData::Bytes SynchedEntityData::floatValue(float v) {
    ByteWriter w;
    w.writeFloat(v);
    return std::move(w.data());
}

SynchedEntityData::Bytes SynchedEntityData::itemStack(const ItemStack& stack) {
    ByteWriter w;
    stack.write(w); // ItemStack.OPTIONAL_STREAM_CODEC
    return std::move(w.data());
}

SynchedEntityData::Bytes SynchedEntityData::blockPos(BlockPos pos) {
    ByteWriter w;
    w.writeBlockPos(pos.x, pos.y, pos.z);
    return std::move(w.data());
}

SynchedEntityData::Bytes SynchedEntityData::optionalBlockPos(const std::optional<BlockPos>& pos) {
    ByteWriter w;
    w.writeBool(pos.has_value());
    if (pos) w.writeBlockPos(pos->x, pos->y, pos->z);
    return std::move(w.data());
}

int32_t SynchedEntityData::getInt(Accessor a) const {
    ByteReader r(get(a));
    return r.readVarInt();
}

float SynchedEntityData::getFloat(Accessor a) const {
    ByteReader r(get(a));
    return r.readFloat();
}

} // namespace mc
