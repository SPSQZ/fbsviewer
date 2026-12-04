#include "fbx_scene.hpp"
#include "miniz_inflate.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_map>

namespace fbxv {

namespace {

constexpr double FBX_TICKS_PER_SEC = 46186158000.0;

std::string clean_fbx_name(const std::string& raw) {
    size_t nul = raw.find('\0');
    std::string s = (nul != std::string::npos) ? raw.substr(0, nul) : raw;
    size_t colons = s.find("::");
    if (colons != std::string::npos && colons + 2 < s.size()) {
        // ASCII FBX often stores "Model::Hips" or "SubDeformer::"
        std::string prefix = s.substr(0, colons);
        if (prefix == "Model" || prefix == "Geometry" || prefix == "Deformer" ||
            prefix == "SubDeformer" || prefix == "AnimStack" || prefix == "AnimLayer" ||
            prefix == "AnimCurveNode" || prefix == "AnimCurve") {
            return s.substr(colons + 2);
        }
    }
    return s;
}

std::string normalize_bone_key(const std::string& raw) {
    std::string s = raw;
    for (size_t i = s.size(); i > 0; --i) {
        char c = s[i - 1];
        if (c == ':' || c == '|' || c == '/') {
            s = s.substr(i);
            break;
        }
    }
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    const std::string mixamo = "mixamorig";
    if (out.rfind(mixamo, 0) == 0) {
        size_t pos = mixamo.size();
        while (pos < out.size() && (std::isdigit(static_cast<unsigned char>(out[pos])) || out[pos] == '_')) {
            pos++;
        }
        out = out.substr(pos);
    }
    return out;
}

// --- Binary Reader Helpers ---
struct BinReader {
    const uint8_t* p = nullptr;
    size_t size = 0;
    size_t pos = 0;

    bool avail(size_t n) const { return pos + n <= size; }
    template <typename T>
    bool read(T& out) {
        if (!avail(sizeof(T))) return false;
        std::memcpy(&out, p + pos, sizeof(T));
        pos += sizeof(T);
        return true;
    }
    bool read_str(size_t n, std::string& out) {
        if (!avail(n)) return false;
        out.assign(reinterpret_cast<const char*>(p + pos), n);
        pos += n;
        return true;
    }
};

template <typename T>
void decode_array(const uint8_t* bytes, uint32_t count, std::vector<double>& out_f, std::vector<int64_t>& out_i, bool is_int) {
    if (is_int) {
        out_i.resize(count);
        for (uint32_t i = 0; i < count; ++i) {
            T v{};
            std::memcpy(&v, bytes + i * sizeof(T), sizeof(T));
            out_i[i] = static_cast<int64_t>(v);
        }
    } else {
        out_f.resize(count);
        for (uint32_t i = 0; i < count; ++i) {
            T v{};
            std::memcpy(&v, bytes + i * sizeof(T), sizeof(T));
            out_f[i] = static_cast<double>(v);
        }
    }
}

bool read_binary_prop(BinReader& br, FbxNode::Prop& prop) {
    char code = 0;
    if (!br.read(code)) return false;
    switch (code) {
        case 'Y': { int16_t v; if (!br.read(v)) return false; prop.type = FbxNode::PropType::Int; prop.i = v; prop.d = v; return true; }
        case 'C': { uint8_t v; if (!br.read(v)) return false; prop.type = FbxNode::PropType::Int; prop.i = v; prop.d = v; return true; }
        case 'I': { int32_t v; if (!br.read(v)) return false; prop.type = FbxNode::PropType::Int; prop.i = v; prop.d = v; return true; }
        case 'L': { int64_t v; if (!br.read(v)) return false; prop.type = FbxNode::PropType::Int; prop.i = v; prop.d = static_cast<double>(v); return true; }
        case 'F': { float v; if (!br.read(v)) return false; prop.type = FbxNode::PropType::Float; prop.d = v; return true; }
        case 'D': { double v; if (!br.read(v)) return false; prop.type = FbxNode::PropType::Float; prop.d = v; return true; }
        case 'S':
        case 'R': {
            uint32_t len = 0;
            if (!br.read(len)) return false;
            prop.type = FbxNode::PropType::String;
            return br.read_str(len, prop.s);
        }
        case 'f': case 'd': case 'l': case 'i': case 'b': {
            uint32_t arr_len = 0, encoding = 0, comp_len = 0;
            if (!br.read(arr_len) || !br.read(encoding) || !br.read(comp_len)) return false;
            size_t elem_sz = (code == 'd' || code == 'l') ? 8 : (code == 'f' || code == 'i') ? 4 : 1;
            size_t raw_bytes = static_cast<size_t>(arr_len) * elem_sz;

            const uint8_t* src_ptr = nullptr;
            std::vector<uint8_t> inflated;
            if (encoding == 0) {
                if (!br.avail(raw_bytes)) return false;
                src_ptr = br.p + br.pos;
                br.pos += raw_bytes;
            } else if (encoding == 1) {
                if (!br.avail(comp_len)) return false;
                if (!inflate_zlib(br.p + br.pos, comp_len, inflated, raw_bytes)) return false;
                br.pos += comp_len;
                if (inflated.size() < raw_bytes) return false;
                src_ptr = inflated.data();
            } else {
                return false;
            }

            bool is_int = (code == 'l' || code == 'i' || code == 'b');
            prop.type = is_int ? FbxNode::PropType::IntArray : FbxNode::PropType::FloatArray;
            if (code == 'f') decode_array<float>(src_ptr, arr_len, prop.fa, prop.ia, false);
            else if (code == 'd') decode_array<double>(src_ptr, arr_len, prop.fa, prop.ia, false);
            else if (code == 'l') decode_array<int64_t>(src_ptr, arr_len, prop.fa, prop.ia, true);
            else if (code == 'i') decode_array<int32_t>(src_ptr, arr_len, prop.fa, prop.ia, true);
            else if (code == 'b') decode_array<uint8_t>(src_ptr, arr_len, prop.fa, prop.ia, true);
            return true;
        }
        default:
            return false;
    }
}

bool read_binary_node(BinReader& br, uint32_t version, FbxNode& out_node, bool& is_sentinel) {
    uint64_t end_offset = 0, num_props = 0, prop_list_len = 0;
    uint8_t name_len = 0;

    if (version >= 7500) {
        if (!br.read(end_offset) || !br.read(num_props) || !br.read(prop_list_len) || !br.read(name_len)) return false;
    } else {
        uint32_t e32 = 0, n32 = 0, p32 = 0;
        if (!br.read(e32) || !br.read(n32) || !br.read(p32) || !br.read(name_len)) return false;
        end_offset = e32;
        num_props = n32;
        prop_list_len = p32;
    }

    if (end_offset == 0 && num_props == 0 && prop_list_len == 0 && name_len == 0) {
        is_sentinel = true;
        return true;
    }
    is_sentinel = false;

    if (!br.read_str(name_len, out_node.name)) return false;
    size_t props_end = br.pos + static_cast<size_t>(prop_list_len);
    out_node.props.resize(static_cast<size_t>(num_props));
    for (uint64_t i = 0; i < num_props; ++i) {
        if (!read_binary_prop(br, out_node.props[static_cast<size_t>(i)])) return false;
    }
    br.pos = std::min(props_end, br.size);

    size_t sentinel_sz = (version >= 7500) ? 25 : 13;
    while (br.pos + sentinel_sz <= end_offset && br.pos < br.size) {
        FbxNode child;
        bool child_sentinel = false;
        if (!read_binary_node(br, version, child, child_sentinel)) return false;
        if (child_sentinel) break;
        out_node.children.push_back(std::move(child));
    }
    br.pos = std::min(static_cast<size_t>(end_offset), br.size);
    return true;
}

bool parse_binary_fbx(const std::vector<uint8_t>& buf, FbxNode& root) {
    if (buf.size() < 27) return false;
    uint32_t version = 0;
    std::memcpy(&version, buf.data() + 23, 4);
    BinReader br{buf.data(), buf.size(), 27};
    root.name = "Root";
    while (br.pos < br.size) {
        FbxNode child;
        bool sentinel = false;
        if (!read_binary_node(br, version, child, sentinel)) break;
        if (sentinel) break;
        root.children.push_back(std::move(child));
    }
    return !root.children.empty();
}

// --- ASCII FBX Parser ---
struct AsciiParser {
    const char* p = nullptr;
    size_t len = 0;
    size_t pos = 0;

