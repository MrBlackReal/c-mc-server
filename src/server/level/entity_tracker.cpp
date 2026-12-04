#include "server/level/entity_tracker.hpp"

#include <algorithm>
#include <cmath>

#include "server/level/server_level.hpp"
#include "server/level/server_player.hpp"
#include "server/minecraft_server.hpp"
#include "world/entity/entity.hpp"

namespace mc {

EntityTracker::SectionPos EntityTracker::SectionPos::of(double x, double y, double z) {
    return {static_cast<int>(std::floor(x)) >> 4, static_cast<int>(std::floor(y)) >> 4, static_cast<int>(std::floor(z)) >> 4};
}

std::vector<ServerPlayer*> EntityTracker::players() const { return server_.overworld().players(); }

// ---------------------------------------------------------------- TrackedEntity

EntityTracker::TrackedEntity::TrackedEntity(EntityTracker& tracker, Entity& entity, int range, int updateInterval, bool trackDelta)
    : tracker(tracker), entity(entity), serverEntity(entity, updateInterval, trackDelta, *this), range(range),
      lastSectionPos(SectionPos::of(entity.x, entity.y, entity.z)) {}

void EntityTracker::TrackedEntity::sendToTrackingPlayers(const Packet& packet) {
    for (ServerPlayer* p : seenBy) p->connection().send(packet);
}

void EntityTracker::TrackedEntity::sendToTrackingPlayersAndSelf(const Packet& packet) {
    sendToTrackingPlayers(packet);
    if (auto* player = dynamic_cast<ServerPlayer*>(&entity)) player->connection().send(packet);
}

void EntityTracker::TrackedEntity::broadcastRemoved() {
    for (ServerPlayer* p : seenBy) serverEntity.removePairing(*p);
}

void EntityTracker::TrackedEntity::removePlayer(ServerPlayer& player) {
    auto it = std::find(seenBy.begin(), seenBy.end(), &player);
    if (it == seenBy.end()) return;
    seenBy.erase(it);
    serverEntity.removePairing(player);
}

void EntityTracker::TrackedEntity::updatePlayer(ServerPlayer& player) {
    if (&player == &entity) return;
    int playerViewDistance = player.effectiveViewDistance(tracker.server_.properties().viewDistance); // ChunkMap.getPlayerViewDistance
    double visibleRange = std::min(effectiveRange(), playerViewDistance * 16);
    double dx = player.x - entity.x, dz = player.z - entity.z;
    bool visibleToPlayer = dx * dx + dz * dz <= visibleRange * visibleRange && entity.broadcastToPlayer(player) && player.hasChunk(entity.chunkPos());
    if (visibleToPlayer) {
        if (std::find(seenBy.begin(), seenBy.end(), &player) == seenBy.end()) {
            seenBy.push_back(&player);
            serverEntity.addPairing(player);
        }
    } else {
        removePlayer(player);
    }
}

void EntityTracker::TrackedEntity::updatePlayers(const std::vector<ServerPlayer*>& players) {
    for (ServerPlayer* p : players) updatePlayer(*p);
}

int EntityTracker::TrackedEntity::effectiveRange() const {
    // TODO: passengers' ranges (getIndirectPassengers), with riding. getScaledTrackingDistance:
    // entity-broadcast-range-percentage isn't a property here yet, so 100%.
    return range;
}

// ---------------------------------------------------------------- ChunkMap

void EntityTracker::addEntity(Entity& entity) {
    const gen::EntityTypeInfo& type = entity.entityType();
    int range = type.trackingRange * 16;
    if (range == 0 || entityMap_.contains(entity.id())) return;
    auto tracked = std::make_unique<TrackedEntity>(*this, entity, range, type.updateInterval, type.trackDeltas);
    TrackedEntity& t = *tracked;
    entityMap_.emplace(entity.id(), std::move(tracked));
    t.updatePlayers(players());
    if (auto* player = dynamic_cast<ServerPlayer*>(&entity))
        for (auto& [id, other] : entityMap_)
            if (&other->entity != player) other->updatePlayer(*player);
}

void EntityTracker::removeEntity(Entity& entity) {
    if (auto* player = dynamic_cast<ServerPlayer*>(&entity))
        for (auto& [id, t] : entityMap_) t->removePlayer(*player);
    auto it = entityMap_.find(entity.id());
    if (it == entityMap_.end()) return;
    it->second->broadcastRemoved();
    entityMap_.erase(it);
}

void EntityTracker::move(ServerPlayer& player) {
    std::vector<ServerPlayer*> all;
    for (auto& [id, t] : entityMap_) {
        if (&t->entity == &player) {
            if (all.empty()) all = players();
            t->updatePlayers(all);
        } else {
            t->updatePlayer(player);
        }
    }
}

void EntityTracker::tick() {
    std::vector<ServerPlayer*> all = players();
    std::vector<ServerPlayer*> movedPlayers;
    ServerLevel& level = server_.overworld();
    for (auto& [id, t] : entityMap_) {
        SectionPos newPos = SectionPos::of(t->entity.x, t->entity.y, t->entity.z);
        bool sectionPosChanged = !(t->lastSectionPos == newPos);
        if (sectionPosChanged) {
            t->updatePlayers(all);
            if (auto* player = dynamic_cast<ServerPlayer*>(&t->entity)) movedPlayers.push_back(player);
            t->lastSectionPos = newPos;
        }
        if (sectionPosChanged || t->entity.needsSync || level.inEntityTickingRange(t->entity.chunkPos())) t->serverEntity.sendChanges();
    }
    if (!movedPlayers.empty())
        for (auto& [id, t] : entityMap_) t->updatePlayers(movedPlayers);
}

void EntityTracker::sendToTrackingPlayers(const Entity& entity, const Packet& packet) {
    if (auto it = entityMap_.find(entity.id()); it != entityMap_.end()) it->second->sendToTrackingPlayers(packet);
}

void EntityTracker::sendToTrackingPlayersAndSelf(const Entity& entity, const Packet& packet) {
    if (auto it = entityMap_.find(entity.id()); it != entityMap_.end()) it->second->sendToTrackingPlayersAndSelf(packet);
}

bool EntityTracker::isSeenBy(const Entity& entity, const ServerPlayer& player) const {
    auto it = entityMap_.find(entity.id());
    return it != entityMap_.end() && std::find(it->second->seenBy.begin(), it->second->seenBy.end(), &player) != it->second->seenBy.end();
}

} // namespace mc
