#pragma once
#include "math3d.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace fbxv {

struct FbxNode {
    std::string name;
    enum class PropType { Int, Float, String, IntArray, FloatArray };
    struct Prop {
        PropType type = PropType::Int;
        int64_t i = 0;
        double d = 0.0;
        std::string s;
        std::vector<int64_t> ia;
        std::vector<double> fa;
    };
    std::vector<Prop> props;
    std::vector<FbxNode> children;
};

struct AnimCurve {
    std::vector<double> times; // seconds
    std::vector<float> values;

    float sample(double t, float fallback) const;
};

struct AnimTrack {
    int node_idx = -1;
    std::string target_node_name;
    bool has_t = false, has_r = false, has_s = false;
    bool has_tx = false, has_ty = false, has_tz = false;
    bool has_rx = false, has_ry = false, has_rz = false;
    bool has_sx = false, has_sy = false, has_sz = false;
    AnimCurve tx, ty, tz;
    AnimCurve rx, ry, rz;
    AnimCurve sx, sy, sz;
};

struct AnimClip {
    std::string name;
    double duration = 0.0;
    std::vector<AnimTrack> tracks;
};

struct SceneNode {
    int64_t id = 0;
    std::string name;
    std::string type; // "LimbNode", "Mesh", "Null", "Root", etc.
    int parent_idx = -1;
    bool is_bone = false;

    Vec3 lcl_t{0, 0, 0};
    Vec3 lcl_r{0, 0, 0};
    Vec3 lcl_s{1, 1, 1};
    Vec3 pre_rot{0, 0, 0};
    Vec3 post_rot{0, 0, 0};
    Vec3 rot_offset{0, 0, 0};
    Vec3 rot_pivot{0, 0, 0};
    Vec3 scale_offset{0, 0, 0};
    Vec3 scale_pivot{0, 0, 0};
    Vec3 geom_t{0, 0, 0};
    Vec3 geom_r{0, 0, 0};
    Vec3 geom_s{1, 1, 1};
    int rot_order = 0;
    int inherit_type = 0; // 0=RrSs/RSrs? FBX: 0=eInheritRrSs? Wait: matches FBXLoader.js inheritType

    bool has_bind_pose = false;
    Mat4 bind_pose_world = Mat4::identity();
    Mat4 fbx_rest_world = Mat4::identity();
    Mat4 fbx_rest_local = Mat4::identity();

    Mat4 compute_fbx_world(const Mat4& parent_local, const Mat4& parent_world, const Vec3& t, const Vec3& r, const Vec3& s, Mat4* out_local = nullptr) const;
    Mat4 geom_matrix() const;
};

struct SkinInfluence {
    int bones[4]{-1, -1, -1, -1};
    float weights[4]{0, 0, 0, 0};
    void add(int bone, float w);
    void normalize();
};

struct MeshData {
    int64_t geom_id = 0;
    int model_node_idx = -1;
    std::string name;

    // Control points (used by clusters/skinning)
    std::vector<Vec3> ctrl_points;
    std::vector<SkinInfluence> ctrl_skins;

    // Render vertices (expanded per triangle corner for crisp normals)
    std::vector<int> vert_to_ctrl;
    std::vector<Vec3> rest_positions;
    std::vector<Vec3> rest_normals;
    std::vector<uint32_t> indices;

    bool has_skin = false;
    std::vector<int> cluster_bone_nodes;
    std::vector<Mat4> cluster_transform_links;
    std::vector<Mat4> cluster_inv_binds; // inv(TransformLink) * mesh_bind_world

    // Runtime evaluated buffers
    std::vector<float> skinned_pos;  // xyz * N
    std::vector<float> skinned_norm; // xyz * N
};

struct FbxScene {
    std::vector<SceneNode> nodes;
    std::vector<MeshData> meshes;
    std::vector<AnimClip> clips;
    int up_axis = 1; // 1 = Y-up, 2 = Z-up
    Mat4 root_correction = Mat4::identity();

    // Runtime pose state
    std::vector<Mat4> world_mats;
    std::vector<Vec3> bone_positions;
    std::vector<std::pair<int, int>> bone_edges; // (parent_node_idx, child_node_idx)

    Vec3 bounds_min{0, 0, 0};
    Vec3 bounds_max{0, 0, 0};
    int total_bones = 0;
    int total_tris = 0;

    bool load_from_file(const std::string& path, std::string& err_out);
    void evaluate(const AnimClip* clip, double time_sec);
    void compute_bounds();

    // Remap clips from another animation-only FbxScene onto this character
    std::vector<AnimClip> bind_external_clips(const FbxScene& anim_src) const;
};

} // namespace fbxv
