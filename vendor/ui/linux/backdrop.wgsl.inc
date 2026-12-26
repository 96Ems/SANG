// Scene frost: the passes that shrink and blur what the host pre-pass drew, once per frame, for
// every box flagged QUAD_SCENE_FROST (dual filtering: down to 1/16, back up to 1/4).

@group(0) @binding(0) var src: texture_2d<f32>;
@group(0) @binding(1) var smp: sampler;

struct VOut {
    @builtin(position) pos: vec4<f32>,
    @location(0) uv: vec2<f32>,
}

@vertex
fn full_vs(@builtin(vertex_index) vid: u32) -> VOut {
    // One triangle covering the target.
    let p = vec2<f32>(f32((vid << 1u) & 2u), f32(vid & 2u));
    var out: VOut;
    out.pos = vec4<f32>(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);
    out.uv = p;
    return out;
}

fn tap(uv: vec2<f32>) -> vec3<f32> {
    return textureSampleLevel(src, smp, uv, 0.0).rgb;
}

// Full to quarter: four bilinear taps cover the 4x4 block under each destination texel.
@fragment
fn shrink_fs(in: VOut) -> @location(0) vec4<f32> {
    let t = 1.0 / vec2<f32>(textureDimensions(src));
    let c = tap(in.uv + vec2<f32>(-t.x, -t.y)) + tap(in.uv + vec2<f32>(t.x, -t.y))
        + tap(in.uv + vec2<f32>(-t.x, t.y)) + tap(in.uv + vec2<f32>(t.x, t.y));
    return vec4<f32>(c * 0.25, 1.0);
}

@fragment
fn down_fs(in: VOut) -> @location(0) vec4<f32> {
    let t = 1.5 / vec2<f32>(textureDimensions(src));
    var c = tap(in.uv) * 4.0;
    c += tap(in.uv + vec2<f32>(-t.x, -t.y));
    c += tap(in.uv + vec2<f32>(t.x, -t.y));
    c += tap(in.uv + vec2<f32>(-t.x, t.y));
    c += tap(in.uv + vec2<f32>(t.x, t.y));
    return vec4<f32>(c * 0.125, 1.0);
}

@fragment
fn up_fs(in: VOut) -> @location(0) vec4<f32> {
    let h = 0.8 / vec2<f32>(textureDimensions(src));
    var c = tap(in.uv + vec2<f32>(-2.0 * h.x, 0.0));
    c += tap(in.uv + vec2<f32>(2.0 * h.x, 0.0));
    c += tap(in.uv + vec2<f32>(0.0, -2.0 * h.y));
    c += tap(in.uv + vec2<f32>(0.0, 2.0 * h.y));
    c += tap(in.uv + vec2<f32>(-h.x, -h.y)) * 2.0;
    c += tap(in.uv + vec2<f32>(h.x, -h.y)) * 2.0;
    c += tap(in.uv + vec2<f32>(-h.x, h.y)) * 2.0;
    c += tap(in.uv + vec2<f32>(h.x, h.y)) * 2.0;
    return vec4<f32>(c / 12.0, 1.0);
}
