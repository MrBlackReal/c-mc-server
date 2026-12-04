// Port of ServerGamePacketListenerImpl (movement, chunks, chat, commands so far).
#include <algorithm>
#include <cmath>

#include "core/registries.hpp"
#include "generated/packet_ids.hpp"
#include "server/commands/commands.hpp"
#include "server/minecraft_server.hpp"
#include "server/network/listeners.hpp"
#include "util/log.hpp"
#include "world/inventory/workstation_menus.hpp"
#include "world/phys/aabb.hpp"

namespace mc {

namespace cb = packets::play_cb;
namespace sb = packets::play_sb;

ServerGamePacketListener::ServerGamePacketListener(MinecraftServer& server, Connection& conn, ServerPlayer& player)
    : ServerCommonPacketListener(server, conn, player.profile(), player.clientInfo),
      signedMessageDecoder_(player.profile().id, server.enforceSecureProfile()), player_(&player) {
    player.game = this;
}

void ServerGamePacketListener::sendKeepAlive(int64_t challenge) {
    Packet p(cb::KEEP_ALIVE);
    p.writeLong(challenge);
    conn_.send(p);
}

void ServerGamePacketListener::onClientInformation(const ClientInformation& info) { player_->updateOptions(info); }

void ServerGamePacketListener::tick() {
    ServerCommonPacketListener::tick();
    // ServerGamePacketListenerImpl.tickPlayer: movement bookkeeping and the floating kick.
    resetPosition();
    player_->doTick(); // tickPlayer
    // The server simulated the player's travel in doTick (velocity, collisions, landing); the
    // position stays where the client's packets put it (absSnapTo).
    player_->x = firstGoodX_, player_->y = firstGoodY_, player_->z = firstGoodZ_;
    listenerTicks_++;
    knownMovePacketCount_ = receivedMovePacketCount_;
    if (clientLoadedTimeoutTimer_ > 0) clientLoadedTimeoutTimer_--; // tickClientLoadTimeout
    if (clientIsFloating_ && !player_->isSleeping() && !player_->isDeadOrDying()) {
        if (++aboveGroundTickCount_ > 80) {
            log::warn("{} was kicked for floating too long!", player_->profile().name);
            conn_.disconnect(Component::translatable("multiplayer.disconnect.flying"));
            return;
        }
    } else {
        clientIsFloating_ = false;
        aboveGroundTickCount_ = 0;
    }
    player_->latencyMs = latencyMs_;
    if (player_->dropSpam > 0) player_->dropSpam--;
    tickDestroy();
    tickSleeping();
    // Runs after the level tick broadcast the block changes (players act between ticks), like vanilla, so the client
    // sees the authoritative states before it drops its predictions.
    if (player_->ackBlockChangesUpTo > -1) {
        Packet p(cb::BLOCK_CHANGED_ACK);
        p.writeVarInt(player_->ackBlockChangesUpTo);
        conn_.send(p);
        player_->ackBlockChangesUpTo = -1;
    }
}

void ServerGamePacketListener::teleport(double x, double y, double z, float yRot, float xRot, int relatives) {
    // PositionMoveRotation.calculateAbsolute (Relative: X 1, Y 2, Z 4, Y_ROT 8, X_ROT 16)
    player_->x = relatives & 1 ? player_->x + x : x;
    player_->y = relatives & 2 ? player_->y + y : y;
    player_->z = relatives & 4 ? player_->z + z : z;
    player_->yRot = relatives & 8 ? player_->yRot + yRot : yRot;
    player_->xRot = relatives & 16 ? player_->xRot + xRot : xRot;
    if (++teleportId_ == INT32_MAX) teleportId_ = 0;
    awaitingTeleport_ = teleportId_;
    awaitingTeleportTime_ = listenerTicks_;
    Packet p(cb::PLAYER_POSITION);
    p.writeVarInt(teleportId_);
    p.writeDouble(x);
    p.writeDouble(y);
    p.writeDouble(z);
    p.writeDouble(0); // delta movement
    p.writeDouble(0);
    p.writeDouble(0);
    p.writeFloat(yRot);
    p.writeFloat(xRot);
    p.writeInt(relatives);
    conn_.send(p);
}

void ServerGamePacketListener::sendAbilities() {
    // Abilities flags: invulnerable 1, flying 2, mayfly 4, instabuild 8.
    uint8_t flags = 0;
    switch (player_->gameMode) {
    case GameType::Creative: flags = 1 | 4 | 8; break;
    case GameType::Spectator: flags = 1 | 2 | 4; break;
    default: break;
    }
    Packet p(cb::PLAYER_ABILITIES);
    p.writeByte(flags);
    p.writeFloat(0.05f);
    p.writeFloat(0.1f);
    conn_.send(p);
}

bool ServerGamePacketListener::setGameMode(GameType mode) {
    if (player_->gameMode == mode) return false;
    player_->gameMode = mode;
    Packet event(cb::GAME_EVENT);
    event.writeByte(3); // CHANGE_GAME_MODE
    event.writeFloat(static_cast<float>(mode));
    conn_.send(event);
    sendAbilities();
    Packet info(cb::PLAYER_INFO_UPDATE);
    info.writeByte(1 << 2); // UPDATE_GAME_MODE
    info.writeVarInt(1);
    info.writeUUID(player_->profile().id);
    info.writeVarInt(static_cast<int>(mode));
    server_.playerList().broadcastAll(info);
    if (mode == GameType::Creative) player_->resetCurrentImpulseContext();
    return true;
}

void ServerGamePacketListener::sendSystemMessage(const Component& message) {
    Packet p(cb::SYSTEM_CHAT);
    nbt::writeNetwork(p, message.toNbt());
    p.writeBool(false);
    conn_.send(p);
}

void ServerGamePacketListener::setPlayer(ServerPlayer& player) {
    player_ = &player;
    player.game = this;
}

void ServerGamePacketListener::handleClientCommand(ByteReader& in) {
    // ServerGamePacketListenerImpl.handleClientCommand
    int action = in.readVarInt();
    if (action == 0) { // PERFORM_RESPAWN
        if (player_->health() > 0.0f) return;
        server_.playerList().respawn(*player_); // (replaces player_)
        resetPosition();
        restartClientLoadTimerAfterRespawn();
        if (server_.properties().hardcore) setGameMode(GameType::Spectator);
    }
    // TODO: REQUEST_STATS (statistics) and REQUEST_GAMERULE_VALUES.
}

void ServerGamePacketListener::resetPosition() {
    firstGoodX_ = lastGoodX_ = player_->x;
    firstGoodY_ = lastGoodY_ = player_->y;
    firstGoodZ_ = lastGoodZ_ = player_->z;
}

void ServerGamePacketListener::handleMove(ByteReader& in, bool hasPos, bool hasRot) {
    // ServerGamePacketListenerImpl.handleMovePlayer
    double x = player_->x, y = player_->y, z = player_->z;
    float yRot = player_->yRot, xRot = player_->xRot;
    if (hasPos) {
        x = in.readDouble();
        y = in.readDouble();
        z = in.readDouble();
    }
    if (hasRot) {
        yRot = in.readFloat();
        xRot = in.readFloat();
    }
    uint8_t flags = in.readUnsignedByte();
    if (std::isnan(x) || std::isnan(y) || std::isnan(z) || !std::isfinite(yRot) || !std::isfinite(xRot)) {
        conn_.disconnect(Component::translatable("multiplayer.disconnect.invalid_player_movement"));
        return;
    }
    if (hasPos) {
        // One position per client tick (ServerboundClientTickEndPacket resets this).
        if (receivedPositionThisTick_) {
            conn_.disconnect(Component::translatable("multiplayer.disconnect.invalid_player_movement"));
            return;
        }
        receivedPositionThisTick_ = true;
    }
    if (listenerTicks_ == 0) resetPosition();
    if (!hasClientLoaded()) return;
    auto wrap = [](float d) { // Mth.wrapDegrees
        float w = std::fmod(d, 360.0f);
        if (w >= 180.0f) w -= 360.0f;
        if (w < -180.0f) w += 360.0f;
        return w;
    };
    if (awaitingTeleport_ != 0) { // updateAwaitingTeleport: resend if the client doesn't confirm
        if (listenerTicks_ - awaitingTeleportTime_ > 20) {
            awaitingTeleportTime_ = listenerTicks_;
            teleport(player_->x, player_->y, player_->z, player_->yRot, player_->xRot);
        }
        player_->yRot = wrap(yRot);
        player_->xRot = std::clamp(wrap(xRot), -90.0f, 90.0f);
        return;
    }
    awaitingTeleportTime_ = listenerTicks_;
    handlePlayerPositionChange(x, y, z, yRot, xRot, flags & 1, flags & 2);
}

// A client that says it stands on air may have missed a block update: the blocks under the
// corners of its box are sent again, at most every 200 ticks.
void ServerGamePacketListener::forceSendPlayerSupportBlocks() {
    if (listenerTicks_ < lastSupportedBlocksSend_ + 200) return;
    lastSupportedBlocksSend_ = listenerTicks_;
    log::info("Player {} standing on air - force-sending blocks below", player_->profile().name);
    AABB box = player_->boundingBox();
    double justBelow = box.minY - static_cast<double>(1.0e-5f);
    std::vector<BlockPos> below;
    for (auto [x, z] : {std::pair{box.minX, box.minZ}, {box.maxX, box.minZ}, {box.minX, box.maxZ}, {box.maxX, box.maxZ}}) {
        BlockPos pos{static_cast<int>(std::floor(x)), static_cast<int>(std::floor(justBelow)), static_cast<int>(std::floor(z))}; // containing
        if (std::find(below.begin(), below.end(), pos) == below.end()) below.push_back(pos);
    }
    for (BlockPos pos : below) {
        sendBlockUpdate(pos);
        if (auto data = PlayerList::blockEntityUpdatePacket(player_->level(), pos)) conn_.send(*data);
    }
}

void ServerGamePacketListener::handlePlayerPositionChange(double tx, double ty, double tz, float yRot, float xRot, bool onGround,
                                                          bool horizontalCollision) {
    tx = std::clamp(tx, -3.0e7, 3.0e7);
    ty = std::clamp(ty, -2.0e7, 2.0e7);
    tz = std::clamp(tz, -3.0e7, 3.0e7);
    auto wrap = [](float d) {
        float w = std::fmod(d, 360.0f);
        if (w >= 180.0f) w -= 360.0f;
        if (w < -180.0f) w += 360.0f;
        return w;
    };
    float targetYRot = wrap(yRot), targetXRot = std::clamp(wrap(xRot), -90.0f, 90.0f);
    ServerLevel& level = player_->level();
    double startX = player_->x, startY = player_->y, startZ = player_->z;
    bool creative = player_->gameMode == GameType::Creative, spectator = player_->gameMode == GameType::Spectator;
    bool isFallFlying = player_->isFallFlying();

    // "moved too quickly": more than 100 blocks (squared) per move packet since the last tick.
    double xd = tx - firstGoodX_, yd = ty - firstGoodY_, zd = tz - firstGoodZ_;
    double movedDist = xd * xd + yd * yd + zd * zd;
    double expectedDist = player_->deltaMovement().lengthSqr();
    receivedMovePacketCount_++;
    int deltaPackets = receivedMovePacketCount_ - knownMovePacketCount_;
    if (deltaPackets > 5) deltaPackets = 1;
    // shouldCheckPlayerMovement (gliding: its own rule, and 300)
    const GameRules& rules = level.gameRules();
    bool checkMovement = rules.getBool(GameRules::PlayerMovementCheck) && (!isFallFlying || rules.getBool(GameRules::ElytraMovementCheck));
    if (checkMovement && movedDist - expectedDist > (isFallFlying ? 300.0 : 100.0) * deltaPackets) {
        log::warn("{} moved too quickly! {},{},{}", player_->profile().name, xd, yd, zd);
        teleport(player_->x, player_->y, player_->z, player_->yRot, player_->xRot);
        return;
    }

    // Replay the move on the server with collisions (Entity.move, stepping up to 0.6 blocks).
    AABB oldBox = player_->boundingBox();
    double dx = tx - lastGoodX_, dy = ty - lastGoodY_, dz = tz - lastGoodZ_;
    bool movedUpwards = dy > 0.0;
    if (player_->onGround && !onGround && movedUpwards) player_->jumpFromGround();
    bool standsOnSomething = player_->verticalCollisionBelow;
    if (onGround && !standsOnSomething) forceSendPlayerSupportBlocks();
    player_->move(level, MoverType::Player, {dx, dy, dz});
    xd = tx - player_->x;
    yd = 0.0; // vanilla: "if (yDist > -0.5 || yDist < 0.5) yDist = 0" - vertical error never counts
    zd = tz - player_->z;
    movedDist = xd * xd + yd * yd + zd * zd;
    bool fail = movedDist > 0.0625 && !player_->isSleeping() && !creative && !spectator && !player_->isInPostImpulseGraceTime();
    if (fail) log::warn("{} moved wrongly!", player_->profile().name);

    // Level.noCollision / isEntityCollidingWithAnythingNew
    auto noCollision = [&](const AABB& box) {
        for (const auto& b : level.collisionBoxes(box))
            if (b.intersects(box)) return false;
        return true;
    };
    auto collidingWithAnythingNew = [&] {
        AABB newBox = player_->boundingBox().move(tx - player_->x, ty - player_->y, tz - player_->z);
        AABB oldDeflated = collision::deflate(oldBox, 9.999999747378752E-6);
        AABB newDeflated = collision::deflate(newBox, 9.999999747378752E-6);
        for (const auto& b : level.collisionBoxes(newDeflated))
            if (b.intersects(newDeflated) && !b.intersects(oldDeflated)) return true;
        return false;
    };
    if (player_->noPhysics || player_->isSleeping() || ((!fail || !noCollision(oldBox)) && !collidingWithAnythingNew())) {
        player_->x = tx, player_->y = ty, player_->z = tz;
        player_->yRot = targetYRot, player_->xRot = targetXRot;
        // Floating in survival without flight: kicked after 80 ticks (see tick()).
        auto noBlocksAround = [&] {
            AABB box = player_->boundingBox().inflate(0.0625, 0.0625, 0.0625).expandTowards(0, -0.55, 0);
            for (int bx = static_cast<int>(std::floor(box.minX)); bx <= static_cast<int>(std::floor(box.maxX)); bx++)
                for (int by = static_cast<int>(std::floor(box.minY)); by <= static_cast<int>(std::floor(box.maxY)); by++)
                    for (int bz = static_cast<int>(std::floor(box.minZ)); bz <= static_cast<int>(std::floor(box.maxZ)); bz++)
                        if (!blocks::isAir(level.getBlockState(bx, by, bz))) return false;
            return true;
        };
        bool mayfly = creative || spectator;
        clientIsFloating_ = yd >= -0.03125 && !standsOnSomething && !spectator && !server_.properties().allowFlight && !mayfly &&
                            !player_->hasEffect(gen::mob_effect::LEVITATION) && noBlocksAround();
        server_.playerList().entityTracker().move(*player_); // ServerChunkCache.move
        double mx = player_->x - startX, my = player_->y - startY, mz = player_->z - startZ;
        player_->recordMovement({startX, startY, startZ});
        player_->setOnGroundWithMovement(level, onGround, horizontalCollision, Vec3{mx, my, mz});
        player_->doCheckFallDamage(level, mx, my, mz, onGround);
        player_->knownMovement = {mx, my, mz}; // handlePlayerKnownMovement
        receivedMovementThisTick_ = true;
        if (movedUpwards) player_->resetFallDistance();
        // (onClimbable is asked only when it gets that far: it remembers the climbable)
        bool landedInLiquid = my < 1.0E-5 && (player_->isInWater() || player_->isInLava()); // hasLandedInLiquid
        if (onGround || landedInLiquid || player_->onClimbable(level) || player_->isSpectator() || isFallFlying) // (TODO: || isAutoSpinAttack)
            player_->tryResetCurrentImpulseContext();
        player_->checkMovementStatistics(level, player_->x - startX, player_->y - startY, player_->z - startZ);
        lastGoodX_ = player_->x, lastGoodY_ = player_->y, lastGoodZ_ = player_->z;
    } else {
        teleport(startX, startY, startZ, targetYRot, targetXRot);
        player_->doCheckFallDamage(level, player_->x - startX, player_->y - startY, player_->z - startZ, onGround);
    }
}

void ServerGamePacketListener::handlePacket(int id, ByteReader& in) {
    if (handleCommon(id, in, sb::KEEP_ALIVE, sb::PONG, sb::CLIENT_INFORMATION, sb::CUSTOM_PAYLOAD)) return;

    switch (id) {
    case sb::ACCEPT_TELEPORTATION: {
        int tid = in.readVarInt();
        if (tid == awaitingTeleport_) { // handleAcceptTeleportPacket
            awaitingTeleport_ = 0;
            lastGoodX_ = player_->x, lastGoodY_ = player_->y, lastGoodZ_ = player_->z;
        }
        break;
    }
    case sb::MOVE_PLAYER_POS: handleMove(in, true, false); break;
    case sb::MOVE_PLAYER_POS_ROT: handleMove(in, true, true); break;
    case sb::MOVE_PLAYER_ROT: handleMove(in, false, true); break;
    case sb::MOVE_PLAYER_STATUS_ONLY: handleMove(in, false, false); break;
    case sb::CHUNK_BATCH_RECEIVED: player_->chunkSender().onBatchReceived(in.readFloat()); break;
    case sb::CHAT: handleChat(in); break;
    case sb::CHAT_COMMAND: {
        std::string command = in.readUtf();
        if (tryHandleChat(command, true)) handleCommand(command);
        break;
    }
    case sb::CHAT_COMMAND_SIGNED: handleSignedCommand(in); break;
    case sb::COMMAND_SUGGESTION: handleCommandSuggestion(in); break;
    case sb::CHAT_SESSION_UPDATE: handleChatSessionUpdate(in); break;
    case sb::CHAT_ACK: handleChatAck(in); break;
    case sb::PLAYER_LOADED:
        log::debug("{} finished loading terrain", player_->profile().name);
        clientLoadedTimeoutTimer_ = 0; // markClientLoaded
        break;
    case sb::CLIENT_COMMAND: handleClientCommand(in); break;
    case sb::CLIENT_TICK_END: // handleClientTickEnd
        if (!receivedMovementThisTick_) player_->knownMovement = {};
        receivedMovementThisTick_ = false;
        receivedPositionThisTick_ = false;
        break;
    case sb::PLAYER_ACTION: handlePlayerAction(in); break;
    case sb::USE_ITEM_ON: handleUseItemOn(in); break;
    case sb::SIGN_UPDATE: handleSignUpdate(in); break;
    case sb::USE_ITEM: handleUseItem(in); break;
    case sb::SET_CREATIVE_MODE_SLOT: handleSetCreativeModeSlot(in); break;
    case sb::SET_CARRIED_ITEM: handleSetCarriedItem(in); break;
    case sb::PICK_ITEM_FROM_BLOCK: handlePickItemFromBlock(in); break;
    case sb::CONTAINER_CLICK: handleContainerClick(in); break;
    case sb::CONTAINER_BUTTON_CLICK: { // handleContainerButtonClick
        int containerId = in.readVarInt();
        int buttonId = in.readVarInt();
        AbstractContainerMenu* menu = player_->containerMenu;
        if (menu && menu->containerId == containerId && player_->gameMode != GameType::Spectator && menu->stillValid(*player_) &&
            menu->clickMenuButton(*player_, buttonId))
            menu->broadcastChanges();
        break;
    }
    case sb::RENAME_ITEM: { // handleRenameItem
        std::string name = in.readUtf();
        if (auto* anvil = dynamic_cast<AnvilMenu*>(player_->containerMenu); anvil && anvil->stillValid(*player_)) anvil->setItemName(name);
        break;
    }
    case sb::SET_BEACON: { // handleSetBeaconPacket
        auto effect = [&]() -> std::optional<int> {
            if (!in.readBool()) return std::nullopt;
            return in.readVarInt();
        };
        std::optional<int> primary = effect(), secondary = effect();
        if (auto* beacon = dynamic_cast<BeaconMenu*>(player_->containerMenu); beacon && beacon->stillValid(*player_)) {
            if (!beacon->updateEffects(primary, secondary)) {
                log::warn("Player {} tried to set invalid beacon effects", player_->profile().name);
                conn_.disconnect(Component::translatable("multiplayer.disconnect.generic"));
            }
        }
        break;
    }
    case sb::CONTAINER_SLOT_STATE_CHANGED: { // handleContainerSlotStateChanged
        int slot = in.readVarInt();
        int containerId = in.readVarInt();
        bool enabled = in.readBool();
        if (player_->gameMode != GameType::Spectator && player_->containerMenu && player_->containerMenu->containerId == containerId)
            if (auto* crafter = dynamic_cast<CrafterMenu*>(player_->containerMenu)) crafter->setSlotState(slot, enabled);
        break;
    }
    case sb::BUNDLE_ITEM_SELECTED: { // handleBundleItemSelectedPacket
        int slot = in.readVarInt();
        int selected = in.readVarInt();
        if (player_->containerMenu) player_->containerMenu->setSelectedBundleItemIndex(slot, selected);
        break;
    }
    case sb::CONTAINER_CLOSE:
        in.readVarInt();             // (handleContainerClose closes whatever is open)
        player_->doCloseContainer();
        break;
    case sb::PLAYER_INPUT: { // handlePlayerInput
        bool shift = in.readUnsignedByte() & 0x20; // Input.FLAG_SHIFT
        if (hasClientLoaded()) player_->setShiftKeyDown(shift);
        break;
    }
    case sb::PLAYER_COMMAND: {
        in.readVarInt(); // entity id
        int action = in.readVarInt();
        in.readVarInt(); // data (a horse jump's strength)
        if (action == 0) { // STOP_SLEEPING: the "Leave Bed" button
            if (player_->isSleeping()) stopSleepInBed(false, true);
        } else if (action == 1) {
            player_->setSprinting(true); // START_SPRINTING
        } else if (action == 2) {
            player_->setSprinting(false);
        }
        break;
    }
    case sb::PLAYER_ABILITIES: {
        bool flying = in.readByte() & 2;
        player_->flying = flying && (player_->gameMode == GameType::Creative || player_->gameMode == GameType::Spectator); // mayfly
        break;
    }
    case sb::PUNCH: handlePunch(); break;
    case sb::ATTACK: handleAttack(in); break;
    case sb::INTERACT: handleInteract(in); break;
    default:
        // Unhandled gameplay packets are ignored for now, the way a lenient server would.
        log::debug("{}: unhandled play packet 0x{:02x}", player_->profile().name, id);
        break;
    }
}

void ServerGamePacketListener::onDisconnect(const Component& reason) {
    if (removed_) return;
    removed_ = true;
    log::info("{} lost connection: {}", player_->profile().name, reason.getString());
    // removePlayerFromWorld: the others are told before the player leaves the level
    server_.playerList().broadcastSystemMessage(
        Component::translatable("multiplayer.player.left", {player_->displayName()}).withColor("yellow"));
    server_.playerList().remove(*player_); // destroys player_
}

} // namespace mc
