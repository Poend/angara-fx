#include "grid_gas_colliders.h"
#include "effect_controller.h"
#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/classes/rd_uniform.hpp>
#include <algorithm>
#include <cstring>
#include <numeric>

namespace godot::nbgrid {
namespace {
struct BoundsNode {
    float low[3];
    int32_t escape;
    float high[3];
    int32_t primitive;
};
static_assert(sizeof(BoundsNode) == 32 && sizeof(GasCollider) == 144);

// Depth-first layout lets a GPU lane skip a whole subtree without a traversal stack.
void append_subtree(std::vector<BoundsNode> &nodes, std::vector<int> &order, const std::vector<AABB> &bounds,
                    int begin, int end) {
    const int current = int(nodes.size());
    nodes.emplace_back();
    AABB box = bounds[order[begin]];
    for (int i = begin + 1; i < end; ++i)
        box = box.merge(bounds[order[i]]);
    const Vector3 high = box.get_end();
    for (int axis = 0; axis < 3; ++axis) {
        nodes[current].low[axis] = box.position[axis];
        nodes[current].high[axis] = high[axis];
    }
    nodes[current].primitive = -1;
    if (end - begin == 1) {
        nodes[current].primitive = order[begin];
    } else {
        const int mid = begin + (end - begin) / 2;
        const int axis = box.get_longest_axis_index();
        std::nth_element(order.begin() + begin, order.begin() + mid, order.begin() + end, [&](int a, int b) {
            return bounds[a].get_center()[axis] < bounds[b].get_center()[axis];
        });
        append_subtree(nodes, order, bounds, begin, mid);
        append_subtree(nodes, order, bounds, mid, end);
    }
    nodes[current].escape = int(nodes.size());
}
} // namespace

String GasColliderIndex::prepare(RenderingDevice *rd, RID shader, bool matched,
                                 const std::vector<GasCollider> &shapes, const std::vector<AABB> &bounds,
                                 const std::vector<PackedByteArray> &masks) {
    const int64_t row_bytes = int64_t(shapes.size()) * sizeof(GasCollider);
    const bool layout_changed = row_bytes != last_rows.size();
    const bool masks_changed = layout_changed || masks.size() != last_masks.size() ||
        !std::equal(masks.begin(), masks.end(), last_masks.begin(), [](const auto &a,const auto &b){return a.ptr()==b.ptr();});
    const bool changed = masks_changed || std::memcmp(last_rows.ptr(), shapes.data(), row_bytes) != 0;
    if (changed) {
        std::vector<int> order(shapes.size());
        std::iota(order.begin(), order.end(), 0);
        std::vector<BoundsNode> nodes;
        nodes.reserve(2 * shapes.size() - 1);
        append_subtree(nodes, order, bounds, 0, int(shapes.size()));
        const int64_t node_bytes = int64_t(nodes.size()) * sizeof(BoundsNode);
        PackedByteArray upload;
        if (upload.resize(node_bytes + row_bytes) != OK)
            return "Could not allocate Gas3D collider upload.";
        memcpy(upload.ptrw(), nodes.data(), node_bytes);
        memcpy(upload.ptrw() + node_bytes, shapes.data(), row_bytes);
        int64_t bytes = upload.size();
        for (const auto &mask : masks) bytes += mask.size();
        const bool allocate = capacity < bytes;
        if (allocate) {
            clear(rd);
            buffer = rd->storage_buffer_create(bytes);
            if (!buffer.is_valid()) return "Could not allocate Gas3D collider buffer.";
            capacity = bytes;
        }
        if (rd->buffer_update(buffer, 0, upload.size(), upload) != OK) {
            return "Could not update Gas3D collider buffer.";
        }
        if (allocate || masks_changed) {
            int64_t offset = upload.size();
            for (const auto &mask : masks) {
                if (rd->buffer_update(buffer,offset,mask.size(),mask)!=OK) return "Could not upload Gas3D mesh occupancy.";
                offset += mask.size();
            }
            last_masks = masks;
        }
        if (last_rows.resize(row_bytes) != OK) return "Could not cache Gas3D collider rows.";
        memcpy(last_rows.ptrw(), shapes.data(), row_bytes);
    }
    if (!sets[matched].is_valid()) {
        Ref<RDUniform> binding;
        binding.instantiate();
        binding->set_uniform_type(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER);
        binding->set_binding(0);
        binding->add_id(buffer);
        TypedArray<RDUniform> uniforms;
        uniforms.append(binding);
        sets[matched] = rd->uniform_set_create(uniforms, shader, 1);
        if (!sets[matched].is_valid()) return "Could not bind Gas3D collider buffer.";
    }
    return "";
}

void GasColliderIndex::clear(RenderingDevice *rd) {
    for (RID &set : sets) {
        if (set.is_valid() && rd->uniform_set_is_valid(set)) rd->free_rid(set);
        set = RID();
    }
    if (buffer.is_valid()) rd->free_rid(buffer);
    buffer = RID();
    capacity = 0;
    last_rows.clear();
    last_masks.clear();
}
} // namespace godot::nbgrid

