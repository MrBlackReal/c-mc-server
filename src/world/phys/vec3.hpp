#pragma once

namespace mc {

// The parts of net.minecraft.world.phys.Vec3 in use.
struct Vec3 {
    double x = 0, y = 0, z = 0;

    Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    bool operator==(const Vec3&) const = default;
    double lengthSqr() const { return x * x + y * y + z * z; }
    double distanceToSqr(const Vec3& o) const { return (*this - o).lengthSqr(); }
};

} // namespace mc