    void skip_ws() {
        while (pos < len) {
            char c = p[pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos;
            } else if (c == ';') {
                while (pos < len && p[pos] != '\n') ++pos;
            } else {
                break;
            }
        }
    }

    bool eof() { skip_ws(); return pos >= len; }

    std::string read_ident() {
        skip_ws();
        size_t start = pos;
        while (pos < len) {
            char c = p[pos];
            if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.') ++pos;
            else break;
        }
        return std::string(p + start, pos - start);
    }

    std::string read_string() {
        ++pos; // skip '"'
        std::string s;
        while (pos < len && p[pos] != '"') {
            s.push_back(p[pos++]);
        }
        if (pos < len && p[pos] == '"') ++pos;
        return s;
    }

    bool parse_block(FbxNode& parent) {
        while (!eof()) {
            if (p[pos] == '}') {
                ++pos;
                return true;
            }
            std::string name = read_ident();
            if (name.empty()) {
                ++pos;
                continue;
            }
            skip_ws();
            if (pos < len && p[pos] == ':') ++pos;

            FbxNode node;
            node.name = std::move(name);

            // Read properties until '{' or newline/next node
            while (true) {
                skip_ws();
                if (pos >= len) break;
                char c = p[pos];
                if (c == '{') {
                    ++pos;
                    // Check for "*N { a: ... }" compressed ASCII array syntax
                    skip_ws();
                    if (!node.props.empty() && node.props.back().type == FbxNode::PropType::String &&
                        !node.props.back().s.empty() && node.props.back().s[0] == '*') {
                        node.props.pop_back();
                        if (pos + 2 <= len && p[pos] == 'a' && p[pos + 1] == ':') {
                            pos += 2;
                            FbxNode::Prop arr;
                            arr.type = FbxNode::PropType::FloatArray;
                            while (!eof() && p[pos] != '}') {
                                std::string tok = read_ident();
                                if (!tok.empty()) {
                                    double d = std::strtod(tok.c_str(), nullptr);
                                    arr.fa.push_back(d);
                                    arr.ia.push_back(static_cast<int64_t>(d));
                                }
                                skip_ws();
                                if (pos < len && p[pos] == ',') ++pos;
                                else if (tok.empty() && pos < len && p[pos] != '}') ++pos;
                            }
                            if (pos < len && p[pos] == '}') ++pos;
                            node.props.push_back(std::move(arr));
                            break;
                        }
                    }
                    parse_block(node);
                    break;
                }
                if (c == '}') break;

                if (c == '"') {
                    FbxNode::Prop prop;
                    prop.type = FbxNode::PropType::String;
                    prop.s = read_string();
                    node.props.push_back(std::move(prop));
                } else if (c == '*') {
                    // Array marker "*123"
                    ++pos;
                    std::string cnt = read_ident();
                    FbxNode::Prop prop;
                    prop.type = FbxNode::PropType::String;
                    prop.s = "*" + cnt;
                    node.props.push_back(std::move(prop));
                } else if (std::isdigit(static_cast<unsigned char>(c)) || c == '-' || c == '+') {
                    size_t save = pos;
                    std::string tok = read_ident();
                    // Check if next char is ':' (which means tok is actually the next node's name)
                    skip_ws();
                    if (pos < len && p[pos] == ':') {
                        pos = save;
                        break;
                    }
                    FbxNode::Prop prop;
                    if (tok.find('.') != std::string::npos || tok.find('e') != std::string::npos || tok.find('E') != std::string::npos) {
                        prop.type = FbxNode::PropType::Float;
                        prop.d = std::strtod(tok.c_str(), nullptr);
                    } else {
                        prop.type = FbxNode::PropType::Int;
                        prop.i = std::strtoll(tok.c_str(), nullptr, 10);
                        prop.d = static_cast<double>(prop.i);
                    }
                    node.props.push_back(std::move(prop));
                } else {
                    // Identifier (could be unquoted string like Y, or next node!)
                    size_t save = pos;
                    std::string tok = read_ident();
                    skip_ws();
                    if (pos < len && (p[pos] == ':' || p[pos] == '{')) {
                        pos = save;
                        break;
                    }
                    FbxNode::Prop prop;
                    prop.type = FbxNode::PropType::String;
                    prop.s = tok;
                    node.props.push_back(std::move(prop));
                }

                skip_ws();
                if (pos < len && p[pos] == ',') {
                    ++pos;
                    continue;
                }
                if (pos < len && p[pos] == '{') continue;
                break;
            }
            parent.children.push_back(std::move(node));
        }
        return true;
    }
};

bool parse_ascii_fbx(const std::vector<uint8_t>& buf, FbxNode& root) {
    root.name = "Root";
    AsciiParser ap{reinterpret_cast<const char*>(buf.data()), buf.size(), 0};
    ap.parse_block(root);
    return !root.children.empty();
}

const FbxNode* find_child(const FbxNode& parent, const char* name) {
    for (const auto& c : parent.children) {
        if (c.name == name) return &c;
    }
    return nullptr;
}

double prop_num(const FbxNode::Prop& pr) {
    return (pr.type == FbxNode::PropType::Int) ? static_cast<double>(pr.i) : pr.d;
}

int64_t prop_int(const FbxNode::Prop& pr) {
    return (pr.type == FbxNode::PropType::Int) ? pr.i : static_cast<int64_t>(pr.d);
}

void read_properties70(const FbxNode& obj, SceneNode& sn) {
    const FbxNode* p70 = find_child(obj, "Properties70");
    if (!p70) return;
    for (const auto& p : p70->children) {
        if (p.name != "P" || p.props.empty()) continue;
        const std::string& key = p.props[0].s;
        if (key == "Lcl Translation" && p.props.size() >= 7) {
            sn.lcl_t = {static_cast<float>(prop_num(p.props[4])), static_cast<float>(prop_num(p.props[5])), static_cast<float>(prop_num(p.props[6]))};
        } else if (key == "Lcl Rotation" && p.props.size() >= 7) {
            sn.lcl_r = {static_cast<float>(prop_num(p.props[4])), static_cast<float>(prop_num(p.props[5])), static_cast<float>(prop_num(p.props[6]))};
        } else if (key == "Lcl Scaling" && p.props.size() >= 7) {
            sn.lcl_s = {static_cast<float>(prop_num(p.props[4])), static_cast<float>(prop_num(p.props[5])), static_cast<float>(prop_num(p.props[6]))};
        } else if (key == "PreRotation" && p.props.size() >= 7) {
            sn.pre_rot = {static_cast<float>(prop_num(p.props[4])), static_cast<float>(prop_num(p.props[5])), static_cast<float>(prop_num(p.props[6]))};
        } else if (key == "PostRotation" && p.props.size() >= 7) {
            sn.post_rot = {static_cast<float>(prop_num(p.props[4])), static_cast<float>(prop_num(p.props[5])), static_cast<float>(prop_num(p.props[6]))};
        } else if (key == "RotationOffset" && p.props.size() >= 7) {
            sn.rot_offset = {static_cast<float>(prop_num(p.props[4])), static_cast<float>(prop_num(p.props[5])), static_cast<float>(prop_num(p.props[6]))};
        } else if (key == "RotationPivot" && p.props.size() >= 7) {
            sn.rot_pivot = {static_cast<float>(prop_num(p.props[4])), static_cast<float>(prop_num(p.props[5])), static_cast<float>(prop_num(p.props[6]))};
        } else if (key == "ScalingOffset" && p.props.size() >= 7) {
            sn.scale_offset = {static_cast<float>(prop_num(p.props[4])), static_cast<float>(prop_num(p.props[5])), static_cast<float>(prop_num(p.props[6]))};
        } else if (key == "ScalingPivot" && p.props.size() >= 7) {
            sn.scale_pivot = {static_cast<float>(prop_num(p.props[4])), static_cast<float>(prop_num(p.props[5])), static_cast<float>(prop_num(p.props[6]))};
        } else if (key == "GeometricTranslation" && p.props.size() >= 7) {
            sn.geom_t = {static_cast<float>(prop_num(p.props[4])), static_cast<float>(prop_num(p.props[5])), static_cast<float>(prop_num(p.props[6]))};
        } else if (key == "GeometricRotation" && p.props.size() >= 7) {
            sn.geom_r = {static_cast<float>(prop_num(p.props[4])), static_cast<float>(prop_num(p.props[5])), static_cast<float>(prop_num(p.props[6]))};
        } else if (key == "GeometricScaling" && p.props.size() >= 7) {
            sn.geom_s = {static_cast<float>(prop_num(p.props[4])), static_cast<float>(prop_num(p.props[5])), static_cast<float>(prop_num(p.props[6]))};
        } else if (key == "RotationOrder" && p.props.size() >= 5) {
            sn.rot_order = static_cast<int>(prop_int(p.props[4]));
        } else if (key == "InheritType" && p.props.size() >= 5) {
            sn.inherit_type = static_cast<int>(prop_int(p.props[4]));
        }
    }
}

void read_doubles(const FbxNode& n, std::vector<double>& out) {
    if (n.props.empty()) return;
    const auto& pr = n.props[0];
    if (!pr.fa.empty()) {
        out = pr.fa;
    } else if (!pr.ia.empty()) {
        out.resize(pr.ia.size());
        for (size_t i = 0; i < pr.ia.size(); ++i) out[i] = static_cast<double>(pr.ia[i]);
    } else if (n.props.size() > 1) {
        out.reserve(n.props.size());
        for (const auto& x : n.props) out.push_back(prop_num(x));
    }
}

void read_ints(const FbxNode& n, std::vector<int64_t>& out) {
    if (n.props.empty()) return;
    const auto& pr = n.props[0];
    if (!pr.ia.empty()) {
        out = pr.ia;
    } else if (!pr.fa.empty()) {
        out.resize(pr.fa.size());
        for (size_t i = 0; i < pr.fa.size(); ++i) out[i] = static_cast<int64_t>(pr.fa[i]);
    } else if (n.props.size() > 1) {
        out.reserve(n.props.size());
        for (const auto& x : n.props) out.push_back(prop_int(x));
    }
}

Mat4 read_mat4_node(const FbxNode* n) {
    if (!n) return Mat4::identity();
    std::vector<double> vals;
    read_doubles(*n, vals);
    if (vals.size() < 16) return Mat4::identity();
    Mat4 m;
    for (int i = 0; i < 16; ++i) m.m[i] = static_cast<float>(vals[i]);
    return m;
}

} // namespace

float AnimCurve::sample(double t, float fallback) const {
    if (times.empty() || values.empty()) return fallback;
    if (t <= times.front()) return values.front();
    if (t >= times.back()) return values.back();

    auto it = std::upper_bound(times.begin(), times.end(), t);
    size_t idx1 = static_cast<size_t>(it - times.begin());
    size_t idx0 = idx1 - 1;
    double dt = times[idx1] - times[idx0];
    if (dt <= 1e-9) return values[idx0];
    float alpha = static_cast<float>((t - times[idx0]) / dt);
    return values[idx0] + (values[idx1] - values[idx0]) * alpha;
}

// Exact port of Three.js FBXLoader.js generateTransform()
Mat4 SceneNode::compute_fbx_world(const Mat4& parent_local, const Mat4& parent_world, const Vec3& t, const Vec3& r, const Vec3& s, Mat4* out_local) const {
    Mat4 T = Mat4::translation(t);
    Mat4 Roff = Mat4::translation(rot_offset);
    Mat4 Rp = Mat4::translation(rot_pivot);
    Mat4 Rp_inv = Mat4::translation(-rot_pivot);
    Mat4 Soff = Mat4::translation(scale_offset);
    Mat4 Sp = Mat4::translation(scale_pivot);
    Mat4 Sp_inv = Mat4::translation(-scale_pivot);

    Mat4 Rpre = fbx_euler_matrix(pre_rot, 0);
    Mat4 R = fbx_euler_matrix(r, rot_order);
    Mat4 Rpost = inverse_mat4(fbx_euler_matrix(post_rot, 0));
    Mat4 S = Mat4::scale(s);

    Mat4 lLRM = Rpre * R * Rpost;
    Mat4 lParentGRM = parent_world.extract_rotation();
    Mat4 lParentTM = Mat4::translation(parent_world.get_translation());
    Mat4 lParentGRSM = inverse_mat4(lParentTM) * parent_world;
    Mat4 lParentGSM = inverse_mat4(lParentGRM) * lParentGRSM;

    Mat4 lGlobalRS;
    if (inherit_type == 0) {
        lGlobalRS = lParentGRM * lLRM * lParentGSM * S;
    } else if (inherit_type == 1) {
        lGlobalRS = lParentGRM * lParentGSM * lLRM * S;
    } else {
        Mat4 lParentLSM = Mat4::scale(parent_local.get_scale());
        Mat4 lParentGSM_noLocal = lParentGSM * inverse_mat4(lParentLSM);
        lGlobalRS = lParentGRM * lLRM * lParentGSM_noLocal * S;
    }

    Mat4 lRaw = T * Roff * Rp * lLRM * Rp_inv * Soff * Sp * S * Sp_inv;
    Vec3 global_t = parent_world.transform_point(lRaw.get_translation());
    Mat4 world = Mat4::translation(global_t) * lGlobalRS;
    if (out_local) {
        *out_local = inverse_mat4(parent_world) * world;
    }
    return world;
}

Mat4 SceneNode::geom_matrix() const {
    Mat4 T = Mat4::translation(geom_t.x, geom_t.y, geom_t.z);
    Mat4 R = fbx_euler_matrix(geom_r, 0);
    Mat4 S = Mat4::scale(geom_s.x, geom_s.y, geom_s.z);
    return T * R * S;
}

void SkinInfluence::add(int bone, float w) {
    if (w <= 1e-6f) return;
    for (int i = 0; i < 4; ++i) {
        if (bones[i] == bone) {
            weights[i] += w;
            return;
        }
    }
    int min_slot = 0;
    for (int i = 0; i < 4; ++i) {
        if (bones[i] == -1) {
            bones[i] = bone;
            weights[i] = w;
            return;
        }
        if (weights[i] < weights[min_slot]) min_slot = i;
    }
    if (w > weights[min_slot]) {
        bones[min_slot] = bone;
        weights[min_slot] = w;
    }
}

void SkinInfluence::normalize() {
    float sum = weights[0] + weights[1] + weights[2] + weights[3];
    if (sum > 1e-6f) {
        for (int i = 0; i < 4; ++i) weights[i] /= sum;
    }
}

bool FbxScene::load_from_file(const std::string& path, std::string& err_out) {
    std::ifstream ifs(std::filesystem::u8path(path), std::ios::binary | std::ios::ate);
    if (!ifs) {
        err_out = "Cannot open file";
        return false;
    }
    std::streamsize sz = ifs.tellg();
    if (sz <= 0) {
        err_out = "File is empty";
        return false;
    }
    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), sz)) {
        err_out = "Failed to read file";
        return false;
    }

    FbxNode fbx_root;
    static const char magic[] = "Kaydara FBX Binary  ";
    bool is_binary = buf.size() >= 27 && std::memcmp(buf.data(), magic, 20) == 0;

    if (is_binary) {
        if (!parse_binary_fbx(buf, fbx_root)) {
            err_out = "Invalid binary FBX structure";
            return false;
        }
    } else {
        if (!parse_ascii_fbx(buf, fbx_root)) {
            err_out = "Invalid ASCII FBX structure";
            return false;
        }
    }

    // GlobalSettings -> UpAxis
    up_axis = 1;
    if (const FbxNode* gs = find_child(fbx_root, "GlobalSettings")) {
        if (const FbxNode* p70 = find_child(*gs, "Properties70")) {
            for (const auto& p : p70->children) {
                if (p.name == "P" && p.props.size() >= 5 && p.props[0].s == "UpAxis") {
                    up_axis = static_cast<int>(prop_int(p.props[4]));
                }
            }
        }
    }
    root_correction = (up_axis == 2) ? Mat4::rotate_x(-90.0f) : Mat4::identity();

    // Parse Objects
    const FbxNode* objs = find_child(fbx_root, "Objects");
    if (!objs) {
        err_out = "FBX contains no Objects node";
        return false;
    }

    struct RawCluster {
        int64_t id = 0;
        std::vector<int64_t> indexes;
        std::vector<double> weights;
        bool has_transform = false;
        bool has_transform_link = false;
        Mat4 transform = Mat4::identity();
        Mat4 transform_link = Mat4::identity();
    };
    struct RawAnimStack {
        int64_t id = 0;
        std::string name;
        double duration = 0.0;
    };
    struct RawAnimCurveNode {
        int64_t id = 0;
        bool has_x = false, has_y = false, has_z = false;
        Vec3 default_v{0, 0, 0};
    };

    std::unordered_map<int64_t, int> node_by_id;
    std::unordered_map<int64_t, int> mesh_by_geom_id;
    std::unordered_map<int64_t, RawCluster> clusters;
    std::unordered_map<int64_t, int64_t> skin_ids; // skin_id -> dummy
    std::unordered_map<int64_t, Mat4> bind_pose_by_node_id;
    std::unordered_map<int64_t, RawAnimStack> anim_stacks;
    std::unordered_map<int64_t, int64_t> anim_layers;
    std::unordered_map<int64_t, RawAnimCurveNode> curve_nodes;
    std::unordered_map<int64_t, AnimCurve> anim_curves;

    // Fallback sequential ID generator for very old ASCII FBX without numeric IDs
    int64_t synthetic_id = -1000;

    for (const auto& obj : objs->children) {
        int64_t id = (!obj.props.empty() && obj.props[0].type == FbxNode::PropType::Int) ? obj.props[0].i : (--synthetic_id);

        if (obj.name == "Model") {
            SceneNode sn;
            sn.id = id;
            if (obj.props.size() >= 2) sn.name = clean_fbx_name(obj.props[1].s);
            if (obj.props.size() >= 3) sn.type = clean_fbx_name(obj.props[2].s);
            if (sn.type == "LimbNode" || sn.type == "Limb") sn.is_bone = true;
            read_properties70(obj, sn);
            int idx = static_cast<int>(nodes.size());
            node_by_id[id] = idx;
            nodes.push_back(std::move(sn));
        } else if (obj.name == "Geometry") {
            std::string gtype = (obj.props.size() >= 3) ? clean_fbx_name(obj.props[2].s) : "Mesh";
            if (gtype != "Mesh") continue;

            MeshData md;
            md.geom_id = id;
            if (obj.props.size() >= 2) md.name = clean_fbx_name(obj.props[1].s);

            std::vector<double> verts_raw;
            std::vector<int64_t> poly_idx;
            if (const FbxNode* vn = find_child(obj, "Vertices")) read_doubles(*vn, verts_raw);
            if (const FbxNode* pn = find_child(obj, "PolygonVertexIndex")) read_ints(*pn, poly_idx);

            size_t n_ctrl = verts_raw.size() / 3;
            md.ctrl_points.resize(n_ctrl);
            md.ctrl_skins.resize(n_ctrl);
            for (size_t i = 0; i < n_ctrl; ++i) {
                md.ctrl_points[i] = {
                    static_cast<float>(verts_raw[i * 3 + 0]),
                    static_cast<float>(verts_raw[i * 3 + 1]),
                    static_cast<float>(verts_raw[i * 3 + 2])
                };
            }

            // Normals
            std::vector<double> norm_raw;
            std::vector<int64_t> norm_idx;
            std::string norm_map, norm_ref;
            if (const FbxNode* len = find_child(obj, "LayerElementNormal")) {
                if (const FbxNode* n = find_child(*len, "Normals")) read_doubles(*n, norm_raw);
                if (const FbxNode* ni = find_child(*len, "NormalsIndex")) read_ints(*ni, norm_idx);
                if (const FbxNode* mi = find_child(*len, "MappingInformationType")) {
                    if (!mi->props.empty()) norm_map = mi->props[0].s;
                }
                if (const FbxNode* ri = find_child(*len, "ReferenceInformationType")) {
                    if (!ri->props.empty()) norm_ref = ri->props[0].s;
                }
            }

            auto fetch_normal = [&](size_t poly_v_idx, int ctrl_idx) -> Vec3 {
                if (norm_raw.size() < 3) return {0, 1, 0};
                size_t lookup = (norm_map == "ByVertice" || norm_map == "ByControlPoint")
                    ? static_cast<size_t>(ctrl_idx)
                    : poly_v_idx;
                if (norm_ref == "IndexToDirect" && lookup < norm_idx.size()) {
                    lookup = static_cast<size_t>(norm_idx[lookup]);
                }
                if (lookup * 3 + 2 < norm_raw.size()) {
                    return normalize({
                        static_cast<float>(norm_raw[lookup * 3 + 0]),
                        static_cast<float>(norm_raw[lookup * 3 + 1]),
                        static_cast<float>(norm_raw[lookup * 3 + 2])
                    });
                }
                return {0, 1, 0};
            };

            // Triangulate polygons (fan per polygon)
            std::vector<uint32_t> poly_corners;
            for (size_t i = 0; i < poly_idx.size(); ++i) {
                int64_t raw_i = poly_idx[i];
                bool end_poly = raw_i < 0;
                int ctrl = static_cast<int>(end_poly ? (~raw_i) : raw_i);
                if (ctrl >= 0 && static_cast<size_t>(ctrl) < n_ctrl) {
                    uint32_t v_idx = static_cast<uint32_t>(md.rest_positions.size());
                    md.vert_to_ctrl.push_back(ctrl);
                    md.rest_positions.push_back(md.ctrl_points[ctrl]);
                    md.rest_normals.push_back(fetch_normal(i, ctrl));
                    poly_corners.push_back(v_idx);
                }
                if (end_poly) {
                    for (size_t k = 1; k + 1 < poly_corners.size(); ++k) {
                        md.indices.push_back(poly_corners[0]);
                        md.indices.push_back(poly_corners[k]);
                        md.indices.push_back(poly_corners[k + 1]);
                    }
                    poly_corners.clear();
                }
            }

            // Compute flat face normals if file had no normals
            if (norm_raw.size() < 3 && !md.indices.empty()) {
                std::fill(md.rest_normals.begin(), md.rest_normals.end(), Vec3{0, 0, 0});
                for (size_t i = 0; i + 2 < md.indices.size(); i += 3) {
                    uint32_t i0 = md.indices[i], i1 = md.indices[i + 1], i2 = md.indices[i + 2];
                    Vec3 n = cross(md.rest_positions[i1] - md.rest_positions[i0], md.rest_positions[i2] - md.rest_positions[i0]);
                    md.rest_normals[i0] += n;
                    md.rest_normals[i1] += n;
                    md.rest_normals[i2] += n;
                }
                for (auto& n : md.rest_normals) n = normalize(n);
            }

            int midx = static_cast<int>(meshes.size());
            mesh_by_geom_id[id] = midx;
            meshes.push_back(std::move(md));
        } else if (obj.name == "Deformer") {
            std::string dtype = (obj.props.size() >= 3) ? clean_fbx_name(obj.props[2].s) : "";
            if (dtype == "Skin") {
                skin_ids[id] = id;
            } else if (dtype == "Cluster") {
                RawCluster rc;
                rc.id = id;
                if (const FbxNode* idxn = find_child(obj, "Indexes")) read_ints(*idxn, rc.indexes);
                if (const FbxNode* wn = find_child(obj, "Weights")) read_doubles(*wn, rc.weights);
                if (const FbxNode* tr = find_child(obj, "Transform")) {
                    rc.transform = read_mat4_node(tr);
                    rc.has_transform = true;
                }
                if (const FbxNode* tl = find_child(obj, "TransformLink")) {
                    rc.transform_link = read_mat4_node(tl);
                    rc.has_transform_link = true;
                }
                clusters[id] = std::move(rc);
            }
        } else if (obj.name == "Pose") {
            std::string ptype = (obj.props.size() >= 3) ? clean_fbx_name(obj.props[2].s) : "";
            if (ptype == "BindPose") {
                for (const auto& pn : obj.children) {
                    if (pn.name != "PoseNode") continue;
                    const FbxNode* n_node = find_child(pn, "Node");
                    const FbxNode* m_node = find_child(pn, "Matrix");
                    if (n_node && !n_node->props.empty() && m_node) {
                        bind_pose_by_node_id[prop_int(n_node->props[0])] = read_mat4_node(m_node);
                    }
                }
            }
        } else if (obj.name == "AnimationStack") {
            RawAnimStack st;
            st.id = id;
            if (obj.props.size() >= 2) st.name = clean_fbx_name(obj.props[1].s);
            if (const FbxNode* p70 = find_child(obj, "Properties70")) {
                for (const auto& p : p70->children) {
                    if (p.name == "P" && p.props.size() >= 5 && p.props[0].s == "LocalStop") {
                        st.duration = static_cast<double>(prop_int(p.props[4])) / FBX_TICKS_PER_SEC;
                    }
                }
            }
            anim_stacks[id] = std::move(st);
        } else if (obj.name == "AnimationLayer") {
            anim_layers[id] = id;
        } else if (obj.name == "AnimationCurveNode") {
            RawAnimCurveNode cn;
            cn.id = id;
            if (const FbxNode* p70 = find_child(obj, "Properties70")) {
                for (const auto& p : p70->children) {
                    if (p.name == "P" && p.props.size() >= 5) {
                        if (p.props[0].s == "d|X") { cn.default_v.x = static_cast<float>(prop_num(p.props[4])); cn.has_x = true; }
                        else if (p.props[0].s == "d|Y") { cn.default_v.y = static_cast<float>(prop_num(p.props[4])); cn.has_y = true; }
                        else if (p.props[0].s == "d|Z") { cn.default_v.z = static_cast<float>(prop_num(p.props[4])); cn.has_z = true; }
                    }
                }
            }
            curve_nodes[id] = std::move(cn);
        } else if (obj.name == "AnimationCurve") {
            AnimCurve ac;
            std::vector<int64_t> kt;
            std::vector<double> kv;
            if (const FbxNode* tn = find_child(obj, "KeyTime")) read_ints(*tn, kt);
            if (const FbxNode* vn = find_child(obj, "KeyValueFloat")) read_doubles(*vn, kv);
            size_t cnt = std::min(kt.size(), kv.size());
            ac.times.resize(cnt);
            ac.values.resize(cnt);
            for (size_t i = 0; i < cnt; ++i) {
                ac.times[i] = static_cast<double>(kt[i]) / FBX_TICKS_PER_SEC;
                ac.values[i] = static_cast<float>(kv[i]);
            }
            anim_curves[id] = std::move(ac);
        }
    }

    // Parse Connections
    std::unordered_map<int64_t, int> skin_to_mesh;
    std::unordered_map<int64_t, int> cluster_to_mesh;
    std::unordered_map<int64_t, int> cluster_to_bone;
    std::unordered_map<int64_t, int64_t> layer_to_stack;

    struct CurveNodeLink { int node_idx = -1; std::string prop; };
    std::unordered_map<int64_t, CurveNodeLink> cn_to_model;
    std::unordered_map<int64_t, int64_t> cn_to_layer;

    struct CurveLink { int64_t curve_id = 0; std::string axis; };
    std::unordered_map<int64_t, std::vector<CurveLink>> cn_curves;

    if (const FbxNode* conns = find_child(fbx_root, "Connections")) {
        for (const auto& c : conns->children) {
            if (c.name != "C" || c.props.size() < 3) continue;
            const std::string& ctype = c.props[0].s;
            int64_t child_id = prop_int(c.props[1]);
            int64_t parent_id = prop_int(c.props[2]);
            std::string prop_name = (c.props.size() >= 4) ? c.props[3].s : "";

            // Model -> Model
            auto it_child_node = node_by_id.find(child_id);
            auto it_parent_node = node_by_id.find(parent_id);
            if (it_child_node != node_by_id.end() && it_parent_node != node_by_id.end()) {
                nodes[it_child_node->second].parent_idx = it_parent_node->second;
            }

            // Geometry -> Model
            auto it_mesh = mesh_by_geom_id.find(child_id);
            if (it_mesh != mesh_by_geom_id.end() && it_parent_node != node_by_id.end()) {
                meshes[it_mesh->second].model_node_idx = it_parent_node->second;
            }

            // Skin -> Geometry
            if (skin_ids.count(child_id) && it_mesh == mesh_by_geom_id.end()) {
                auto it_pm = mesh_by_geom_id.find(parent_id);
                if (it_pm != mesh_by_geom_id.end()) {
                    skin_to_mesh[child_id] = it_pm->second;
                }
            }

            // Cluster -> Skin
            if (clusters.count(child_id) && skin_ids.count(parent_id)) {
                auto it_sm = skin_to_mesh.find(parent_id);
                if (it_sm != skin_to_mesh.end()) {
                    cluster_to_mesh[child_id] = it_sm->second;
                }
            }

            // Bone(Model) -> Cluster
            if (it_child_node != node_by_id.end() && clusters.count(parent_id)) {
                cluster_to_bone[parent_id] = it_child_node->second;
                nodes[it_child_node->second].is_bone = true;
            }

            // AnimLayer -> AnimStack
            if (anim_layers.count(child_id) && anim_stacks.count(parent_id)) {
                layer_to_stack[child_id] = parent_id;
            }

            // AnimCurveNode -> AnimLayer or Model
            if (curve_nodes.count(child_id)) {
                if (anim_layers.count(parent_id)) {
                    cn_to_layer[child_id] = parent_id;
                } else if (ctype == "OP" && it_parent_node != node_by_id.end()) {
                    cn_to_model[child_id] = {it_parent_node->second, prop_name};
                }
            }

            // AnimCurve -> AnimCurveNode
            if (anim_curves.count(child_id) && curve_nodes.count(parent_id)) {
                cn_curves[parent_id].push_back({child_id, prop_name});
            }
        }
    }

    // Also mark second-pass Cluster -> Mesh in case Skin->Geom appeared after Cluster->Skin
    if (const FbxNode* conns = find_child(fbx_root, "Connections")) {
        for (const auto& c : conns->children) {
            if (c.name != "C" || c.props.size() < 3) continue;
            int64_t child_id = prop_int(c.props[1]);
            int64_t parent_id = prop_int(c.props[2]);
            if (clusters.count(child_id) && skin_to_mesh.count(parent_id)) {
                cluster_to_mesh[child_id] = skin_to_mesh[parent_id];
            }
        }
    }

    // Compute rest-pose FBX world & local matrices (in FBX scene space, before UpAxis rotation)
    {
        size_t nn = nodes.size();
        std::vector<uint8_t> done(nn, 0);
        auto resolve_rest = [&](auto& self, size_t idx) -> void {
            if (done[idx]) return;
            int p = nodes[idx].parent_idx;
            Mat4 pl = Mat4::identity(), pw = Mat4::identity();
            if (p >= 0 && static_cast<size_t>(p) < nn) {
                self(self, static_cast<size_t>(p));
                pl = nodes[p].fbx_rest_local;
                pw = nodes[p].fbx_rest_world;
            }
            nodes[idx].fbx_rest_world = nodes[idx].compute_fbx_world(
                pl, pw, nodes[idx].lcl_t, nodes[idx].lcl_r, nodes[idx].lcl_s, &nodes[idx].fbx_rest_local);
            done[idx] = 1;
        };
        for (size_t i = 0; i < nn; ++i) resolve_rest(resolve_rest, i);

        // Record BindPose matrices if present
        for (auto& sn : nodes) {
            auto bp = bind_pose_by_node_id.find(sn.id);
            if (bp != bind_pose_by_node_id.end()) {
                sn.has_bind_pose = true;
                sn.bind_pose_world = bp->second;
            }
        }
    }

    // Apply mesh GeometricTranslation/Rotation/Scaling to rest geometry (matches FBXLoader.js line 1812)
    for (auto& md : meshes) {
        if (md.model_node_idx >= 0 && static_cast<size_t>(md.model_node_idx) < nodes.size()) {
            Mat4 gm = nodes[md.model_node_idx].geom_matrix();
            Mat4 nmat = gm.extract_rotation();
            for (auto& cp : md.ctrl_points) cp = gm.transform_point(cp);
            for (auto& rp : md.rest_positions) rp = gm.transform_point(rp);
            for (auto& rn : md.rest_normals) rn = normalize(nmat.transform_dir(rn));
        }
    }

    // Bind Clusters to Meshes
    for (const auto& kv : clusters) {
        const RawCluster& rc = kv.second;
        auto it_m = cluster_to_mesh.find(rc.id);
        auto it_b = cluster_to_bone.find(rc.id);
        if (it_m == cluster_to_mesh.end() || it_b == cluster_to_bone.end()) continue;

        MeshData& md = meshes[it_m->second];
        int bone_node_idx = it_b->second;
        int local_cluster_idx = static_cast<int>(md.cluster_bone_nodes.size());
        md.cluster_bone_nodes.push_back(bone_node_idx);

        Mat4 tlink = rc.has_transform_link ? rc.transform_link : nodes[bone_node_idx].fbx_rest_world;
        Mat4 mesh_bind = (md.model_node_idx >= 0 && static_cast<size_t>(md.model_node_idx) < nodes.size())
            ? nodes[md.model_node_idx].fbx_rest_world
            : (rc.has_transform ? rc.transform : Mat4::identity());

        md.cluster_transform_links.push_back(tlink);
        md.cluster_inv_binds.push_back(inverse_mat4(tlink) * mesh_bind);
        md.has_skin = true;

        size_t n = std::min(rc.indexes.size(), rc.weights.size());
        for (size_t i = 0; i < n; ++i) {
            int64_t cp = rc.indexes[i];
            if (cp >= 0 && static_cast<size_t>(cp) < md.ctrl_skins.size()) {
                md.ctrl_skins[static_cast<size_t>(cp)].add(local_cluster_idx, static_cast<float>(rc.weights[i]));
            }
        }
    }
    for (auto& md : meshes) {
        for (auto& sk : md.ctrl_skins) sk.normalize();
        md.skinned_pos.resize(md.rest_positions.size() * 3, 0.0f);
        md.skinned_norm.resize(md.rest_normals.size() * 3, 0.0f);
        total_tris += static_cast<int>(md.indices.size() / 3);
    }

    // Build Animation Clips
    std::unordered_map<int64_t, size_t> stack_to_clip_idx;
    for (const auto& kv : anim_stacks) {
        AnimClip clip;
        clip.name = kv.second.name.empty() ? "Take" : kv.second.name;
        clip.duration = std::max(0.0, kv.second.duration);
        stack_to_clip_idx[kv.first] = clips.size();
        clips.push_back(std::move(clip));
    }

    // Group CurveNodes per (clip, target_node_idx)
    struct TrackBuild {
        AnimTrack track;
    };
    std::unordered_map<uint64_t, AnimTrack> clip_node_tracks;

    for (const auto& kv : cn_to_model) {
        int64_t cn_id = kv.first;
        const CurveNodeLink& link = kv.second;
        auto it_layer = cn_to_layer.find(cn_id);
        if (it_layer == cn_to_layer.end()) continue;
        auto it_stack = layer_to_stack.find(it_layer->second);
        if (it_stack == layer_to_stack.end()) continue;
        auto it_clip = stack_to_clip_idx.find(it_stack->second);
        if (it_clip == stack_to_clip_idx.end()) continue;

        uint64_t key = (static_cast<uint64_t>(it_clip->second) << 32) | static_cast<uint32_t>(link.node_idx);
        AnimTrack& tr = clip_node_tracks[key];
        tr.node_idx = link.node_idx;
        tr.target_node_name = nodes[link.node_idx].name;

        const RawAnimCurveNode& def = curve_nodes[cn_id];
        const SceneNode& sn = nodes[link.node_idx];
        auto assign_axis = [&](AnimCurve& cx, AnimCurve& cy, AnimCurve& cz, const Vec3& node_fallback) {
            Vec3 base{
                def.has_x ? def.default_v.x : node_fallback.x,
                def.has_y ? def.default_v.y : node_fallback.y,
                def.has_z ? def.default_v.z : node_fallback.z
            };
            cx.values = {base.x};
            cx.times = {0.0};
            cy.values = {base.y};
            cy.times = {0.0};
            cz.values = {base.z};
            cz.times = {0.0};
            auto it_cs = cn_curves.find(cn_id);
            if (it_cs == cn_curves.end()) return;
            for (const auto& cl : it_cs->second) {
                const AnimCurve& ac = anim_curves[cl.curve_id];
                if (ac.times.empty()) continue;
                if (cl.axis == "d|X") cx = ac;
                else if (cl.axis == "d|Y") cy = ac;
                else if (cl.axis == "d|Z") cz = ac;
                clips[it_clip->second].duration = std::max(clips[it_clip->second].duration, ac.times.back());
            }
        };

        if (link.prop == "Lcl Translation") {
            tr.has_t = true;
            assign_axis(tr.tx, tr.ty, tr.tz, sn.lcl_t);
        } else if (link.prop == "Lcl Rotation") {
            tr.has_r = true;
            assign_axis(tr.rx, tr.ry, tr.rz, sn.lcl_r);
        } else if (link.prop == "Lcl Scaling") {
            tr.has_s = true;
            assign_axis(tr.sx, tr.sy, tr.sz, sn.lcl_s);
        }
    }

    for (auto& kv : clip_node_tracks) {
        size_t cidx = static_cast<size_t>(kv.first >> 32);
        clips[cidx].tracks.push_back(std::move(kv.second));
    }

    // Build bone edges & count bones
    for (int i = 0; i < static_cast<int>(nodes.size()); ++i) {
        if (nodes[i].is_bone) total_bones++;
        if (nodes[i].parent_idx >= 0) {
            if (nodes[i].is_bone || meshes.empty()) {
                bone_edges.push_back({nodes[i].parent_idx, i});
            }
        }
    }

    world_mats.resize(nodes.size(), Mat4::identity());
    bone_positions.resize(nodes.size());

    evaluate(clips.empty() ? nullptr : &clips[0], 0.0);
    compute_bounds();
    return true;
}

