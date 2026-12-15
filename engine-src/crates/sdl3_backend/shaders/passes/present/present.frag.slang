#language slang 2026

import screen_space;
import filter;
import crt;
import composite;
import transform;

struct PresentUniforms {
    float2 output_size;
    float2 source_size;
    float2 source_used_size;
    float2 source_max_size;
    uint scale_mode;
    uint is_srgb_swapchain;
    uint composite_phase;
    // Packed CRT parameters (CrtParams::pack in sdl3_backend): scan percent
    // in bits 0..7, curve percent in bits 7..14, mask/glow/vignette in
    // bits 14/15/16. Occupies the former padding word.
    uint crt_params;
    float4 luma_weights[7];
    float4 chroma_weights[7];
}

static const uint SCALE_MODE_NEAREST = 0;
static const uint SCALE_MODE_BILINEAR = 1;
static const uint SCALE_MODE_PIXELART = 2;
static const uint SCALE_MODE_CRT = 3;
static const uint SCALE_MODE_CRT_COMPOSITE = 4;

// Bindings follow the SDL3 GPU binding convention of a fragment shader.
//
// Reference: https://wiki.libsdl.org/SDL3/SDL_CreateGPUShader
[[vk::binding(0, 2)]] Sampler2D native_nearest : register(t0, space2) : register(s0, space2);
[[vk::binding(1, 2)]] Sampler2D native_linear : register(t1, space2) : register(s1, space2);
[[vk::binding(0, 3)]] ConstantBuffer<PresentUniforms> uniforms : register(b0, space3);

