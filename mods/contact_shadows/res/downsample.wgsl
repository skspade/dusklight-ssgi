// Contact Shadows - depth downsample for the long-shadow trace.
//
// Point-samples the scene depth snapshot (R32Float, reversed-Z) at the centre texel of each
// scale x scale block into a low-resolution R32Float target. The long trace runs Bend's shader
// on this target, so its 60 samples span 60 x scale full-resolution pixels. Point sampling (not
// min/max) keeps each low-res texel a real surface depth, which the composite's depth-aware
// upsample compares against the full-resolution depth.

@group(0) @binding(0) var src_depth: texture_2d<f32>;
@group(0) @binding(1) var dst_depth: texture_storage_2d<r32float, write>;

@compute @workgroup_size(8, 8)
fn cs_main(@builtin(global_invocation_id) id: vec3u) {
    let dst_size = textureDimensions(dst_depth);
    if id.x >= dst_size.x || id.y >= dst_size.y {
        return;
    }
    let src_size = textureDimensions(src_depth);
    let scale = max(src_size / max(dst_size, vec2u(1u)), vec2u(1u));
    let texel = min(id.xy * scale + scale / 2u, src_size - 1u);
    let depth = textureLoad(src_depth, vec2i(texel), 0).r;
    textureStore(dst_depth, vec2i(id.xy), vec4f(depth, 0.0, 0.0, 0.0));
}
