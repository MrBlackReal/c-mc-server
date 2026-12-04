#!/usr/bin/env python3
"""Melee and shields as two clients see them: Alice hits Bob with her fist, a sword (a sweep, a
crit), sprinting (a knockback hit), against a raised shield (blocked; an axe disables it for 5
seconds) and from behind it, with Fire Aspect and Sharpness against Thorns armor Bob put on by
right-clicking it, and with pvp off. Runs against vanilla too.

    test_combat.py HOST PORT
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(__file__))
from mcprobe import Reader, enc_varint  # noqa: E402
from test_building import REG, check, failures, read_item  # noqa: E402
from test_health import HealthClient  # noqa: E402

PARTICLE = {v["protocol_id"]: k.removeprefix("minecraft:") for k, v in REG["minecraft:particle_type"]["entries"].items()}


def lp_vec3(raw):
    # LpVec3.read
    low = raw.u8()
    if low == 0:
        return (0.0, 0.0, 0.0)
    mid, high = raw.u8(), raw.i32() & 0xFFFFFFFF
    buf, scale = high << 16 | mid << 8 | low, low & 3
    if low & 4:
        scale |= raw.varint() << 2
    unpack = lambda v: min(v & 32767, 32766) * 2.0 / 32766.0 - 1.0  # noqa: E731
    return tuple(round(unpack(buf >> k) * scale, 4) for k in (3, 18, 33))


class CombatClient(HealthClient):
    def _handle(self, n, r):
        raw = Reader(r.d)
        raw.i = r.i
        if n == "cooldown":
            self.log.append((n, (raw.str(), raw.varint())))
        elif n == "animate":
            self.log.append((n, (raw.varint(), raw.u8())))
        elif n == "swing_animation":
            self.log.append((n, (raw.varint(), raw.varint(), raw.varint(), raw.varint())))
        elif n == "set_entity_motion":
            eid = raw.varint()
            self.log.append((n, (eid, lp_vec3(raw))))
        elif n == "level_particles":
            self.log.append((n, PARTICLE.get(raw.varint())))
        elif n == "set_equipment":
            # (the whole list: HealthClient logs the first entry only)
            eid = raw.varint()
            while True:
                slot = raw.u8()
                self.log.append(("equipment", (eid, slot & 0x7F, read_item(raw))))
                if not slot & 0x80:
                    break
        elif n == "set_entity_data":
            eid = raw.varint()
            if raw.u8() == 0 and raw.varint() == 0:  # Entity.DATA_SHARED_FLAGS_ID (a byte) first
                self.log.append(("shared_flags", (eid, raw.u8())))
        super()._handle(n, r)

    def sounds(self):
        # (vanilla's superflat has slimes; their sounds don't count)
        return [s for s in self.seen("sound") if s and not s.startswith("minecraft:entity.slime.")]


def main():
    host, port = sys.argv[1], int(sys.argv[2])
    alice = CombatClient(host, port, "Alice")
    bob = CombatClient(host, port, "Bob")
    clients = (alice, bob)

    def both(t):
        for c in clients:
            c.pump(t)

    both(1.5)
    A, B = alice.my_id, bob.my_id
    seq = [100]

    def place(c, x, y, z, yaw):
        c.command(f"tp {c.name} {x} {y} {z} {yaw} 0")
        both(0.3)
        c.send("move_player_pos_rot", struct.pack(">dddffB", x, y, z, yaw, 0.0, 1))
        both(0.2)

    def attack():
        alice.send("attack", enc_varint(B))

    def use(c, hand, yaw):
        seq[0] += 1
        c.send("use_item", enc_varint(hand) + enc_varint(seq[0]) + struct.pack(">ff", yaw, 0.0))

    def player_action(c, action):
        c.send("player_action", enc_varint(action) + struct.pack(">q", 0) + bytes([0]) + enc_varint(0))

    def clear_logs():
        for c in clients:
            c.log.clear()

    def heal_bob():
        alice.command("effect give Bob instant_health 1 3")
        both(1.0)

    def hurt_bob(c, kind="player_attack"):
        return (B, kind) in c.seen("damage_event")

    for c in clients:
        c.command(f"gamemode survival {c.name}")
        c.command(f"clear {c.name}")
        c.send("set_carried_item", struct.pack(">h", 0))
    alice.command("gamerule natural_health_regeneration false")
    place(alice, 0.5, -60, 0.5, 0.0)   # facing south, at Bob
    place(bob, 0.5, -60, 2.5, 180.0)   # facing north, at Alice
    both(1.5)  # (attack strength builds up)
    clear_logs()

    print("a punch at full strength: 1 damage, the strong attack sound, knockback")
    attack()
    both(0.6)
    check(hurt_bob(alice) and hurt_bob(bob), f"damage events: {bob.seen('damage_event')}")
    check(bob.healths() == [19.0], f"health: {bob.healths()}")
    check("minecraft:entity.player.attack.strong" in alice.sounds(), f"sounds: {alice.sounds()}")
    # (knockback: away from Alice, and up from the ground: min(0.4, -0.0784 / 2 + 0.4))
    motion = [m for e, m in bob.seen("set_entity_motion") if e == B]
    check(motion == [(0.0, 0.3608, 0.4)], f"Bob is told his knockback: {motion}")

    print("punching twice in a row: the second is too weak to get through the damage cooldown")
    clear_logs()
    attack()
    attack()
    both(0.5)
    sounds = alice.sounds()
    check(sounds.count("minecraft:entity.player.attack.nodamage") == 1 and len(alice.seen("damage_event")) == 1,
          f"one hit, one without damage: {sounds}")
    both(1.0)

    print("a sword on the ground: a sweep (sound and particle), 7 damage")
    alice.command("give Alice diamond_sword")
    both(1.5)
    clear_logs()
    before = bob.health[0]
    attack()
    both(0.6)
    sounds = alice.sounds()
    check("minecraft:entity.player.attack.sweep" in sounds and "minecraft:entity.player.attack.strong" not in sounds, f"sounds: {sounds}")
    check("sweep_attack" in alice.seen("level_particles") and "damage_indicator" in alice.seen("level_particles"),
          f"particles: {alice.seen('level_particles')}")
    check(bob.healths() == [before - 7], f"health: {before} -> {bob.healths()}")
    heal_bob()

    print("falling: a critical hit (1.5 times the damage, the crit animation)")
    alice.command("tp Alice 0.5 -58 0.5 0 0")
    alice.pump(0.3)
    clear_logs()
    before = bob.health[0]
    # A position every tick, as a falling client sends them (vanilla moves players on the server
    # too: a client that goes quiet falls there on its own), the hit on the way down.
    y, vy, ticks = -58.0, 0.0, 0
    while y > -60.0:
        vy = (vy - 0.08) * 0.98
        y = max(-60.0, y + vy)
        alice.send("move_player_pos", struct.pack(">dddB", 0.5, y, 0.5, 1 if y == -60.0 else 0))
        ticks += 1
        if ticks == 4:
            attack()
        alice.pump(0.05)
    both(0.6)
    check("minecraft:entity.player.attack.crit" in alice.sounds(), f"sounds: {alice.sounds()}")
    check((B, 1) in alice.seen("animate") and (B, 1) in bob.seen("animate"), f"animate: {alice.seen('animate')}")
    check(bob.healths() == [before - 10.5], f"health: {before} -> {bob.healths()}")
    heal_bob()

    print("sprinting: a knockback hit stops the sprint")
    clear_logs()
    alice.send("player_command", enc_varint(A) + enc_varint(1) + enc_varint(0))  # START_SPRINTING
    both(0.2)
    attack()
    both(0.6)
    check("minecraft:entity.player.attack.knockback" in alice.sounds(), f"sounds: {alice.sounds()}")
    flags = [f for e, f in bob.seen("shared_flags") if e == A]
    check(flags[-2:] == [8, 0], f"Alice's sprint flag on, then off: {flags}")
    heal_bob()
    place(alice, 0.5, -60, 0.5, 0.0)
    place(bob, 0.5, -60, 2.5, 180.0)

    print("a shield into the offhand (F): the equip sound")
    bob.command("give Bob shield")
    both(0.5)
    clear_logs()
    player_action(bob, 7)  # SWAP_ITEM_WITH_OFFHAND
    both(0.5)
    check("minecraft:item.armor.equip_generic" in alice.sounds() and "minecraft:item.armor.equip_generic" in bob.sounds(),
          f"sounds: {alice.sounds()}")

    print("a raised shield facing the hit blocks it (after its quarter-second delay)")
    use(bob, 1, 180.0)
    both(0.6)
    clear_logs()
    before = bob.health[0]
    attack()
    both(0.6)
    check("minecraft:item.shield.block" in alice.sounds() and not hurt_bob(alice), f"{alice.sounds()} {alice.seen('damage_event')}")
    check(bob.health[0] == before and not bob.healths(), f"health: {bob.healths()}")
    check("minecraft:entity.player.attack.nodamage" in alice.sounds(), "a blocked hit sounds like no damage")

    print("an axe disables it: a 5 second cooldown, the break sound, the shield lowered")
    alice.command("clear Alice")
    alice.command("give Alice diamond_axe")
    both(1.5)
    clear_logs()
    attack()
    both(0.6)
    check(bob.seen("cooldown") == [("minecraft:shield", 100)], f"cooldown: {bob.seen('cooldown')}")
    check("minecraft:item.shield.break" in alice.sounds(), f"sounds: {alice.sounds()}")
    check([f for e, f in alice.seen("living_flags") if e == B][-1:] == [2], f"lowered: {alice.seen('living_flags')}")
    check(not hurt_bob(alice), "still blocked")
    both(5.0)
    check(bob.seen("cooldown")[-1:] == [("minecraft:shield", 0)], f"cooldown over: {bob.seen('cooldown')}")

    print("a raised shield facing away doesn't block")
    place(bob, 0.5, -60, 2.5, 0.0)
    use(bob, 1, 0.0)
    both(0.6)
    clear_logs()
    attack()
    both(0.6)
    check(hurt_bob(alice) and "minecraft:item.shield.block" not in alice.sounds(), f"sounds: {alice.sounds()}")
    player_action(bob, 6)  # RELEASE_USE_ITEM
    both(0.3)
    heal_bob()

    print("armor put on by right-clicking it: the equip sound, others see it worn")
    bob.command("clear Bob")
    bob.command("give Bob diamond_chestplate[enchantments={thorns:10}]")
    both(0.5)
    clear_logs()
    use(bob, 0, 0.0)
    both(0.5)
    check("minecraft:item.armor.equip_diamond" in alice.sounds(), f"sounds: {alice.sounds()}")
    check((B, 4, ("minecraft:diamond_chestplate", 1)) in alice.seen("equipment") and (B, 0, None) in alice.seen("equipment"),
          f"Alice sees it worn, the hand empty: {alice.seen('equipment')}")
    check(any(e == B for e, *_ in alice.seen("swing_animation")), "the swing is seen")

    print("Fire Aspect and Sharpness against Thorns: set alight, the magic crit, hurt back")
    alice.command("clear Alice")
    alice.command("give Alice diamond_sword[enchantments={fire_aspect:1,sharpness:2}]")
    both(1.5)
    clear_logs()
    attack()
    both(0.6)
    check((B, 2) in alice.seen("animate"), f"magic crit: {alice.seen('animate')}")
    check((A, "thorns") in alice.seen("damage_event") and "minecraft:enchant.thorns.hit" in alice.sounds(),
          f"thorns: {alice.seen('damage_event')} {alice.sounds()}")
    check(any(e == B and f & 1 for e, f in alice.seen("shared_flags")), f"Bob burns: {alice.seen('shared_flags')}")
    both(2.0)
    check((B, "on_fire") in bob.seen("damage_event"), f"burning: {bob.seen('damage_event')}")
    alice.command("effect give Bob fire_resistance 10")
    heal_bob()

    print("pvp off: players can't hurt each other")
    alice.command("gamerule pvp false")
    both(1.5)
    clear_logs()
    attack()
    both(0.5)
    check(not hurt_bob(alice) and "minecraft:entity.player.attack.nodamage" in alice.sounds(), f"{alice.sounds()}")
    alice.command("gamerule pvp true")
    both(0.3)

    print()
    if failures:
        print(f"{len(failures)} check(s) failed")
        sys.exit(1)
    print("all combat checks passed")


if __name__ == "__main__":
    main()