[[shader("pixel")]]
float4 fs_main(FullscreenVertex input) : SV_Target {
    let output_size = max(uniforms.output_size, float2(1.0, 1.0));
    let source_size = max(uniforms.source_size, float2(1.0, 1.0));
    let source_used_size = max(uniforms.source_used_size, float2(1.0, 1.0));
    let source_max_size = max(uniforms.source_max_size, float2(1.0, 1.0));
    let source_max_size_inv = 1.0 / source_max_size;

    // Aspect-correct letterbox/pillarbox inside output_size.
    let source_aspect = source_size.x / source_size.y;
    let output_aspect = output_size.x / output_size.y;

    var rect_size: float2;
    if (output_aspect > source_aspect) {
        rect_size = float2(output_size.y * source_aspect, output_size.y);
    } else {
        rect_size = float2(output_size.x, output_size.x / source_aspect);
    }
    let rect_offset = (output_size - rect_size) * 0.5;

    // Swapchain pixel coord from full-screen-triangle UV.
    let pixel_coord = input.uv * output_size;
    let local_pixel = pixel_coord - rect_offset;

    if (any(local_pixel < float2(0.0)) || any(local_pixel >= rect_size)) {
        // Retro letterbox / side-bar fill: deep coffee sRGB 26, 17, 11,
        // the same bars as RetroDOS and RetroPC98 (fullscreen
        // 1920x1080: 240-pixel coffee bars beside the central
        // 1440x1080 4:3 picture; a widened window likewise). Returned
        // in the same space as the picture below: linear for an sRGB
        // swapchain, which the hardware encodes, sRGB-encoded for the
        // SDR fallback. CRT curvature corners inside the rectangle
        // stay black, further down.
        let fill_srgb = float3(26.0, 17.0, 11.0) / 255.0;
        let fill = uniforms.is_srgb_swapchain != 0
            ? color::srgb_to_linear(fill_srgb)
            : fill_srgb;
        return float4(fill, 1.0);
    }

    // Region UV is [0, 1] over the visible letterbox area.
    var region_uv = local_pixel / rect_size;

    // Retro CRT parameters (SSF2T-style F2 settings).
    let crt_scan = float(uniforms.crt_params & 0x7Fu) / 100.0;
    let crt_curve = float((uniforms.crt_params >> 7) & 0x7Fu) / 100.0;
    let crt_mask = ((uniforms.crt_params >> 14) & 1u) != 0u;
    let crt_glow = ((uniforms.crt_params >> 15) & 1u) != 0u;
    let crt_vignette = ((uniforms.crt_params >> 16) & 1u) != 0u;
    let is_crt = uniforms.scale_mode == SCALE_MODE_CRT
        || uniforms.scale_mode == SCALE_MODE_CRT_COMPOSITE;
    let centered = region_uv * 2.0 - 1.0;

    // Barrel curvature: the picture bulges like a CRT face. 30% is the
    // Retro default. The curved coordinates are scaled back by 1/(1+k)
    // so the picture edges stay inside the tube: without the
    // compensation the top and bottom rows near the corners map
    // outside [0, 1] and are deleted (Chang, 2026-12-15: 1UP / HIGH
    // SCORE cut off at the top in windowed mode). The compensation is
    // symmetric, so the bottom edge is preserved exactly like the top;
    // only the corners keep the black tube falloff.
    if (is_crt && crt_curve > 0.0) {
        let k = crt_curve * 0.10;
        let curved = float2(
            centered.x * (1.0 + k * centered.y * centered.y),
            centered.y * (1.0 + k * centered.x * centered.x)) / (1.0 + k);
        region_uv = curved * 0.5 + 0.5;
        if (any(region_uv < float2(0.0)) || any(region_uv > float2(1.0))) {
            return float4(0.0, 0.0, 0.0, 1.0);
        }
    }

    // Texture UV maps the visible source into the top-left area of the
    // backing texture. Unused rows/columns may contain stale pixels.
    let tex_uv = region_uv * (source_used_size / source_max_size);

    var rgb: float3;

    switch (uniforms.scale_mode) {
    case SCALE_MODE_NEAREST:
        rgb = native_nearest.SampleLevel(tex_uv, 0.0).xyz;
        break;
    case SCALE_MODE_BILINEAR:
        rgb = native_linear.SampleLevel(tex_uv, 0.0).xyz;
        break;
    case SCALE_MODE_PIXELART: {
        let pixelart_uv = compute_pixelart_uv(tex_uv, source_max_size, source_max_size_inv);
        rgb = native_linear.SampleLevel(pixelart_uv, 0.0).xyz;
        break;
    }
    case SCALE_MODE_CRT: {
        // CRT module wants region UV (already 0..1 over the displayed area)
        // plus the source pixel dims and the actual displayed (letterbox) size.
        rgb = sample_crt_pixel(native_linear, region_uv, source_used_size, rect_size, source_max_size, crt_scan, crt_mask);
        break;
    }
    case SCALE_MODE_CRT_COMPOSITE: {
        // Composite (NTSC) CRT variant.
        rgb = sample_composite_pixel(native_linear, region_uv, source_used_size, rect_size, source_max_size, uniforms.composite_phase, uniforms.luma_weights, uniforms.chroma_weights);
        break;
    }
    default:
        rgb = float3(0.0, 0.0, 0.0);
        break;
    }

    if (is_crt && crt_glow) {
        // Single-pass bloom approximation: four diagonal taps of the raw
        // picture a few source pixels away, added back energy-weighted so
        // bright areas halo and dark areas stay clean.
        let glow_offset = float2(2.5, 2.5) / source_used_size;
        let used_ratio = source_used_size / source_max_size;
        var glow_sum = float3(0.0);
        glow_sum += native_linear.SampleLevel(clamp(region_uv + glow_offset, float2(0.0), float2(1.0)) * used_ratio, 0.0).xyz;
        glow_sum += native_linear.SampleLevel(clamp(region_uv - glow_offset, float2(0.0), float2(1.0)) * used_ratio, 0.0).xyz;
        glow_sum += native_linear.SampleLevel(clamp(region_uv + float2(glow_offset.x, -glow_offset.y), float2(0.0), float2(1.0)) * used_ratio, 0.0).xyz;
        glow_sum += native_linear.SampleLevel(clamp(region_uv + float2(-glow_offset.x, glow_offset.y), float2(0.0), float2(1.0)) * used_ratio, 0.0).xyz;
        let glow_avg = glow_sum * 0.25;
        rgb += 0.20 * glow_avg * glow_avg;
    }
    if (is_crt && crt_vignette) {
        let vignette_d = length(centered * float2(0.82, 1.0));
        rgb *= 1.0 - 0.42 * smoothstep(0.55, 1.30, vignette_d);
    }

    if (uniforms.is_srgb_swapchain == 0) {
        rgb = color::linear_to_srgb(rgb);
    }

    return float4(rgb, 1.0);
}
