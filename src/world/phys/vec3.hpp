#pragma once

#include <cmath>

namespace mc {

// The parts of net.minecraft.world.phys.Vec3 in use.
struct Vec3 {
    double x = 0, y = 0, z = 0;

    Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    bool operator==(const Vec3&) const = default;
    Vec3 scale(double f) const { return {x * f, y * f, z * f}; }
    double lengthSqr() const { return x * x + y * y + z * z; }
    double dot(const Vec3& o) const { return x * o.x + y * o.y + z * o.z; }
    double length() const { return std::sqrt(lengthSqr()); }
    Vec3 normalize() const {
        double d = length();
        return d < 1.0E-5 ? Vec3{0, 0, 0} : Vec3{x / d, y / d, z / d};
    }
    double horizontalDistanceSqr() const { return x * x + z * z; }
    double horizontalDistance() const { return std::sqrt(horizontalDistanceSqr()); }
    double distanceToSqr(const Vec3& o) const { return (*this - o).lengthSqr(); }
};

} // namespace mc
