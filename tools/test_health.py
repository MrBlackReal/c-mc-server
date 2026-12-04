#!/usr/bin/env python3
"""Health, damage and death as two clients see them: fall damage, /damage, cactus and magma,
/kill and a fatal fall with their death messages, respawning, food and effects, eating and
drinking (with /give), a totem of undying, and the join and leave messages. Runs against vanilla
too.

    test_health.py HOST PORT
"""
import json
import os
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(__file__))
from mcprobe import Reader, enc_varint  # noqa: E402
from test_building import DATA, REG, SOUND_NAME, Client, check, failures, read_item  # noqa: E402

# Damage types by their synced registry id (the client gets the registry in this order).
DAMAGE_TYPES = list(json.load(open(os.path.join(DATA, "registry_elements.json")))["minecraft:damage_type"])


EFFECT_NAME = {v["protocol_id"]: k.removeprefix("minecraft:") for k, v in REG["minecraft:mob_effect"]["entries"].items()}


def damage_type(i):
    return DAMAGE_TYPES[i].removeprefix("minecraft:") if 0 <= i < len(DAMAGE_TYPES) else i


# After /damage 5 from full health and food: what vanilla sends over the next 11 seconds.
REGENERATION = [
    (15.0, 20, 5.0), (15.833, 20, 5.0), (16.5, 20, 4.0), (17.0, 20, 3.0), (17.5, 20, 3.0), (17.833, 20, 2.0),
    (18.0, 20, 1.0), (18.167, 20, 1.0), (18.333, 20, 1.0), (18.5, 20, 1.0), (18.5, 20, 0.0),  # every 10 ticks
    (19.5, 20, 0.0), (19.5, 19, 0.0),                                                           # 80 ticks later
]


def unwrap(arg):
    # A mixed NBT list wraps its non-compound elements as {"": value} (ListTag).
    return arg[""] if isinstance(arg, dict) and list(arg) == [""] else arg


class HealthClient(Client):
    def __init__(self, *a):
        self.log = []        # (packet name, info), in arrival order
        self.health = None   # (health, food, saturation) from the last set_health
        self.my_id = None
        self.visible = set()  # the entities this client has been sent and not told to remove
        super().__init__(*a)

    def _handle(self, n, r):
        raw = Reader(r.d)
        raw.i = r.i
        if n == "login":
            self.my_id = raw.i32()
        elif n == "set_health":
            self.health = (round(raw.f32(), 3), raw.varint(), round(raw.f32(), 3))
            self.log.append((n, self.health))
        elif n == "damage_event":
            self.log.append((n, (raw.varint(), damage_type(raw.varint()))))
        elif n == "entity_event":
            self.log.append((n, (raw.i32(), raw.u8())))
        elif n == "player_combat_kill":
            raw.varint()
            self.log.append((n, raw.nbt()))
        elif n == "system_chat":
            self.log.append((n, raw.nbt()))
        elif n == "remove_entities":
            ids = [raw.varint() for _ in range(raw.varint())]
            self.visible.difference_update(ids)
            self.log.append((n, ids))
        elif n == "add_entity":
            eid = raw.varint()
            self.visible.add(eid)
            self.log.append((n, eid))
        elif n == "update_mob_effect":
            eid, effect, amplifier, duration = raw.varint(), raw.varint(), raw.varint(), raw.varint()
            self.log.append((n, (eid, EFFECT_NAME[effect], amplifier, duration)))
        elif n == "remove_mob_effect":
            eid = raw.varint()
            self.log.append((n, (eid, EFFECT_NAME[raw.varint()])))
        elif n == "set_entity_data":
            eid = raw.varint()
            if raw.u8() == 8 and raw.varint() == 0:  # DATA_LIVING_ENTITY_FLAGS (a byte) first
                self.log.append(("living_flags", (eid, raw.u8())))
        elif n == "container_set_slot":
            raw.varint(), raw.varint()
            slot = raw.i16()
            self.log.append((n, (slot, read_item(raw))))
        elif n == "set_equipment":
            eid, slot = raw.varint(), raw.u8()
            self.log.append((n, (eid, slot & 0x7F, read_item(raw))))
        elif n == "sound":
            self.log.append((n, SOUND_NAME.get(raw.varint() - 1)))
        elif n in ("respawn", "player_info_remove"):
            self.log.append((n, None))
            if n == "respawn":
                self.visible.clear()  # (a new level on the client)
                # A client says player_loaded once the level is in again (until then, or the
                # 60 tick timeout, ServerPlayer.isInvulnerableTo spares it): the next
                # player_position does it, as on joining.
                self.pos = None
        super()._handle(n, r)

    def seen(self, name, pred=lambda i: True):
        return [i for n, i in self.log if n == name and pred(i)]

    def chats(self, key):
        return [t for t in self.seen("system_chat") if isinstance(t, dict) and t.get("translate") == key]

    def healths(self):
        return [h[0] for h in self.seen("set_health")]

    def fall(self, height):
        # Client-side movement from `height` blocks up to the ground: a position per tick.
        x, ground, z = self.pos
        self.command(f"tp {x} {ground + height} {z}")
        self.pump(0.5)
        vy, y = 0.0, ground + height
        while y > ground:
            vy = (vy - 0.08) * 0.98
            y = max(ground, y + vy)
            self.send("move_player_pos", struct.pack(">dddB", x, y, z, 1 if y == ground else 0))
            self.pump(0.05)


