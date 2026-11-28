// Contact Shadows - fullscreen multiply composite of the Bend screen-space shadow term.
//
// Drawn into the scene pass right after the opaque world (GFX_STAGE_SCENE_AFTER_OPAQUE), so the
// translucent lists, Deferred Fog's pass and the game's bloom layer over an already-shadowed
// world. The visibility texture (1 = lit) comes from res/bend_sss.wgsl and matches the depth
// snapshot's dimensions. Reversed-Z: sky / cleared pixels have depth 0 and are never shadowed.

// Mirror of CompositeUniforms in src/mod.cpp (keep byte layouts identical; 112 bytes).
struct Uniforms {
    world_from_proj: mat4x4f,  // scene depth unproject (CameraService)
    camera_eye: vec3f,
    strength: f32,             // final darkening amount, horizon fade and moon scale baked in
    tint: vec3f,               // skylight colour, peak-normalized (only shifts hue)
    tint_strength: f32,        // 0 = neutral grey shadow, 1 = full sky tint
    fade_start: f32,           // world units; full strength below this camera distance
    fade_end: f32,             // world units; gone beyond this camera distance
    debug_mode: u32,           // 0 = composite, 1 = visibility, 2 = edge mask
    _pad: u32,
}

@group(0) @binding(0) var scene_depth: texture_2d<f32>;
@group(0) @binding(1) var screen_shadow: texture_2d<f32>;
@group(0) @binding(2) var<uniform> uniforms: Uniforms;

struct VertexOutput {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
}

@vertex
fn vs_main(@builtin(vertex_index) index: u32) -> VertexOutput {
    var out: VertexOutput;
    let uv = vec2f(f32((index << 1u) & 2u), f32(index & 2u));
    out.position = vec4f(uv * vec2f(2.0, -2.0) + vec2f(-1.0, 1.0), 0.0, 1.0);
    out.uv = uv;
    return out;
}

fn texel_at(uv: vec2f, size: vec2i) -> vec2i {
    return clamp(vec2i(uv * vec2f(size)), vec2i(0), size - 1i);
}

@fragment
fn fs_main(in: VertexOutput) -> @location(0) vec4f {
    let visibility = textureLoad(
        screen_shadow, texel_at(in.uv, vec2i(textureDimensions(screen_shadow))), 0).r;
    if uniforms.debug_mode != 0u {
        return vec4f(visibility, visibility, visibility, 1.0);
    }
    let depth = textureLoad(
        scene_depth, texel_at(in.uv, vec2i(textureDimensions(scene_depth))), 0).r;
    if depth <= 0.0 {
        return vec4f(1.0);
    }
    let ndc = vec4f(in.uv.x * 2.0 - 1.0, 1.0 - 2.0 * in.uv.y, depth, 1.0);
    let world4 = uniforms.world_from_proj * ndc;
    let distance = length(world4.xyz / world4.w - uniforms.camera_eye);
    let fade = 1.0 - smoothstep(
        uniforms.fade_start, max(uniforms.fade_end, uniforms.fade_start + 1.0), distance);
    let occlusion = saturate(1.0 - visibility) * fade;
    let value = 1.0 - uniforms.strength * occlusion;
    // Bend the multiply toward the sky colour in proportion to the shadow, so it reads as skylit
    // rather than grey. The tint is peak-normalized, so this never brightens.
    let tinted = mix(vec3f(1.0), uniforms.tint, occlusion * uniforms.tint_strength);
    return vec4f(vec3f(value) * tinted, 1.0);
}
