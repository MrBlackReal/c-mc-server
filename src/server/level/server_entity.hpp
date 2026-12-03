#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "network/connection.hpp"
#include "world/entity/synched_entity_data.hpp"
#include "world/phys/vec3.hpp"

namespace mc {

class Entity;
class ServerPlayer;

// PositionStep / PositionPath: where an entity was, tick by tick, since the last update. Linear
// (just the end position) unless the entity records steps (SteppedInterpolationTracker).
struct PositionStep {
    Vec3 position;
    int tickOffset = 0;
};
struct PositionPath {
    Vec3 end;
    std::vector<PositionStep> steps; // empty: Linear
    static PositionPath linear(Vec3 pos) { return {pos, {}}; }
    // PositionPath.STREAM_CODEC
    void write(ByteWriter& out) const;
};

// Port of net.minecraft.network.protocol.game.VecDeltaCodec: positions relative to the last one
// sent, in 1/4096 blocks.
class VecDeltaCodec {
public:
    static int64_t encode(double v);
    static double decode(int64_t v) { return static_cast<double>(v) / 4096.0; }
    static double encodingPrecisionLoss(double v) { return decode(encode(v)) - v; }
    static bool isDeltaTooBig(int64_t xa, int64_t ya, int64_t za);

    // VecDelta: Linear (one step, ticks unused) or Stepped.
    struct DeltaStep {
        int16_t xa, ya, za;
        int ticks;
    };
    struct VecDelta {
        std::vector<DeltaStep> steps;
        bool stepped = false;
        bool hasDeltaX() const;
        bool hasDeltaZ() const;
        int stepCount() const { return stepped ? static_cast<int>(steps.size()) : 0; }
        void write(ByteWriter& out) const;
    };
    std::optional<VecDelta> tryEncode(const PositionPath& path) const;
    std::optional<VecDelta> tryEncode(Vec3 pos) const;

    Vec3 delta(Vec3 pos) const { return pos - base_; }
    void setBase(Vec3 base) { base_ = base; }
    Vec3 base() const { return base_; }

private:
    Vec3 base_;
};

// Port of SteppedInterpolationTracker (LivingEntity's): records where the entity was each time
// it asked for a position step (Entity.syncPosition), so clients replay the path.
class SteppedInterpolationTracker {
public:
    void applyPredictedMovement(Vec3 delta) { predictedDelta_ = predictedDelta_ + delta; }
    void updateTracking(Entity& entity, Vec3 trackingPos);
    PositionPath getPositionPath(Vec3 currentPosition);
    void clear();

private:
    void addStep(Vec3 pos);
    std::vector<PositionStep> trackedSteps_;
    int ticksSinceLastStep_ = -1;
    Vec3 predictedDelta_;
};

// Port of net.minecraft.server.level.ServerEntity: what the players tracking an entity are sent
// about it, and when (moves as deltas or full syncs, rotation, head, velocity, entity data).
class ServerEntity {
public:
    // ServerEntity.Synchronizer (the ChunkMap.TrackedEntity).
    struct Synchronizer {
        virtual ~Synchronizer() = default;
        virtual void sendToTrackingPlayers(const Packet& packet) = 0;
        virtual void sendToTrackingPlayersAndSelf(const Packet& packet) = 0;
    };

    // `updateInterval`: EntityType.updateInterval (INT32_MAX: UpdateInterval.NEVER).
    ServerEntity(Entity& entity, int updateInterval, bool trackDelta, Synchronizer& synchronizer);

    void sendChanges();
    void removePairing(ServerPlayer& player);
    void addPairing(ServerPlayer& player);
    // sendPairingData: the packets that create the entity on a client, in order.
    std::vector<Packet> pairingData();

    Vec3 positionBase() const { return positionCodec_.base(); }

private:
    bool periodic(int tick) const { return updateInterval_ != INT32_MAX && tick % updateInterval_ == 0; }      // UpdateInterval.test
    int nextInterval(int tick) const { return updateInterval_ == INT32_MAX ? 0 : tick / updateInterval_ * updateInterval_ + updateInterval_; }
    std::optional<Packet> createMovePacket(const PositionPath& position, int8_t yRotn, int8_t xRotn, bool shouldSendPosition, bool shouldSendRotation,
                                           bool& hasPosition, bool& hasRotation);
    bool isFullPrecisionEncodingRequired(Vec3 pos, const VecDeltaCodec::VecDelta& delta) const;
    Packet positionSync(const PositionPath& position) const; // ClientboundEntityPositionSyncPacket.of
    void sendDirtyEntityData();
    // The InterpolationTracker: stepped for entities that have one, otherwise NO_OP.
    void trackerUpdate(Vec3 pos);
    PositionPath trackerPath(Vec3 pos);
    void trackerClear();

    Entity& entity_;
    int updateInterval_;
    bool trackDelta_;
    Synchronizer& synchronizer_;
    std::optional<SteppedInterpolationTracker> stepped_;
    VecDeltaCodec positionCodec_;
    int8_t lastSentYRot_, lastSentXRot_, lastSentYHeadRot_;
    Vec3 lastSentMovement_;
    int tickCount_ = 0;
    int teleportDelay_ = 0;
    bool wasRiding_ = false;
    bool wasOnGround_;
    std::vector<SynchedEntityData::DataValue> trackedDataValues_;
};

} // namespace mc
