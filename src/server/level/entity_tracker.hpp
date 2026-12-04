#pragma once

#include <map>
#include <memory>
#include <vector>

#include "server/level/server_entity.hpp"

namespace mc {

class Entity;
class MinecraftServer;
class ServerPlayer;

// The entity side of net.minecraft.server.level.ChunkMap: a TrackedEntity (with its ServerEntity)
// per entity, players included, and which players see it.
class EntityTracker {
public:
    explicit EntityTracker(MinecraftServer& server) : server_(server) {}

    // ChunkMap.addEntity / removeEntity (the entity is still alive during removeEntity). A player
    // also starts or stops seeing the other entities.
    void addEntity(Entity& entity);
    void removeEntity(Entity& entity);
    // ChunkMap.move: the player moved; every entity checks again whether it sees it.
    void move(ServerPlayer& player);
    // ChunkMap.tick: entities that changed section look for players again, and send their changes.
    void tick();

    // ChunkMap.sendToTrackingPlayers / sendToTrackingPlayersAndSelf: to the players tracking
    // `entity` (and to it, if it's a player).
    void sendToTrackingPlayers(const Entity& entity, const Packet& packet);
    void sendToTrackingPlayersAndSelf(const Entity& entity, const Packet& packet);
    bool isSeenBy(const Entity& entity, const ServerPlayer& player) const;

private:
    struct SectionPos {
        int x, y, z;
        bool operator==(const SectionPos&) const = default;
        static SectionPos of(double x, double y, double z);
    };
    // ChunkMap.TrackedEntity
    struct TrackedEntity : ServerEntity::Synchronizer {
        TrackedEntity(EntityTracker& tracker, Entity& entity, int range, int updateInterval, bool trackDelta);
        void sendToTrackingPlayers(const Packet& packet) override;
        void sendToTrackingPlayersAndSelf(const Packet& packet) override;
        void broadcastRemoved();
        void removePlayer(ServerPlayer& player);
        void updatePlayer(ServerPlayer& player);
        void updatePlayers(const std::vector<ServerPlayer*>& players);
        int effectiveRange() const;

        EntityTracker& tracker;
        Entity& entity;
        ServerEntity serverEntity;
        int range; // blocks
        SectionPos lastSectionPos;
        std::vector<ServerPlayer*> seenBy; // (in pairing order)
    };

    std::vector<ServerPlayer*> players() const;

    MinecraftServer& server_;
    std::map<int, std::unique_ptr<TrackedEntity>> entityMap_; // by entity id
};

} // namespace mc