void FbxScene::evaluate(const AnimClip* clip, double time_sec) {
    size_t n = nodes.size();
    if (n == 0) return;

    std::vector<Vec3> node_t(n), node_r(n), node_s(n);
    for (size_t i = 0; i < n; ++i) {
        node_t[i] = nodes[i].lcl_t;
        node_r[i] = nodes[i].lcl_r;
        node_s[i] = nodes[i].lcl_s;
    }

    if (clip) {
        for (const auto& tr : clip->tracks) {
            if (tr.node_idx < 0 || static_cast<size_t>(tr.node_idx) >= n) continue;
            const SceneNode& sn = nodes[tr.node_idx];
            if (tr.has_t) node_t[tr.node_idx] = {tr.tx.sample(time_sec, sn.lcl_t.x), tr.ty.sample(time_sec, sn.lcl_t.y), tr.tz.sample(time_sec, sn.lcl_t.z)};
            if (tr.has_r) node_r[tr.node_idx] = {tr.rx.sample(time_sec, sn.lcl_r.x), tr.ry.sample(time_sec, sn.lcl_r.y), tr.rz.sample(time_sec, sn.lcl_r.z)};
            if (tr.has_s) node_s[tr.node_idx] = {tr.sx.sample(time_sec, sn.lcl_s.x), tr.sy.sample(time_sec, sn.lcl_s.y), tr.sz.sample(time_sec, sn.lcl_s.z)};
        }
    }

    // Evaluate in FBX space using generateTransform parity, then apply root_correction (UpAxis)
    std::vector<Mat4> fbx_locals(n, Mat4::identity());
    std::vector<Mat4> fbx_worlds(n, Mat4::identity());
    std::vector<uint8_t> done(n, 0);
    auto resolve = [&](auto& self, size_t idx) -> void {
        if (done[idx]) return;
        int p = nodes[idx].parent_idx;
        Mat4 pl = Mat4::identity(), pw = Mat4::identity();
        if (p >= 0 && static_cast<size_t>(p) < n) {
            self(self, static_cast<size_t>(p));
            pl = fbx_locals[p];
            pw = fbx_worlds[p];
        }
        fbx_worlds[idx] = nodes[idx].compute_fbx_world(pl, pw, node_t[idx], node_r[idx], node_s[idx], &fbx_locals[idx]);
        done[idx] = 1;
    };
    for (size_t i = 0; i < n; ++i) resolve(resolve, i);

    for (size_t i = 0; i < n; ++i) {
        world_mats[i] = root_correction * fbx_worlds[i];
        bone_positions[i] = world_mats[i].get_translation();
    }

    // CPU Skinning / Mesh Transform
    for (auto& md : meshes) {
        Mat4 mesh_world = (md.model_node_idx >= 0 && static_cast<size_t>(md.model_node_idx) < n)
            ? world_mats[md.model_node_idx]
            : root_correction;

        if (!md.has_skin || md.cluster_bone_nodes.empty()) {
            for (size_t i = 0; i < md.rest_positions.size(); ++i) {
                Vec3 p = mesh_world.transform_point(md.rest_positions[i]);
                Vec3 nm = normalize(mesh_world.transform_dir(md.rest_normals[i]));
                md.skinned_pos[i * 3 + 0] = p.x;
                md.skinned_pos[i * 3 + 1] = p.y;
                md.skinned_pos[i * 3 + 2] = p.z;
                md.skinned_norm[i * 3 + 0] = nm.x;
                md.skinned_norm[i * 3 + 1] = nm.y;
                md.skinned_norm[i * 3 + 2] = nm.z;
            }
            continue;
        }

        std::vector<Mat4> cluster_mats(md.cluster_bone_nodes.size());
        for (size_t c = 0; c < md.cluster_bone_nodes.size(); ++c) {
            int bn = md.cluster_bone_nodes[c];
            Mat4 bw = (bn >= 0 && static_cast<size_t>(bn) < n) ? world_mats[bn] : root_correction;
            cluster_mats[c] = bw * md.cluster_inv_binds[c];
        }

        // Pre-skin control points once per frame (fast even for split normals!)
        std::vector<Vec3> cp_pos(md.ctrl_points.size());
        std::vector<Mat4> cp_mat(md.ctrl_points.size());
        for (size_t cp = 0; cp < md.ctrl_points.size(); ++cp) {
            const SkinInfluence& sk = md.ctrl_skins[cp];
            if (sk.bones[0] == -1) {
                cp_mat[cp] = mesh_world;
            } else {
                Mat4 accum{};
                for (int k = 0; k < 4; ++k) {
                    if (sk.bones[k] >= 0 && sk.weights[k] > 0.0f) {
                        const Mat4& cm = cluster_mats[sk.bones[k]];
                        float w = sk.weights[k];
                        for (int m = 0; m < 16; ++m) accum.m[m] += cm.m[m] * w;
                    }
                }
                cp_mat[cp] = accum;
            }
            cp_pos[cp] = cp_mat[cp].transform_point(md.ctrl_points[cp]);
        }

        for (size_t i = 0; i < md.rest_positions.size(); ++i) {
            int cp = md.vert_to_ctrl[i];
            const Vec3& p = cp_pos[cp];
            Vec3 nm = normalize(cp_mat[cp].transform_dir(md.rest_normals[i]));
            md.skinned_pos[i * 3 + 0] = p.x;
            md.skinned_pos[i * 3 + 1] = p.y;
            md.skinned_pos[i * 3 + 2] = p.z;
            md.skinned_norm[i * 3 + 0] = nm.x;
            md.skinned_norm[i * 3 + 1] = nm.y;
            md.skinned_norm[i * 3 + 2] = nm.z;
        }
    }
}

