// Contact Shadows - fullscreen multiply composite of the Bend screen-space shadow term.
//
// Drawn into the scene pass right after the opaque world (GFX_STAGE_SCENE_AFTER_OPAQUE), so the
// translucent lists, Deferred Fog's pass and the game's bloom layer over an already-shadowed
// world. The visibility texture (1 = lit) comes from res/bend_sss.wgsl and matches the depth
// snapshot's dimensions. Reversed-Z: sky / cleared pixels have depth 0 and are never shadowed.

// Mirror of CompositeUniforms in src/mod.cpp (keep byte layouts identical; 800 bytes).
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
    view_from_world: mat4x4f,       // for point-light directions in the normals' (view) space
    point_lights: array<vec4f, 2>,  // world position, reach in world units (the game's mPow)
    point_params: array<vec4f, 2>,  // strength, traced (1/0), falloff start, falloff end (x reach)
    sun_active: u32,                // 1 = the sun/moon trace ran (screen_shadow is real)
    cycle_marker: u32,              // test cycle phase (debug_mode 5): white squares in the marker bar
    point_pad1: u32,
    point_pad2: u32,
}

@group(0) @binding(0) var scene_depth: texture_2d<f32>;
@group(0) @binding(1) var screen_shadow: texture_2d<f32>;
@group(0) @binding(2) var<uniform> uniforms: Uniforms;
// GfxService's normal snapshot: view space, encoded xyz * 0.5 + 0.5, alpha 1 where usable. The
// depth view stands in when there is none (has_normals = 0; never read then).
@group(0) @binding(3) var scene_normal: texture_2d<f32>;
// Colour snapshot for the Light Markers view; the depth view stands in otherwise (never read then).
@group(0) @binding(4) var scene_color: texture_2d<f32>;
// Point-light visibility (1 = lit) for the two traced torches/fires; the depth view stands in for
// a light that was not traced (point_params.y = 0; never read then).
@group(0) @binding(5) var point_shadow0: texture_2d<f32>;
@group(0) @binding(6) var point_shadow1: texture_2d<f32>;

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

fn load_visibility(index: u32, uv: vec2f) -> f32 {
    if index == 0u {
        return textureLoad(point_shadow0, texel_at(uv, vec2i(textureDimensions(point_shadow0))), 0).r;
    }
    return textureLoad(point_shadow1, texel_at(uv, vec2i(textureDimensions(point_shadow1))), 0).r;
}

// Test cycle marker (debug_mode 5): a black bar at the top centre with `cycle_marker` white
// 12-pixel squares; every other pixel is discarded.
fn cycle_marker_pixel(uv: vec2f) -> vec4f {
    let size = vec2f(textureDimensions(scene_depth));
    let p = uv * size - vec2f(size.x * 0.5 - 70.0, 0.0);
    if p.x < 0.0 || p.x >= 220.0 || p.y >= 24.0 {
        discard;
    }
    let q = p - vec2f(10.0, 6.0);
    let cell = u32(max(q.x, 0.0) / 24.0);
    let in_square = q.x >= 0.0 && q.y >= 0.0 && q.y < 12.0 && cell < uniforms.cycle_marker &&
        (q.x - f32(cell) * 24.0) < 12.0;
    return select(vec4f(0.0, 0.0, 0.0, 1.0), vec4f(1.0), in_square);
}

@fragment
fn fs_main(in: VertexOutput) -> @location(0) vec4f {
    if uniforms.debug_mode == 5u {
        return cycle_marker_pixel(in.uv);
    }
    if uniforms.debug_mode == 4u {
        return light_markers(in.uv);
    }
    let sun_visibility = select(1.0, textureLoad(
        screen_shadow, texel_at(in.uv, vec2i(textureDimensions(screen_shadow))), 0).r,
        uniforms.sun_active != 0u);
    // Edge Mask / Raw Trace: every trace that ran this frame, combined.
    if uniforms.debug_mode == 2u || uniforms.debug_mode == 3u {
        var v = sun_visibility;
        for (var i = 0u; i < 2u; i++) {
            if uniforms.point_params[i].y != 0.0 {
                v = min(v, load_visibility(i, in.uv));
            }
        }
        return vec4f(v, v, v, 1.0);
    }
    let depth = textureLoad(
        scene_depth, texel_at(in.uv, vec2i(textureDimensions(scene_depth))), 0).r;
    if depth <= 0.0 {
        return vec4f(1.0);
    }
    // Only surfaces facing a light receive its cast shadow. A surface facing away is already in
    // its own (attached) shadow, which the game's baked lighting accounts for; the trace would
    // darken all of it, and backlit views would lose every camera-facing wall.
    var n = vec3f(0.0);
    var has_n = false;
    if uniforms.has_normals != 0u {
        let encoded = textureLoad(
            scene_normal, texel_at(in.uv, vec2i(textureDimensions(scene_normal))), 0);
        if encoded.w >= 0.5 {
            n = normalize(encoded.xyz * 2.0 - 1.0);
            has_n = true;
        }
    }
    let ndc = vec4f(in.uv.x * 2.0 - 1.0, 1.0 - 2.0 * in.uv.y, depth, 1.0);
    let world4 = uniforms.world_from_proj * ndc;
    let world = world4.xyz / world4.w;
    let distance = length(world - uniforms.camera_eye);
    let fade = 1.0 - smoothstep(
        uniforms.fade_start, max(uniforms.fade_end, uniforms.fade_start + 1.0), distance);

    var sun_facing = 1.0;
    if has_n {
        sun_facing = smoothstep(0.0, uniforms.facing_band, dot(n, uniforms.light_view));
    }
    // Sun or moon: Strength (with horizon fade and moon scale) is 0 when it was not traced.
    let sun_term = uniforms.strength * saturate(1.0 - sun_visibility) * sun_facing;

    // Point lights: shadowed only within the light's reach, fading out over its outer half, and
    // only on surfaces turned toward that light.
    var point_term = 0.0;
    for (var i = 0u; i < 2u; i++) {
        let params = uniforms.point_params[i];
        if params.y == 0.0 {
            continue;
        }
        let light = uniforms.point_lights[i];
        let to_light = light.xyz - world;
        let light_distance = length(to_light);
        let reach = max(light.w, 1.0);
        let falloff = 1.0 - smoothstep(params.z * reach, params.w * reach, light_distance);
        if falloff <= 0.0 {
            continue;
        }
        var facing = 1.0;
        if has_n {
            let l_view = (uniforms.view_from_world *
                vec4f(to_light / max(light_distance, 1.0e-3), 0.0)).xyz;
            facing = smoothstep(0.0, uniforms.facing_band, dot(n, l_view));
        }
        let occluded = saturate(1.0 - load_visibility(i, in.uv));
        point_term = max(point_term, params.x * occluded * falloff * facing);
    }

    let darkening = max(sun_term, point_term) * fade;
    if uniforms.debug_mode == 1u {
        let applied = 1.0 - darkening;
        return vec4f(applied, applied, applied, 1.0);
    }
    // Bend the sun's shadow toward the sky colour, so it reads as skylit rather than grey. The
    // tint is peak-normalized, so this never brightens. Point-light shadows stay neutral.
    let tint_amount = saturate(sun_term * fade / max(uniforms.strength, 1.0e-3));
    let tinted = mix(vec3f(1.0), uniforms.tint, tint_amount * uniforms.tint_strength);
    return vec4f(vec3f(1.0 - darkening) * tinted, 1.0);
}
