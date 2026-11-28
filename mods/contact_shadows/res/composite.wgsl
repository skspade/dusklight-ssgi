// Contact Shadows - fullscreen multiply composite of the Bend screen-space shadow term.
//
// Drawn into the scene pass right after the opaque world (GFX_STAGE_SCENE_AFTER_OPAQUE), so the
// translucent lists, Deferred Fog's pass and the game's bloom layer over an already-shadowed
// world. The visibility texture (1 = lit) comes from res/bend_sss.wgsl and matches the depth
// snapshot's dimensions. Reversed-Z: sky / cleared pixels have depth 0 and are never shadowed.

// Mirror of CompositeUniforms in src/mod.cpp (keep byte layouts identical; 656 bytes).
struct Uniforms {
    world_from_proj: mat4x4f,  // scene depth unproject (CameraService)
    camera_eye: vec3f,
    strength: f32,             // final darkening amount, horizon fade and moon scale baked in
    tint: vec3f,               // skylight colour, peak-normalized (only shifts hue)
    tint_strength: f32,        // 0 = neutral grey shadow, 1 = full sky tint
    light_view: vec3f,         // direction toward the light, view space (authored-normal space)
    facing_band: f32,          // n.l width over which a surface turns from unshadowed to shadowed
    fade_start: f32,           // world units; full strength below this camera distance
    fade_end: f32,             // world units; gone beyond this camera distance
    debug_mode: u32,           // 0 = composite, 1 = applied shadow, 2 = edge mask, 3 = raw trace,
                               // 4 = light markers
    has_normals: u32,          // 1 = scene_normal is the authored normal snapshot
    marker_count: u32,         // light markers (debug_mode 4)
    marker_pad0: u32,
    marker_pad1: u32,
    marker_pad2: u32,
    markers: array<vec4f, 16>,      // pixel x, pixel y, core radius px, reach radius px
    marker_info: array<vec4f, 16>,  // colour rgb, light NDC depth (reversed-Z)
}

@group(0) @binding(0) var scene_depth: texture_2d<f32>;
@group(0) @binding(1) var screen_shadow: texture_2d<f32>;
@group(0) @binding(2) var<uniform> uniforms: Uniforms;
// GfxService's normal snapshot: view space, encoded xyz * 0.5 + 0.5, alpha 1 where usable. The
// depth view stands in when there is none (has_normals = 0; never read then).
@group(0) @binding(3) var scene_normal: texture_2d<f32>;
// Colour snapshot for the Light Markers view; the depth view stands in otherwise (never read then).
@group(0) @binding(4) var scene_color: texture_2d<f32>;

// Light Markers: the game's point lights over a dimmed scene. A filled disc is a light in front of
// the geometry at its pixel, a ring one hidden behind it; the thin circle is its reach (power).
fn light_markers(uv: vec2f) -> vec4f {
    let size = vec2i(textureDimensions(scene_color));
    var rgb = textureLoad(scene_color, texel_at(uv, size), 0).rgb * 0.45;
    let pixel = uv * vec2f(size);
    let depth_size = vec2i(textureDimensions(scene_depth));
    for (var i = 0u; i < min(uniforms.marker_count, 16u); i++) {
        let m = uniforms.markers[i];
        let info = uniforms.marker_info[i];
        let d = distance(pixel, m.xy);
        let scene = textureLoad(scene_depth,
            clamp(vec2i(m.xy), vec2i(0), depth_size - 1i), 0).r;
        let hidden = scene > info.w;
        if abs(d - m.w) < 1.5 {
            rgb = mix(rgb, info.rgb, 0.7);
        }
        if hidden {
            if abs(d - m.z) < 2.5 {
                rgb = info.rgb;
            }
        } else if d < m.z {
            rgb = select(info.rgb, vec3f(1.0), d < m.z * 0.4);
        }
    }
    return vec4f(rgb, 1.0);
}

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
    if uniforms.debug_mode == 4u {
        return light_markers(in.uv);
    }
    let visibility = textureLoad(
        screen_shadow, texel_at(in.uv, vec2i(textureDimensions(screen_shadow))), 0).r;
    if uniforms.debug_mode == 2u || uniforms.debug_mode == 3u {
        return vec4f(visibility, visibility, visibility, 1.0);
    }
    let depth = textureLoad(
        scene_depth, texel_at(in.uv, vec2i(textureDimensions(scene_depth))), 0).r;
    if depth <= 0.0 {
        return vec4f(1.0);
    }
    // Only surfaces facing the light receive the cast shadow. A surface facing away is already in
    // its own (attached) shadow, which the game's baked lighting accounts for; the trace would
    // darken all of it, and backlit views would lose every camera-facing wall.
    var facing = 1.0;
    if uniforms.has_normals != 0u {
        let encoded = textureLoad(
            scene_normal, texel_at(in.uv, vec2i(textureDimensions(scene_normal))), 0);
        if encoded.w >= 0.5 {
            let n = normalize(encoded.xyz * 2.0 - 1.0);
            facing = smoothstep(0.0, uniforms.facing_band, dot(n, uniforms.light_view));
        }
    }
    let ndc = vec4f(in.uv.x * 2.0 - 1.0, 1.0 - 2.0 * in.uv.y, depth, 1.0);
    let world4 = uniforms.world_from_proj * ndc;
    let distance = length(world4.xyz / world4.w - uniforms.camera_eye);
    let fade = 1.0 - smoothstep(
        uniforms.fade_start, max(uniforms.fade_end, uniforms.fade_start + 1.0), distance);
    let occlusion = saturate(1.0 - visibility) * fade * facing;
    if uniforms.debug_mode == 1u {
        let applied = 1.0 - uniforms.strength * occlusion;
        return vec4f(applied, applied, applied, 1.0);
    }
    let value = 1.0 - uniforms.strength * occlusion;
    // Bend the multiply toward the sky colour in proportion to the shadow, so it reads as skylit
    // rather than grey. The tint is peak-normalized, so this never brightens.
    let tinted = mix(vec3f(1.0), uniforms.tint, occlusion * uniforms.tint_strength);
    return vec4f(vec3f(value) * tinted, 1.0);
}
