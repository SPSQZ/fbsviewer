#pragma once
#include <algorithm>
#include <cmath>
#include <cstring>

namespace fbxv {

constexpr float PI = 3.14159265358979323846f;
constexpr float DEG2RAD = PI / 180.0f;

struct Vec3 {
    float x = 0, y = 0, z = 0;
    Vec3() = default;
    Vec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}
    Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    Vec3 operator-() const { return {-x, -y, -z}; }
    Vec3& operator+=(const Vec3& o) { x += o.x; y += o.y; z += o.z; return *this; }
};

inline float dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

inline Vec3 cross(const Vec3& a, const Vec3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

inline float length(const Vec3& v) { return std::sqrt(dot(v, v)); }

inline Vec3 normalize(const Vec3& v) {
    float l = length(v);
    return l > 1e-7f ? Vec3{v.x / l, v.y / l, v.z / l} : Vec3{0, 1, 0};
}

// Column-major 4x4 matrix (matches OpenGL & Three.js Matrix4.elements)
struct Mat4 {
    float m[16]{};

    static Mat4 identity() {
        Mat4 r{};
        r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
        return r;
    }

    static Mat4 translation(float x, float y, float z) {
        Mat4 r = identity();
        r.m[12] = x;
        r.m[13] = y;
        r.m[14] = z;
        return r;
    }

    static Mat4 translation(const Vec3& v) {
        return translation(v.x, v.y, v.z);
    }

    static Mat4 scale(float x, float y, float z) {
        Mat4 r{};
        r.m[0] = x;
        r.m[5] = y;
        r.m[10] = z;
        r.m[15] = 1.0f;
        return r;
    }

    static Mat4 scale(const Vec3& v) {
        return scale(v.x, v.y, v.z);
    }

    static Mat4 rotate_x(float deg) {
        float a = deg * DEG2RAD, c = std::cos(a), s = std::sin(a);
        Mat4 r = identity();
        r.m[5] = c; r.m[9] = -s;
        r.m[6] = s; r.m[10] = c;
        return r;
    }

    static Mat4 rotate_y(float deg) {
        float a = deg * DEG2RAD, c = std::cos(a), s = std::sin(a);
        Mat4 r = identity();
        r.m[0] = c; r.m[8] = s;
        r.m[2] = -s; r.m[10] = c;
        return r;
    }

    static Mat4 rotate_z(float deg) {
        float a = deg * DEG2RAD, c = std::cos(a), s = std::sin(a);
        Mat4 r = identity();
        r.m[0] = c; r.m[4] = -s;
        r.m[1] = s; r.m[5] = c;
        return r;
    }

    Mat4 operator*(const Mat4& b) const {
        Mat4 r{};
        for (int col = 0; col < 4; ++col) {
            for (int row = 0; row < 4; ++row) {
                r.m[col * 4 + row] =
                    m[0 * 4 + row] * b.m[col * 4 + 0] +
                    m[1 * 4 + row] * b.m[col * 4 + 1] +
                    m[2 * 4 + row] * b.m[col * 4 + 2] +
                    m[3 * 4 + row] * b.m[col * 4 + 3];
            }
        }
        return r;
    }

    Vec3 transform_point(const Vec3& v) const {
        return {
            m[0] * v.x + m[4] * v.y + m[8] * v.z + m[12],
            m[1] * v.x + m[5] * v.y + m[9] * v.z + m[13],
            m[2] * v.x + m[6] * v.y + m[10] * v.z + m[14]
        };
    }

    Vec3 transform_dir(const Vec3& v) const {
        return {
            m[0] * v.x + m[4] * v.y + m[8] * v.z,
            m[1] * v.x + m[5] * v.y + m[9] * v.z,
            m[2] * v.x + m[6] * v.y + m[10] * v.z
        };
    }

    Vec3 get_translation() const {
        return {m[12], m[13], m[14]};
    }

    Vec3 get_scale() const {
        float sx = length({m[0], m[1], m[2]});
        float sy = length({m[4], m[5], m[6]});
        float sz = length({m[8], m[9], m[10]});
        float det =
            m[0] * (m[5] * m[10] - m[9] * m[6]) -
            m[4] * (m[1] * m[10] - m[9] * m[2]) +
            m[8] * (m[1] * m[6] - m[5] * m[2]);
        if (det < 0.0f) sx = -sx;
        return {sx, sy, sz};
    }

    Mat4 extract_rotation() const {
        Vec3 s = get_scale();
        Mat4 r = identity();
        float ix = std::fabs(s.x) > 1e-8f ? 1.0f / s.x : 0.0f;
        float iy = std::fabs(s.y) > 1e-8f ? 1.0f / s.y : 0.0f;
        float iz = std::fabs(s.z) > 1e-8f ? 1.0f / s.z : 0.0f;
        r.m[0] = m[0] * ix; r.m[1] = m[1] * ix; r.m[2] = m[2] * ix;
        r.m[4] = m[4] * iy; r.m[5] = m[5] * iy; r.m[6] = m[6] * iy;
        r.m[8] = m[8] * iz; r.m[9] = m[9] * iz; r.m[10] = m[10] * iz;
        return r;
    }
};

// Exact FBX Euler rotation order helper (intrinsic ZYX = extrinsic XYZ = Rz * Ry * Rx, etc.)
inline Mat4 fbx_euler_matrix(const Vec3& deg, int order) {
    Mat4 rx = Mat4::rotate_x(deg.x);
    Mat4 ry = Mat4::rotate_y(deg.y);
    Mat4 rz = Mat4::rotate_z(deg.z);
    switch (order) {
        case 1: return ry * rz * rx; // eOrderXZY -> YZX intrinsic
        case 2: return rx * rz * ry; // eOrderYZX -> XZY intrinsic
        case 3: return rz * rx * ry; // eOrderYXZ -> ZXY intrinsic
        case 4: return ry * rx * rz; // eOrderZXY -> YXZ intrinsic
        case 5: return rx * ry * rz; // eOrderZYX -> XYZ intrinsic
        case 0:
        default: return rz * ry * rx; // eOrderXYZ -> ZYX intrinsic
    }
}

inline Mat4 inverse_mat4(const Mat4& in) {
    const float* fm = in.m;
    double m[16];
    for (int i = 0; i < 16; ++i) m[i] = static_cast<double>(fm[i]);
    double inv[16];

    inv[0] = m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
    inv[4] = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
    inv[8] = m[4]*m[9]*m[15] - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
    inv[12] = -m[4]*m[9]*m[14] + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];

    inv[1] = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
    inv[5] = m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
    inv[9] = -m[0]*m[9]*m[15] + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
    inv[13] = m[0]*m[9]*m[14] - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];

    inv[2] = m[1]*m[6]*m[15] - m[1]*m[7]*m[14] - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7] - m[13]*m[3]*m[6];
    inv[6] = -m[0]*m[6]*m[15] + m[0]*m[7]*m[14] + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7] + m[12]*m[3]*m[6];
    inv[10] = m[0]*m[5]*m[15] - m[0]*m[7]*m[13] - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7] - m[12]*m[3]*m[5];
    inv[14] = -m[0]*m[5]*m[14] + m[0]*m[6]*m[13] + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6] + m[12]*m[2]*m[5];

    inv[3] = -m[1]*m[6]*m[11] + m[1]*m[7]*m[10] + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7] + m[9]*m[3]*m[6];
    inv[7] = m[0]*m[6]*m[11] - m[0]*m[7]*m[10] - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7] - m[8]*m[3]*m[6];
    inv[11] = -m[0]*m[5]*m[11] + m[0]*m[7]*m[9] + m[4]*m[1]*m[11] - m[4]*m[3]*m[9] - m[8]*m[1]*m[7] + m[8]*m[3]*m[5];
    inv[15] = m[0]*m[5]*m[10] - m[0]*m[6]*m[9] - m[4]*m[1]*m[10] + m[4]*m[2]*m[9] + m[8]*m[1]*m[6] - m[8]*m[2]*m[5];

    double det = m[0]*inv[0] + m[1]*inv[4] + m[2]*inv[8] + m[3]*inv[12];
    if (std::fabs(det) < 1e-24) return Mat4::identity();
    double inv_det = 1.0 / det;
    Mat4 out{};
    for (int i = 0; i < 16; ++i) out.m[i] = static_cast<float>(inv[i] * inv_det);
    return out;
}

} // namespace fbxv