def fatal_fall(client, message):
    # Falls 25 blocks (22 damage), checks the death message, respawns.
    # CombatTracker.getMostSignificantFall: the entry before the fall, if any, is what knocked her off.
    client.log.clear()
    client.fall(25)
    client.pump(1.0)
    killed = client.seen("player_combat_kill")
    check([k.get("translate") for k in killed] == [message], f"death message: {[k.get('translate') for k in killed]}")
    client.send("client_command", enc_varint(0))  # PERFORM_RESPAWN
    client.pump(1.0, until=lambda: client.health and client.health[0] == 20.0)


def eating(alice, bob, both):
    seq = [2000]

    def use(hand=0):
        seq[0] += 1
        alice.send("use_item", enc_varint(hand) + enc_varint(seq[0]) + struct.pack(">ff", 0.0, 0.0))

    def release():
        alice.send("player_action", enc_varint(6) + struct.pack(">q", 0) + bytes([0]) + enc_varint(0))

    def step(setup, act, seconds):
        for cmd in setup:
            alice.command(cmd)
        both(0.5)
        for c in (alice, bob):
            c.log.clear()
        act()
        end = time.time() + seconds
        while time.time() < end:
            both(0.1)

    me = alice.my_id
    alice.send("set_carried_item", struct.pack(">h", 0))
    print("/give: the feedback names the item with its rarity colour and an item hover")
    step(["clear Alice"], lambda: alice.command("give Alice apple 3"), 0.5)
    gave = alice.chats("commands.give.success.single")
    item = gave and gave[0]["with"][1]
    # (the name is the prototype's, a single apple: no count in the hover)
    check(item and item.get("translate") == "chat.square_brackets" and item.get("color") == "white"
          and item.get("hover_event") == {"action": "show_item", "id": "minecraft:apple"}, f"give: {gave}")
    check(("container_set_slot", (36, ("minecraft:apple", 3))) in alice.log, f"slots: {alice.seen('container_set_slot')}")
    check("minecraft:entity.item.pickup" in bob.seen("sound"), f"Bob hears the pickup: {bob.seen('sound')}")

    print("full and not creative: an apple can't be eaten")
    step(["gamemode survival Alice"], use, 2.0)
    check(not alice.seen("living_flags") and not alice.seen("entity_event"), f"ate anyway: {alice.log}")

    print("hungry: eating takes 32 ticks, the others hear it, food and saturation go up")
    alice.command("effect give Alice hunger 2 255")
    both(3.0)
    alice.command("effect clear Alice")
    both(0.5)
    before = alice.health
    check(before[1] < 16, f"hungry: {before}")
    step([], use, 2.5)
    check(alice.seen("living_flags") == [(me, 1), (me, 0)], f"using flags: {alice.seen('living_flags')}")
    check((me, 9) in alice.seen("entity_event") and (me, 9) not in bob.seen("entity_event"), "the eater is told it's done")
    food, saturation = before[1] + 4, min(before[2] + 2.4, before[1] + 4)  # apple: 4 nutrition, 0.3 modifier
    check(alice.health[1:] == (food, round(saturation, 3)), f"ate: {before} -> {alice.health}")
    check(alice.seen("container_set_slot") == [(36, ("minecraft:apple", 2))], f"slots: {alice.seen('container_set_slot')}")
    sounds = bob.seen("sound")
    check(sounds.count("minecraft:entity.generic.eat") == 8 and sounds[-1] == "minecraft:entity.player.burp",
          f"Bob hears 6 bites, the last bite, the swallow and a burp: {sounds}")
    check(alice.seen("sound") == ["minecraft:entity.generic.eat", "minecraft:entity.player.burp"], f"Alice: {alice.seen('sound')}")
    check(bob.seen("set_equipment") == [(me, 0, ("minecraft:apple", 3)), (me, 0, ("minecraft:apple", 2))],
          f"Bob's view of her hand (on starting, and after): {bob.seen('set_equipment')}")

    print("letting go early eats nothing")
    def use_then_release():
        use()
        both(0.4)
        release()
    step([], use_then_release, 1.5)
    check(bob.seen("living_flags") == [(me, 1), (me, 0)] and not alice.seen("entity_event"), f"{bob.seen('living_flags')}")
    check(not alice.seen("container_set_slot"), f"slots: {alice.seen('container_set_slot')}")

    print("a potion of poison: the effect, then an empty bottle")
    step(["clear Alice", 'give Alice potion[potion_contents={potion:"minecraft:poison"}]'], use, 2.5)
    check((me, "poison", 0, 900) in alice.seen("update_mob_effect"), f"effects: {alice.seen('update_mob_effect')}")
    check(alice.seen("container_set_slot")[:1] == [(36, ("minecraft:glass_bottle", 1))], f"slots: {alice.seen('container_set_slot')}")

    print("milk clears it; the bucket stays")
    step(["clear Alice", "give Alice milk_bucket"], use, 2.5)
    check(alice.seen("remove_mob_effect") == [(me, "poison")], f"removed: {alice.seen('remove_mob_effect')}")
    check(alice.seen("container_set_slot") == [(36, ("minecraft:bucket", 1))], f"slots: {alice.seen('container_set_slot')}")

    print("a stack of stews: one eaten, the bowl goes elsewhere")
    step(["clear Alice", "give Alice mushroom_stew[max_stack_size=4] 2"], use, 2.5)
    check(alice.seen("container_set_slot") == [(36, ("minecraft:mushroom_stew", 1)), (37, ("minecraft:bowl", 1))],
          f"slots: {alice.seen('container_set_slot')}")

    print("a totem of undying in the offhand: 1 health, its effects, and it's gone")
    step(["clear Alice", "give Alice totem_of_undying"],
         lambda: (alice.send("player_action", enc_varint(7) + struct.pack(">q", 0) + bytes([0]) + enc_varint(0)), both(0.5),
                  alice.command("damage Alice 100")), 1.5)
    effects = [e[1:] for e in alice.seen("update_mob_effect")]
    check(effects == [("regeneration", 1, 900), ("absorption", 1, 100), ("fire_resistance", 0, 800)], f"effects: {effects}")
    check((me, 35) in alice.seen("entity_event") and (me, 35) in bob.seen("entity_event"), "the totem animation")
    # 1 health, and Regeneration II heals at once (900 ticks left: a multiple of 25)
    check(alice.healths()[:1] == [2.0], f"health: {alice.healths()}")
    check(not alice.seen("player_combat_kill"), "she lives")
    check(bob.seen("set_equipment")[-1:] == [(me, 1, None)], f"the totem is gone: {bob.seen('set_equipment')}")
    alice.command("effect clear Alice")
    alice.command("clear Alice")
    both(0.5)