void FbxScene::compute_bounds() {
    bool any = false;
    Vec3 mn{1e30f, 1e30f, 1e30f};
    Vec3 mx{-1e30f, -1e30f, -1e30f};
    auto expand = [&](const Vec3& p) {
        any = true;
        mn.x = std::min(mn.x, p.x); mn.y = std::min(mn.y, p.y); mn.z = std::min(mn.z, p.z);
        mx.x = std::max(mx.x, p.x); mx.y = std::max(mx.y, p.y); mx.z = std::max(mx.z, p.z);
    };

    for (const auto& md : meshes) {
        for (size_t i = 0; i + 2 < md.skinned_pos.size(); i += 3) {
            expand({md.skinned_pos[i], md.skinned_pos[i + 1], md.skinned_pos[i + 2]});
        }
    }
    if (!any) {
        for (size_t i = 0; i < nodes.size(); ++i) {
            if (nodes[i].is_bone || nodes[i].parent_idx >= 0) {
                expand(bone_positions[i]);
            }
        }
    }
    if (!any) {
        bounds_min = {-1, 0, -1};
        bounds_max = {1, 2, 1};
    } else {
        bounds_min = mn;
        bounds_max = mx;
    }
}

std::vector<AnimClip> FbxScene::bind_external_clips(const FbxScene& anim_src) const {
    std::unordered_map<std::string, int> exact_map;
    std::unordered_map<std::string, int> norm_map;
    for (int i = 0; i < static_cast<int>(nodes.size()); ++i) {
        if (!nodes[i].name.empty()) {
            exact_map.emplace(nodes[i].name, i);
            std::string nk = normalize_bone_key(nodes[i].name);
            if (!nk.empty()) norm_map.emplace(nk, i);
        }
    }

    std::vector<AnimClip> out;
    for (const auto& src_clip : anim_src.clips) {
        AnimClip bound = src_clip;
        for (auto& tr : bound.tracks) {
            auto it = exact_map.find(tr.target_node_name);
            if (it != exact_map.end()) {
                tr.node_idx = it->second;
            } else {
                auto nit = norm_map.find(normalize_bone_key(tr.target_node_name));
                tr.node_idx = (nit != norm_map.end()) ? nit->second : -1;
            }
        }
        out.push_back(std::move(bound));
    }
    return out;
}

} // namespace fbxv
