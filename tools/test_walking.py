#!/usr/bin/env python3
"""What the server makes of a player walking, as another client sees it: footsteps (the server plays
them for the others), the wool and stone of a carpet over stone, and freezing in powder snow (the
frost builds up to 140 ticks, then hurts every 40; out of it, it thaws 2 a tick). Runs against
vanilla too.

    test_walking.py HOST PORT
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(__file__))
from mcprobe import Reader  # noqa: E402
from test_building import check, failures  # noqa: E402
from test_health import HealthClient  # noqa: E402


class WalkClient(HealthClient):
    def _handle(self, n, r):
        if n == "set_entity_data":
            raw = Reader(r.d)
            raw.i = r.i
            eid = raw.varint()
            while True:  # (the simple serializers only: byte, varint, float, boolean)
                index = raw.u8()
                if index == 0xFF:
                    break
                kind = raw.varint()
                if kind == 0:
                    value = raw.u8()
                elif kind == 1:
                    value = raw.varint()
                elif kind == 3:
                    value = raw.f32()
                elif kind == 8:
                    value = raw.u8() != 0
                else:
                    break
                if index == 7:  # Entity.DATA_TICKS_FROZEN
                    self.log.append(("ticks_frozen", (eid, value)))
        super()._handle(n, r)

    def sounds(self):
        # (vanilla's superflat has slimes; their sounds don't count)
        return [s for s in self.seen("sound") if s and not s.startswith("minecraft:entity.slime.")]


def main():
    host, port = sys.argv[1], int(sys.argv[2])
    alice = WalkClient(host, port, "Alice")
    bob = WalkClient(host, port, "Bob")
    clients = (alice, bob)

    def both(t):
        for c in clients:
            c.pump(t)

    both(1.5)
    A = alice.my_id
    for c in clients:
        c.command(f"gamemode survival {c.name}")
    alice.command("gamerule natural_health_regeneration false")

    def place(c, x, y, z):
        c.command(f"tp {c.name} {x} {y} {z} 0 0")
        both(0.3)
        c.send("move_player_pos", struct.pack(">dddB", x, y, z, 1))
        both(0.2)

    def walk(c, x, y, z0, z1, ticks):
        # a position per tick, on the ground, from z0 to z1
        for i in range(1, ticks + 1):
            c.send("move_player_pos", struct.pack(">dddB", x, y, z0 + (z1 - z0) * i / ticks, 1))
            c.pump(0.05)

    def clear_logs():
        for c in clients:
            c.log.clear()

    print("walking on grass: the others hear the steps, the walker doesn't (its client plays them)")
    place(alice, 0.5, -60, 0.5)
    place(bob, 3.5, -60, 0.5)
    clear_logs()
    walk(alice, 0.5, -60, 0.5, 6.5, 30)
    both(0.5)
    steps = [s for s in bob.sounds() if s == "minecraft:block.grass.step"]
    check(len(steps) == 3, f"Bob hears 3 steps (one each 1/0.6 blocks): {bob.sounds()}")
    check("minecraft:block.grass.step" not in alice.sounds(), f"Alice hears none: {alice.sounds()}")

    print("a carpet over stone: wool, and the stone muffled under it")
    alice.command("fill 10 -61 0 10 -61 8 stone")
    alice.command("fill 10 -60 0 10 -60 8 white_carpet")
    both(0.5)
    place(alice, 10.5, -59.9375, 0.5)
    clear_logs()
    walk(alice, 10.5, -59.9375, 0.5, 6.5, 30)
    both(0.5)
    sounds = bob.sounds()
    wool, stone = sounds.count("minecraft:block.wool.step"), sounds.count("minecraft:block.stone.step")
    check(wool >= 3 and wool == stone and set(sounds) == {"minecraft:block.wool.step", "minecraft:block.stone.step"},
          f"wool and stone, in pairs: {sounds}")

    print("standing in powder snow: frost builds up to 140 ticks, then hurts every 40")
    alice.command("fill 20 -60 0 20 -59 0 powder_snow")
    both(0.5)
    place(alice, 20.5, -60, 0.5)
    clear_logs()
    for _ in range(9 * 20):  # stand still, a position a tick, like a client
        alice.send("move_player_pos", struct.pack(">dddB", 20.5, -60, 0.5, 1))
        alice.pump(0.025)
        bob.pump(0.025)
    frozen = [v for e, v in bob.seen("ticks_frozen") if e == A]
    check(frozen and max(frozen) == 140, f"frost up to 140: {frozen[:3]}...{frozen[-3:]}")
    check(all(b - a == 1 for a, b in zip(frozen, frozen[1:])), f"one a tick: {frozen[:3]}...")
    freezes = alice.seen("damage_event", lambda i: i == (A, "freeze"))
    check(len(freezes) >= 1, f"freezing hurts (every 40 ticks once frozen): {len(freezes)}")
    print("out of it: thawing 2 a tick")
    clear_logs()
    place(alice, 22.5, -60, 0.5)
    for _ in range(5 * 20):
        alice.send("move_player_pos", struct.pack(">dddB", 22.5, -60, 0.5, 1))
        alice.pump(0.025)
        bob.pump(0.025)
    frozen = [v for e, v in bob.seen("ticks_frozen") if e == A]
    check(frozen and frozen[-1] == 0 and all(a - b == 2 for a, b in zip(frozen, frozen[1:])), f"thawed: {frozen[:3]}...{frozen[-3:]}")

    print()
    if failures:
        print(f"{len(failures)} check(s) failed")
        sys.exit(1)
    print("all walking checks passed")


if __name__ == "__main__":
    main()
