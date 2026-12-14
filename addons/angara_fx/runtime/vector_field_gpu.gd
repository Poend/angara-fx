@tool
extends NBNativeVectorFieldGPU
## Native RGBA16F volume and linear sampler, matching Niagara's GPU vector-field DI.
## Callers own the returned RIDs and must free them on the same RenderingDevice.
const SAMPLE_GLSL: String = """
vec3 nb_sample_vector_field(sampler3D field_texture, vec3 origin, float scale, vec3 bounds_min, vec3 bounds_max) {
    precise vec3 uv = fma(origin, vec3(scale), -bounds_min) * (vec3(1.0) / (bounds_max - bounds_min));
    return textureLod(field_texture, uv, 0.0).xyz;
}
"""