def main():
    host, port = sys.argv[1], int(sys.argv[2])
    alice = HealthClient(host, port, "Alice")
    bob = HealthClient(host, port, "Bob")
    both = lambda t: [c.pump(t) for c in (alice, bob)]
    both(1.5)
    alice.command("gamerule natural_health_regeneration false")  # (health only changes by damage)
    both(0.5)

    print("joining: the message names the player with their display name")
    joined = [unwrap(j["with"][0]) for j in alice.chats("multiplayer.player.joined")]
    bobs = [n for n in joined if isinstance(n, dict) and n.get("insertion") == "Bob"]
    check(bobs and bobs[0].get("text") == "Bob" and bobs[0].get("click_event", {}).get("command") == "/tell Bob ",
          f"Bob joined: {joined}")
    check(alice.health == (20.0, 20, 5.0), f"full health: {alice.health}")

    print("a 10 block fall takes 7 health")
    for c in (alice, bob):
        c.log.clear()
    alice.fall(10)
    both(1.0)
    check(alice.seen("damage_event") == [(alice.my_id, "fall")], f"Alice's damage events: {alice.seen('damage_event')}")
    check(bob.seen("damage_event") == [(alice.my_id, "fall")], f"Bob's: {bob.seen('damage_event')}")
    check(alice.healths() == [13.0], f"health: {alice.healths()}")

    print("/damage takes what it says; the amount is a float argument")
    alice.log.clear()
    before = alice.health[0]
    alice.command("damage Alice 5")
    both(1.0)
    check(alice.healths() == [before - 5], f"health {before} -> {alice.healths()}")
    done = alice.chats("commands.damage.success")
    check(done and unwrap(done[0]["with"][0]) == 5.0 and isinstance(unwrap(done[0]["with"][0]), float), f"message: {done}")
    check(alice.seen("damage_event") == [(alice.my_id, "generic")], f"damage events: {alice.seen('damage_event')}")

    print("/kill: the death screen, the death message, the body removed")
    for c in (alice, bob):
        c.log.clear()
    alice.command("kill Alice")
    both(2.0)
    killed = alice.seen("player_combat_kill")
    check(killed and killed[0].get("translate") == "death.attack.genericKill", f"death screen: {killed}")
    check(alice.healths() == [0.0], f"health: {alice.healths()}")
    check(bob.chats("death.attack.genericKill"), "Bob reads the death message")
    check((alice.my_id, 3) in bob.seen("entity_event"), f"Bob sees her die: {bob.seen('entity_event')}")
    events = [(n, i) for n, i in bob.log if n in ("entity_event", "remove_entities")]
    poof = events.index(("entity_event", (alice.my_id, 60))) if ("entity_event", (alice.my_id, 60)) in events else None
    check(poof is not None and any(n == "remove_entities" and alice.my_id in i for n, i in events[poof:]),
          f"the body poofs, then goes: {events}")

    print("respawning: full health, back in Bob's view")
    for c in (alice, bob):
        c.log.clear()
    alice.send("client_command", enc_varint(0))  # PERFORM_RESPAWN
    both(2.0)
    check(alice.seen("respawn"), "respawn packet")
    check(alice.health is not None and alice.health[0] == 20.0, f"health: {alice.health}")
    check(alice.my_id in bob.seen("add_entity"), f"Bob sees her again (same id): {bob.seen('add_entity')}")

    print("a fatal fall: the fell-from-a-high-place message")
    fatal_fall(alice, "death.fell.accident.generic")

    print("cactus and magma hurt")
    x, y, z = (int(v // 1) for v in alice.pos)  # (where she respawned)
    bx = x + 3  # (a column beside where she stands)
    # (setup commands, then the state the column returns to)
    for setup, restore, dtype in (
        ([f"setblock {bx} {y - 1} {z} sand", f"setblock {bx} {y} {z} cactus"], [f"setblock {bx} {y} {z} air"], "cactus"),
        ([f"setblock {bx} {y - 1} {z} magma_block"], [], "hot_floor"),
    ):
        alice.log.clear()
        before = alice.health[0]
        for cmd in setup:
            alice.command(cmd)
        both(0.3)
        alice.command(f"tp {bx + 0.5} {y} {z + 0.5}")  # in the cactus, on the magma
        both(0.8)
        alice.command(f"tp {x + 0.5} {y} {z + 0.5}")
        for cmd in restore + [f"setblock {bx} {y - 1} {z} grass_block"]:
            alice.command(cmd)
        both(0.5)
        hurt = alice.seen("damage_event")
        check(hurt and all(d == (alice.my_id, dtype) for d in hurt), f"{dtype}: {hurt}")
        check(alice.health[0] == before - len(hurt), f"1 per hit: {before} -> {alice.health[0]} in {len(hurt)} hits")

    print("falling right after the magma: the fall message blames what hurt her before (death.fell.killer)")
    fatal_fall(alice, "death.fell.killer")

    print("food: saturation heals fast, then food slowly; healing costs exhaustion")
    alice.command("gamerule natural_health_regeneration true")
    both(0.5)
    alice.log.clear()
    alice.command("damage Alice 5")
    end = time.time() + 11  # the fast healing, then the first slow heal (and its food) at ~9 s; the next at ~13 s
    while time.time() < end:
        both(0.1)
    regen = alice.seen("set_health")
    check(regen == REGENERATION, f"health, food, saturation: {regen}")

    print("a hungry survival player eats a slice of cake")
    x, y, z = (int(v // 1) for v in alice.pos)
    alice.command(f"setblock {x + 2} {y} {z} cake")
    both(0.5)
    alice.log.clear()
    before = alice.health
    alice.use_item_on(x + 2, y, z, 1, 500, 0.5, 0.5, 0.5)  # (an empty hand)
    both(0.5)
    # FoodData.eat(2, 0.1): +2 food, +0.4 saturation. Full and saturated again, she heals in the same
    # tick (the regeneration timer has been counting towards the next slow heal): 0.4 / 6.
    ate = alice.seen("set_health")[:1]
    check(before[1] == 19 and ate == [(round(before[0] + 0.4 / 6, 3), 20, 0.4)], f"ate: {before} -> {ate}")
    alice.command(f"setblock {x + 2} {y} {z} air")
    alice.command("gamerule natural_health_regeneration false")
    both(0.3)

    print("effects: poison, regeneration, instant damage, absorption")
    def effect_step(*commands, seconds=1.0):
        alice.log.clear()
        for cmd in commands:
            alice.command(cmd)
        end = time.time() + seconds
        while time.time() < end:
            both(0.1)
        return [h[0] for h in alice.seen("set_health")], [d[1] for d in alice.seen("damage_event")]
    effect_step("effect give Alice instant_health 1 5")  # (4 << 5 = 128: back to full health)
    check(alice.health[0] == 20.0, f"healed: {alice.health}")
    for commands, seconds, expected in (
        (["effect give Alice poison 3 0"], 3.5, ([19.0, 18.0], ["magic", "magic"])),         # every 25 ticks
        (["effect give Alice regeneration 3 1"], 3.5, ([19.0, 20.0], [])),                    # every 25 ticks (50 >> 1)
        (["effect give Alice instant_damage"], 1.0, ([14.0], ["magic"])),                     # 6 << 0
        (["effect give Alice absorption 10 1", "damage Alice 5"], 1.0, ([], ["generic"])),   # 8 absorption takes it
        (["damage Alice 5"], 1.0, ([12.0], ["generic"])),                                     # 3 left of it
    ):
        got = effect_step(*commands, seconds=seconds)
        check(got == expected, f"{' ; '.join(commands)}: health {got[0]}, damage {got[1]}")
    alice.command("effect clear Alice")
    both(0.3)

    eating(alice, bob, both)

    print("leaving: the others read the message before the player is removed")
    for _ in range(20):  # (she pairs with Bob once her chunks are in again: ChunkMap.move)
        if bob.my_id in alice.visible:
            break
        both(0.25)
    check(bob.my_id in alice.visible, "after respawning Alice sees Bob again")
    alice.log.clear()
    bob_id = bob.my_id
    bob.c.s.close()
    alice.pump(1.5)
    order = [n for n, i in alice.log if n in ("system_chat", "player_info_remove", "remove_entities")
             and (n != "remove_entities" or bob_id in i) and (n != "system_chat" or i.get("translate") == "multiplayer.player.left")]
    check(order[:1] == ["system_chat"] and "player_info_remove" in order and "remove_entities" in order, f"order: {order}")
    left = alice.chats("multiplayer.player.left")
    check(left and unwrap(left[0]["with"][0]).get("insertion") == "Bob", f"left: {left}")

    print()
    if failures:
        print(f"{len(failures)} check(s) failed")
        sys.exit(1)
    print("all health checks passed")


if __name__ == "__main__":
    main()
