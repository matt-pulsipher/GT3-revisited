#pragma once

// Minimal 3D math for the renderer: column-major 4x4 matrices (same layout
// as scene::Mesh::transform and GLSL/MSL uniforms), right-handed, Y up,
// clip-space depth 0..1 (SDL_GPU uses that on every backend), reversed: 1 at the near
// plane, 0 at the far plane (see perspective()).

#include <array>
#include <cmath>

namespace gt3r::render {

struct Vec3 {
    float x = 0, y = 0, z = 0;

    Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    Vec3 operator-() const { return {-x, -y, -z}; }
    bool operator==(const Vec3&) const = default;
};

inline float dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(const Vec3& a, const Vec3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline float length(const Vec3& v) { return std::sqrt(dot(v, v)); }
inline Vec3 normalize(const Vec3& v) {
    float l = length(v);
    return l > 0 ? v * (1.0f / l) : v;
}

// Column-major: m[col * 4 + row].
struct Mat4 {
    std::array<float, 16> m{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

    static Mat4 identity() { return {}; }
    static Mat4 from(const std::array<float, 16>& a) { return Mat4{a}; }
    float& at(int row, int col) { return m[col * 4 + row]; }
    float at(int row, int col) const { return m[col * 4 + row]; }
    bool operator==(const Mat4&) const = default;

    Mat4 operator*(const Mat4& o) const {
        Mat4 r;
        for (int c = 0; c < 4; ++c)
            for (int rr = 0; rr < 4; ++rr) {
                float s = 0;
                for (int k = 0; k < 4; ++k) s += at(rr, k) * o.at(k, c);
                r.at(rr, c) = s;
            }
        return r;
    }
    Vec3 transform_point(const Vec3& p) const {
        return {at(0, 0) * p.x + at(0, 1) * p.y + at(0, 2) * p.z + at(0, 3),
                at(1, 0) * p.x + at(1, 1) * p.y + at(1, 2) * p.z + at(1, 3),
                at(2, 0) * p.x + at(2, 1) * p.y + at(2, 2) * p.z + at(2, 3)};
    }
};

Mat4 translate(const Vec3& t);
Mat4 scale(const Vec3& s);
Mat4 rotate_x(float radians);
Mat4 rotate_y(float radians);
Mat4 rotate_z(float radians);
// Rotation matrix of a unit quaternion (w, x, y, z).
Mat4 rotate_quat(float w, float x, float y, float z);
// Right-handed perspective, depth reversed: 1 at `znear`, 0 at `zfar`, like GT3's Z buffer (its
// maximum at the near plane, every pass tested GEQUAL; the pipelines test GREATER_OR_EQUAL
// against a clear of 0). A float depth buffer then resolves millimetres at any distance; the
// usual 0..1 mapping resolved only w^2 x 6e-7 m at w m (1 cm at 130 m with a 0.1 m near
// plane), and car decals flickered in the replays' telephoto shots. `fovy` in radians.
Mat4 perspective(float fovy, float aspect, float znear, float zfar);
// Off-centre perspective from the tangents of the four half angles (VR eyes; left and down
// are negative for a frustum around the view axis), depth reversed as perspective().
Mat4 frustum(float tan_left, float tan_right, float tan_down, float tan_up, float znear, float zfar);

// A view's field of view as the tangents of its half angles (left and down negative), for
// placing screen-space effects (sun glare, lamp glows) over a 3D view drawn into `rect`.
struct Frustum {
    float left = -1, right = 1, down = -1, up = 1;
    static Frustum symmetric(float fovy, float aspect) {
        float t = std::tan(fovy * 0.5f);
        return {-t * aspect, t * aspect, -t, t};
    }
    // Screen x / y in `rect` units of a view-space point (x, y) at distance z in front.
    float screen_x(float x, float z, float rect_x, float rect_w) const { return rect_x + (x / z - left) / (right - left) * rect_w; }
    float screen_y(float y, float z, float rect_y, float rect_h) const { return rect_y + (up - y / z) / (up - down) * rect_h; }
    // Rectangle units per metre at distance z (vertical).
    float per_metre(float z, float rect_h) const { return rect_h / ((up - down) * z); }
};
Mat4 look_at(const Vec3& eye, const Vec3& target, const Vec3& up);
// General inverse; returns identity for singular matrices.
Mat4 inverse(const Mat4& a);
Mat4 transpose(const Mat4& a);

// The inverse transpose of the upper-left 3x3 of an affine matrix (its cofactors over its determinant), as
// mat3(transpose(inverse(a))), in a 4x4 without translation. Identity when the 3x3 is singular.
inline Mat4 normal_matrix_3x3(const Mat4& a) {
    const float a00 = a.m[0], a10 = a.m[1], a20 = a.m[2];
    const float a01 = a.m[4], a11 = a.m[5], a21 = a.m[6];
    const float a02 = a.m[8], a12 = a.m[9], a22 = a.m[10];
    const float c00 = a11 * a22 - a12 * a21;
    const float c10 = -(a01 * a22 - a02 * a21);
    const float c20 = a01 * a12 - a02 * a11;
    const float det = a00 * c00 + a10 * c10 + a20 * c20;
    if (std::fabs(det) < 1e-12f) return Mat4::identity();
    const float inv = 1.0f / det;
    const float c01 = -(a10 * a22 - a12 * a20);
    const float c11 = a00 * a22 - a02 * a20;
    const float c21 = -(a00 * a12 - a02 * a10);
    const float c02 = a10 * a21 - a11 * a20;
    const float c12 = -(a00 * a21 - a01 * a20);
    const float c22 = a00 * a11 - a01 * a10;
    Mat4 r;
    r.m[0] = c00 * inv; r.m[1] = c10 * inv; r.m[2] = c20 * inv; r.m[3] = 0.0f;
    r.m[4] = c01 * inv; r.m[5] = c11 * inv; r.m[6] = c21 * inv; r.m[7] = 0.0f;
    r.m[8] = c02 * inv; r.m[9] = c12 * inv; r.m[10] = c22 * inv; r.m[11] = 0.0f;
    r.m[12] = 0.0f;     r.m[13] = 0.0f;     r.m[14] = 0.0f;     r.m[15] = 1.0f;
    return r;
}

// The inverse of an affine matrix (bottom row 0, 0, 0, 1), without inverse()'s general 4x4 elimination. Identity
// when its 3x3 is singular.
inline Mat4 affine_inverse(const Mat4& a) {
    const float a00 = a.m[0], a10 = a.m[1], a20 = a.m[2];
    const float a01 = a.m[4], a11 = a.m[5], a21 = a.m[6];
    const float a02 = a.m[8], a12 = a.m[9], a22 = a.m[10];
    const float tx = a.m[12], ty = a.m[13], tz = a.m[14];
    const float c00 = a11 * a22 - a12 * a21;
    const float c10 = -(a01 * a22 - a02 * a21);
    const float c20 = a01 * a12 - a02 * a11;
    const float det = a00 * c00 + a10 * c10 + a20 * c20;
    if (std::fabs(det) < 1e-12f) return Mat4::identity();
    const float inv = 1.0f / det;
    const float c01 = -(a10 * a22 - a12 * a20);
    const float c11 = a00 * a22 - a02 * a20;
    const float c21 = -(a00 * a12 - a02 * a10);
    const float c02 = a10 * a21 - a11 * a20;
    const float c12 = -(a00 * a21 - a01 * a20);
    const float c22 = a00 * a11 - a01 * a10;
    // A^-1 = transpose(cofactor(A)) / det
    const float i00 = c00 * inv, i01 = c10 * inv, i02 = c20 * inv;
    const float i10 = c01 * inv, i11 = c11 * inv, i12 = c21 * inv;
    const float i20 = c02 * inv, i21 = c12 * inv, i22 = c22 * inv;
    Mat4 r;
    r.m[0] = i00; r.m[1] = i10; r.m[2] = i20; r.m[3] = 0.0f;
    r.m[4] = i01; r.m[5] = i11; r.m[6] = i21; r.m[7] = 0.0f;
    r.m[8] = i02; r.m[9] = i12; r.m[10] = i22; r.m[11] = 0.0f;
    r.m[12] = -(i00 * tx + i01 * ty + i02 * tz);
    r.m[13] = -(i10 * tx + i11 * ty + i12 * tz);
    r.m[14] = -(i20 * tx + i21 * ty + i22 * tz);
    r.m[15] = 1.0f;
    return r;
}

} // namespace gt3r::render
