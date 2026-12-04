#include "server/level/server_entity.hpp"

#include <cmath>
#include <cstdlib>

#include "generated/packet_ids.hpp"
#include "server/level/server_player.hpp"
#include "util/mth.hpp"
#include "world/entity/entity.hpp"
#include "world/entity/item_entity.hpp"

namespace mc {
namespace pk = packets::play_cb;

namespace {
constexpr double kTolerancePosition = 7.6293945E-6f; // TOLERANCE_LEVEL_POSITION (a float in vanilla)
constexpr int kForcedPosUpdatePeriod = 60;
constexpr int kForcedTeleportPeriod = 400;

void writeVec3(ByteWriter& out, Vec3 v) { // Vec3.STREAM_CODEC
    out.writeDouble(v.x);
    out.writeDouble(v.y);
    out.writeDouble(v.z);
}
} // namespace

// ---------------------------------------------------------------- PositionPath, VecDeltaCodec

void PositionPath::write(ByteWriter& out) const {
    if (steps.empty()) {
        out.writeVarInt(0); // Type.LINEAR
        writeVec3(out, end);
        return;
    }
    out.writeVarInt(1); // Type.STEPPED
    out.writeVarInt(static_cast<int32_t>(steps.size()));
    for (const PositionStep& s : steps) {
        writeVec3(out, s.position);
        out.writeVarInt(s.tickOffset);
    }
}

int64_t VecDeltaCodec::encode(double v) { return static_cast<int64_t>(std::floor(v * 4096.0 + 0.5)); } // Math.round: halves round up

bool VecDeltaCodec::isDeltaTooBig(int64_t xa, int64_t ya, int64_t za) {
    return xa < -32768 || xa > 32767 || ya < -32768 || ya > 32767 || za < -32768 || za > 32767;
}

bool VecDeltaCodec::VecDelta::hasDeltaX() const {
    for (const DeltaStep& s : steps)
        if (s.xa != 0) return true;
    return false;
}

bool VecDeltaCodec::VecDelta::hasDeltaZ() const {
    for (const DeltaStep& s : steps)
        if (s.za != 0) return true;
    return false;
}

void VecDeltaCodec::VecDelta::write(ByteWriter& out) const {
    if (!stepped) {
        out.writeShort(steps[0].xa);
        out.writeShort(steps[0].ya);
        out.writeShort(steps[0].za);
        return;
    }
    for (const DeltaStep& s : steps) {
        out.writeVarInt(s.ticks);
        out.writeShort(s.xa);
        out.writeShort(s.ya);
        out.writeShort(s.za);
    }
}

std::optional<VecDeltaCodec::VecDelta> VecDeltaCodec::tryEncode(Vec3 pos) const {
    int64_t xa = encode(pos.x) - encode(base_.x), ya = encode(pos.y) - encode(base_.y), za = encode(pos.z) - encode(base_.z);
    if (isDeltaTooBig(xa, ya, za)) return std::nullopt;
    return VecDelta{{{static_cast<int16_t>(xa), static_cast<int16_t>(ya), static_cast<int16_t>(za), 0}}, false};
}

std::optional<VecDeltaCodec::VecDelta> VecDeltaCodec::tryEncode(const PositionPath& path) const {
    if (path.steps.empty()) return tryEncode(path.end);
    // VecDelta.Stepped.tryEncode: each step relative to the one before it.
    VecDelta out{{}, true};
    Vec3 base = base_;
    for (const PositionStep& s : path.steps) {
        int64_t xa = encode(s.position.x) - encode(base.x), ya = encode(s.position.y) - encode(base.y), za = encode(s.position.z) - encode(base.z);
        if (isDeltaTooBig(xa, ya, za)) return std::nullopt;
        out.steps.push_back({static_cast<int16_t>(xa), static_cast<int16_t>(ya), static_cast<int16_t>(za), s.tickOffset});
        base = s.position;
    }
    return out;
}

// ---------------------------------------------------------------- SteppedInterpolationTracker

void SteppedInterpolationTracker::addStep(Vec3 pos) {
    if (ticksSinceLastStep_ > 0) {
        trackedSteps_.push_back({pos, ticksSinceLastStep_});
        ticksSinceLastStep_ = 0;
    }
}

void SteppedInterpolationTracker::updateTracking(Entity& entity, Vec3 trackingPos) {
    if (predictedDelta_.lengthSqr() > 1.0E-5f)
        for (PositionStep& s : trackedSteps_) s.position = s.position + predictedDelta_;
    predictedDelta_ = {};
    ticksSinceLastStep_++;
    if (entity.syncPosition) {
        entity.syncPosition = false;
        addStep(trackingPos);
    }
}

PositionPath SteppedInterpolationTracker::getPositionPath(Vec3 currentPosition) {
    addStep(currentPosition);
    if (trackedSteps_.empty()) return PositionPath::linear(currentPosition);
    return {trackedSteps_.back().position, trackedSteps_};
}

void SteppedInterpolationTracker::clear() {
    trackedSteps_.clear();
    ticksSinceLastStep_ = 0;
}

// ---------------------------------------------------------------- ServerEntity

ServerEntity::ServerEntity(Entity& entity, int updateInterval, bool trackDelta, Synchronizer& synchronizer)
    : entity_(entity), updateInterval_(updateInterval), trackDelta_(trackDelta), synchronizer_(synchronizer),
      lastSentYRot_(mth::packDegrees(entity.yRot)), lastSentXRot_(mth::packDegrees(entity.xRot)), lastSentYHeadRot_(mth::packDegrees(entity.yHeadRot())),
      lastSentMovement_(entity.deltaMovement()), wasOnGround_(entity.onGround) {
    if (entity.usesSteppedInterpolation()) stepped_.emplace();
    positionCodec_.setBase(entity.trackingPosition());
    entity.updateDataBeforeSync(); // (vanilla's stack is live in its entity data; ours is refreshed)
    trackedDataValues_ = entity.entityData.nonDefaultValues();
}

void ServerEntity::trackerUpdate(Vec3 pos) {
    if (stepped_) stepped_->updateTracking(entity_, pos);
}

PositionPath ServerEntity::trackerPath(Vec3 pos) { return stepped_ ? stepped_->getPositionPath(pos) : PositionPath::linear(pos); }

void ServerEntity::trackerClear() {
    if (stepped_) stepped_->clear();
}

void ServerEntity::sendChanges() {
    entity_.updateDataBeforeSync();
    // TODO: passengers (ClientboundSetPassengersPacket) and item frames' maps, with those entities.
    Vec3 currentPosition = entity_.trackingPosition();
    trackerUpdate(currentPosition);
    if (entity_.syncPosition) {
        tickCount_ = nextInterval(tickCount_);
        entity_.syncPosition = false;
    }
    if (entity_.needsSync || periodic(tickCount_) || entity_.entityData.isDirty()) {
        int8_t yRotn = mth::packDegrees(entity_.yRot), xRotn = mth::packDegrees(entity_.xRot);
        bool shouldSendRotation = std::abs(yRotn - lastSentYRot_) >= 1 || std::abs(xRotn - lastSentXRot_) >= 1;
        // TODO: passengers (rotation only) and NewMinecartBehavior (ClientboundMoveMinecartPacket).
        teleportDelay_++;
        PositionPath position = trackerPath(currentPosition);
        trackerClear();
        bool positionChanged = positionCodec_.delta(currentPosition).lengthSqr() >= kTolerancePosition;
        bool shouldSendPosition = positionChanged || tickCount_ % kForcedPosUpdatePeriod == 0; // (arrows: always both; TODO with arrows)
        bool hasPosition = false, hasRotation = false;
        std::optional<Packet> packet = createMovePacket(position, yRotn, xRotn, shouldSendPosition, shouldSendRotation, hasPosition, hasRotation);
        if (entity_.needsSync || trackDelta_) { // (|| a LivingEntity that's fall flying)
            Vec3 movement = entity_.deltaMovement();
            double diff = movement.distanceToSqr(lastSentMovement_);
            if (diff > 1.0E-7 || (diff > 0.0 && movement.lengthSqr() == 0.0)) {
                lastSentMovement_ = movement;
                // TODO: AbstractHurtingProjectile bundles ClientboundProjectilePowerPacket with it.
                Packet motion(pk::SET_ENTITY_MOTION);
                motion.writeVarInt(entity_.id());
                motion.writeLpVec3(movement.x, movement.y, movement.z);
                synchronizer_.sendToTrackingPlayers(motion);
            }
        }
        if (packet) {
            synchronizer_.sendToTrackingPlayers(*packet);
            sendDirtyEntityData();
            if (hasPosition) positionCodec_.setBase(currentPosition);
            if (hasRotation) lastSentYRot_ = yRotn, lastSentXRot_ = xRotn;
        } else {
            sendDirtyEntityData();
        }
        wasRiding_ = false;
        int8_t yHeadRot = mth::packDegrees(entity_.yHeadRot());
        if (std::abs(yHeadRot - lastSentYHeadRot_) >= 1) {
            Packet head(pk::ROTATE_HEAD);
            head.writeVarInt(entity_.id());
            head.writeByte(static_cast<uint8_t>(yHeadRot));
            synchronizer_.sendToTrackingPlayers(head);
            lastSentYHeadRot_ = yHeadRot;
        }
        entity_.needsSync = false;
    }
    tickCount_++;
    if (entity_.syncVelocity) {
        entity_.syncVelocity = false;
        Vec3 movement = entity_.deltaMovement();
        Packet motion(pk::SET_ENTITY_MOTION);
        motion.writeVarInt(entity_.id());
        motion.writeLpVec3(movement.x, movement.y, movement.z);
        synchronizer_.sendToTrackingPlayersAndSelf(motion);
    }
}

Packet ServerEntity::positionSync(const PositionPath& position) const {
    Packet p(pk::ENTITY_POSITION_SYNC);
    p.writeVarInt(entity_.id());
    position.write(p);
    p.writeFloat(entity_.yRot);
    p.writeFloat(entity_.xRot);
    p.writeBool(entity_.onGround);
    return p;
}

std::optional<Packet> ServerEntity::createMovePacket(const PositionPath& position, int8_t yRotn, int8_t xRotn, bool shouldSendPosition,
                                                     bool shouldSendRotation, bool& hasPosition, bool& hasRotation) {
    if (entity_.requiresPrecisePosition || teleportDelay_ > kForcedTeleportPeriod || wasRiding_ || wasOnGround_ != entity_.onGround) {
        wasOnGround_ = entity_.onGround;
        teleportDelay_ = 0;
        hasPosition = hasRotation = true;
        return positionSync(position);
    }
    if (shouldSendPosition) {
        std::optional<VecDeltaCodec::VecDelta> delta = positionCodec_.tryEncode(position);
        hasPosition = true;
        if (!delta || isFullPrecisionEncodingRequired(position.end, *delta)) {
            hasRotation = true;
            return positionSync(position);
        }
        auto properties = static_cast<int32_t>((entity_.onGround ? 1 : 0) | delta->stepCount() << 1); // packProperties
        Packet p(shouldSendRotation ? pk::MOVE_ENTITY_POS_ROT : pk::MOVE_ENTITY_POS);
        p.writeVarInt(entity_.id());
        p.writeVarInt(properties);
        delta->write(p);
        if (shouldSendRotation) {
            p.writeByte(static_cast<uint8_t>(yRotn));
            p.writeByte(static_cast<uint8_t>(xRotn));
            hasRotation = true;
        }
        return p;
    }
    if (!shouldSendRotation) return std::nullopt;
    Packet p(pk::MOVE_ENTITY_ROT);
    p.writeVarInt(entity_.id());
    p.writeBool(entity_.onGround);
    p.writeByte(static_cast<uint8_t>(yRotn));
    p.writeByte(static_cast<uint8_t>(xRotn));
    hasRotation = true;
    return p;
}

bool ServerEntity::isFullPrecisionEncodingRequired(Vec3 pos, const VecDeltaCodec::VecDelta& delta) const {
    // An item resting against a block would otherwise be drawn slightly inside it.
    if (!dynamic_cast<const ItemEntity*>(&entity_)) return false;
    if (entity_.verticalCollision && ((delta.hasDeltaX() && VecDeltaCodec::encodingPrecisionLoss(pos.x) != 0.0) ||
                                      (delta.hasDeltaZ() && VecDeltaCodec::encodingPrecisionLoss(pos.z) != 0.0)))
        return true;
    return entity_.horizontalCollision && ((delta.hasDeltaX() && VecDeltaCodec::encodingPrecisionLoss(pos.z) != 0.0) ||
                                           (delta.hasDeltaZ() && VecDeltaCodec::encodingPrecisionLoss(pos.x) != 0.0));
}

void ServerEntity::removePairing(ServerPlayer& player) {
    Packet p(pk::REMOVE_ENTITIES);
    p.writeVarInt(1);
    p.writeVarInt(entity_.id());
    player.connection().send(p);
}

void ServerEntity::addPairing(ServerPlayer& player) {
    // ClientboundBundlePacket: the packets between two delimiters, applied in one go.
    Packet delimiter(pk::BUNDLE_DELIMITER);
    player.connection().send(delimiter);
    for (const Packet& p : pairingData()) player.connection().send(p);
    player.connection().send(delimiter);
}

std::vector<Packet> ServerEntity::pairingData() {
    entity_.updateDataBeforeSync();
    std::vector<Packet> out;
    // Entity.getAddEntityPacket: ClientboundAddEntityPacket(entity, serverEntity, data)
    Packet& add = out.emplace_back(pk::ADD_ENTITY);
    Vec3 base = positionCodec_.base();
    add.writeVarInt(entity_.id());
    add.writeUUID(entity_.uuid());
    add.writeVarInt(entity_.entityType().id);
    add.writeDouble(base.x);
    add.writeDouble(base.y);
    add.writeDouble(base.z);
    add.writeLpVec3(lastSentMovement_.x, lastSentMovement_.y, lastSentMovement_.z);
    add.writeByte(static_cast<uint8_t>(lastSentXRot_));
    add.writeByte(static_cast<uint8_t>(lastSentYRot_));
    add.writeByte(static_cast<uint8_t>(lastSentYHeadRot_));
    add.writeVarInt(entity_.spawnData());
    if (!trackedDataValues_.empty()) {
        Packet& data = out.emplace_back(pk::SET_ENTITY_DATA);
        data.writeVarInt(entity_.id());
        SynchedEntityData::writeValues(data, trackedDataValues_);
    }
    if (auto* living = dynamic_cast<LivingEntity*>(&entity_)) {
        std::vector<AttributeInstance*> attributes = living->attributes().syncableAttributes();
        if (!attributes.empty()) {
            Packet& p = out.emplace_back(pk::UPDATE_ATTRIBUTES);
            writeUpdateAttributes(p, entity_.id(), attributes);
        }
        auto slots = living->visibleEquipment();
        if (!slots.empty()) {
            Packet& p = out.emplace_back(pk::SET_EQUIPMENT);
            p.writeVarInt(entity_.id());
            for (size_t i = 0; i < slots.size(); i++) {
                int slot = static_cast<int>(slots[i].first);
                p.writeByte(static_cast<uint8_t>(i + 1 < slots.size() ? (slot | 0x80) : slot));
                slots[i].second.write(p);
            }
        }
    }
    // TODO: passengers and leashes, with those entities.
    return out;
}

void ServerEntity::sendDirtyEntityData() {
    std::vector<SynchedEntityData::DataValue> packed = entity_.entityData.packDirty();
    if (!packed.empty()) {
        trackedDataValues_ = entity_.entityData.nonDefaultValues();
        Packet data(pk::SET_ENTITY_DATA);
        data.writeVarInt(entity_.id());
        SynchedEntityData::writeValues(data, packed);
        synchronizer_.sendToTrackingPlayersAndSelf(data);
    }
    if (auto* living = dynamic_cast<LivingEntity*>(&entity_)) {
        std::vector<AttributeInstance*>& attributes = living->attributes().attributesToSync();
        if (!attributes.empty()) {
            Packet p(pk::UPDATE_ATTRIBUTES);
            writeUpdateAttributes(p, entity_.id(), attributes);
            synchronizer_.sendToTrackingPlayersAndSelf(p);
        }
        attributes.clear();
    }
}

} // namespace mc
