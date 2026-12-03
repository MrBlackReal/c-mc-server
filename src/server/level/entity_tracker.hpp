#pragma once

#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

#include "server/level/server_entity.hpp"

namespace mc {

class Entity;
class MinecraftServer;
class ServerPlayer;

// The entity side of net.minecraft.server.level.ChunkMap: a TrackedEntity (with its ServerEntity)
// per entity, and which players see it.
//
// TODO: players are tracked separately (PlayerList) until ServerPlayer is an Entity.
class EntityTracker {
public:
    explicit EntityTracker(MinecraftServer& server) : server_(server) {}

    // ChunkMap.addEntity / removeEntity (the entity is still alive during removeEntity).
    void addEntity(Entity& entity);
    void removeEntity(Entity& entity);
    // ChunkMap.addEntity / removeEntity for a player: pair what it can see, forget it everywhere.
    void addPlayer(ServerPlayer& player);
    void removePlayer(ServerPlayer& player);
    // ChunkMap.move: the player moved; every entity checks again whether it sees it.
    void move(ServerPlayer& player);
    // ChunkMap.tick: entities that changed section look for players again, and send their changes.
    void tick();

    // ChunkMap.broadcast: to the players tracking `entity`.
    void broadcast(const Entity& entity, const Packet& packet);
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
        void sendToTrackingPlayersAndSelf(const Packet& packet) override { sendToTrackingPlayers(packet); } // (players aren't tracked here yet)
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
    std::unordered_map<const ServerPlayer*, SectionPos> playerSections_; // ServerPlayer.lastSectionPos
};

} // namespace mc