namespace godot {
Dictionary NBNativeEffectController::bake_fluid_mesh(const PackedVector3Array &faces) {
    if (faces.is_empty() || faces.size()%3 != 0) return {};
    const Vector3 *points = faces.ptr();
    AABB box(points[0], Vector3());
    for (int64_t i=0; i<faces.size(); ++i) {
        if (!points[i].is_finite()) return {};
        box.expand_to(points[i]);
    }
    if (!box.has_volume()) return {};
    // A mesh owns one local bit field regardless of instance scale or rotation.
    // Intersect triangles only on the scanlines covered by their yz projection.
    const Vector3 size = box.size;
    const double pitch = size[size.max_axis_index()] / 160.;
    Vector3i dims;
    for (int a=0; a<3; ++a) dims[a]=std::clamp(int(std::ceil(size[a]/pitch)), 2, 160);
    const Vector3 step = size / Vector3(dims);
    std::vector<std::vector<double>> lines(dims.y*dims.z);
    auto edge = [](const Vector3 &a, const Vector3 &b, double y, double z) -> double {
        return (double(b.y)-a.y)*(z-a.z)-(double(b.z)-a.z)*(y-a.y);
    };
    auto accept = [](double value, const Vector3 &a, const Vector3 &b) {
        return value>0 || (value==0 && (a.z<b.z || (a.z==b.z && a.y>b.y)));
    };
    for (int64_t i=0; i<faces.size(); i+=3) {
        Vector3 a=(points[i]-box.position)/step, b=(points[i+1]-box.position)/step, c=(points[i+2]-box.position)/step;
        double area=edge(a,b,c.y,c.z);
        if (area==0) continue;
        if (area<0) {std::swap(b,c); area=-area;}
        const Vector3 lo=a.min(b).min(c), hi=a.max(b).max(c);
        for (int z=std::max(0,int(std::ceil(lo.z-.5))); z<dims.z && z+.5<=hi.z; ++z) {
            for (int y=std::max(0,int(std::ceil(lo.y-.5))); y<dims.y && y+.5<=hi.y; ++y) {
                const double w0=edge(b,c,y+.5,z+.5), w1=edge(c,a,y+.5,z+.5), w2=edge(a,b,y+.5,z+.5);
                if (accept(w0,b,c) && accept(w1,c,a) && accept(w2,a,b))
                    lines[z*dims.y+y].push_back((a.x*w0+b.x*w1+c.x*w2)/area);
            }
        }
    }
    PackedByteArray bits;
    if (bits.resize(16*((dims.x*dims.y*dims.z+127)/128))!=OK) return {};
    bits.fill(0);
    uint8_t *data=bits.ptrw();
    bool occupied=false;
    for (int line=0;line<int(lines.size());++line) {
        auto &cuts=lines[line];
        if (cuts.size()<2 || cuts.size()%2) continue;
        std::sort(cuts.begin(),cuts.end());
        for (size_t j=0;j<cuts.size();j+=2) {
            const int lo=std::max(0,int(std::ceil(cuts[j]-.5)));
            const int hi=std::min(dims.x,int(std::ceil(cuts[j+1]-.5)));
            for(int x=lo;x<hi;++x) {
                const int bit=line*dims.x+x;
                data[bit>>3] |= uint8_t(1u<<(bit&7));
                occupied=true;
            }
        }
    }
    if (!occupied) return {};
    Dictionary result;
    result["center"]=box.get_center();
    result["extents"]=size*50.f; // Gas collider rows use centimetres for shape-space positions.
    result["dims"]=dims;
    result["mask"]=bits;
    return result;
}

bool NBNativeEffectController::stationary_fluid_shapes_match(const Dictionary &previous, const Transform3D &to_player) {
    static const StringName xf("xf"), shape_key("shape"), size_key("size"), disabled("disabled");
    static const StringName radius("radius"), height("height"), kind("kind");
    const Array ids = previous.keys();
    for (int i=0;i<ids.size();++i) {
        const Variant &id = ids[i];
        auto *node = Object::cast_to<Node3D>(ObjectDB::get_instance(uint64_t(int64_t(id))));
        if (!node || !node->is_inside_tree() || bool(node->get(disabled))) return false;
        const Dictionary state = previous[id];
        if (to_player * node->get_global_transform() != Transform3D(state[xf])) return false;
        const Ref<Resource> current = node->get(shape_key);
        if (current.is_null() || current.ptr() != static_cast<Object *>(state[shape_key])) return false;
        Vector3 size;
        const StringName type = state[kind];
        if (type == StringName("box")) size = Vector3(current->get(size_key)) * 50.f;
        else {
            size.x = double(current->get(radius)) * 100.;
            if (type == StringName("capsule")) size.y = double(current->get(height)) * 50.;
        }
        if (size != Vector3(state[size_key])) return false;
    }
    return true;
}
} // namespace godot
