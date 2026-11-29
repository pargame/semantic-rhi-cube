#pragma once

inline constexpr const char* kMetalLabShaderSource = R"(
#include <metal_stdlib>
using namespace metal;

struct VertexIn {
    float3 position [[attribute(0)]];
    float3 normal   [[attribute(1)]];
    float3 color    [[attribute(2)]];
};

struct SceneUniforms {
    float4x4 modelMatrix;
    float4x4 viewMatrix;
    float4x4 projectionMatrix;
    float4   lightDirIntensity;
    float4   cameraPosMode;
    float4   materialParams;
    float4   colorOverride;
};

struct PostUniforms {
    float exposure;
    int   toneMapMode;
    int   srgbEncode;
    int   quantizeBits;
    int   decodeGammaInput;
    int   pad0;
    int   pad1;
    int   pad2;
};

struct SceneVertOut {
    float4 clipPos  [[position]];
    float3 worldPos;
    float3 worldNormal;
    float3 albedo;
};

vertex SceneVertOut sceneVertexMain(VertexIn in [[stage_in]],
                                    constant SceneUniforms& u [[buffer(1)]]) {
    SceneVertOut out;
    float4 wp = u.modelMatrix * float4(in.position, 1.0);
    float4 vp = u.viewMatrix * wp;
    out.clipPos = u.projectionMatrix * vp;
    out.worldPos = wp.xyz;
    out.worldNormal = normalize((u.modelMatrix * float4(in.normal, 0.0)).xyz);
    out.albedo = (u.colorOverride.w > 0.5) ? u.colorOverride.rgb : in.color;
    return out;
}

static float3 linearToSrgb(float3 c) {
    c = max(c, float3(0.0));
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(c, float3(1.0 / 2.4)) - 0.055;
    return select(hi, lo, c <= float3(0.0031308));
}

static float3 srgbToLinear(float3 c) {
    c = max(c, float3(0.0));
    float3 lo = c / 12.92;
    float3 hi = pow((c + 0.055) / 1.055, float3(2.4));
    return select(hi, lo, c <= float3(0.04045));
}

fragment float4 sceneFragmentMain(SceneVertOut in [[stage_in]],
                                  constant SceneUniforms& u [[buffer(1)]]) {
    float3 albedo = in.albedo;
    int mode = int(u.cameraPosMode.w + 0.5);
    float alpha = u.materialParams.z;
    float3 radiance = albedo;

    if (mode == 0) {
        // Silhouette
        radiance = albedo;
    } else if (mode == 1) {
        // Lambert
        float3 N = normalize(in.worldNormal);
        float3 L = normalize(u.lightDirIntensity.xyz);
        float NdotL = max(dot(N, L), 0.0);
        radiance = albedo * (0.18 + NdotL * 0.82 * u.lightDirIntensity.w);
    } else {
        // Cook-Torrance GGX PBR
        float3 N = normalize(in.worldNormal);
        float3 V = normalize(u.cameraPosMode.xyz - in.worldPos);
        float3 L = normalize(u.lightDirIntensity.xyz);
        float3 H = normalize(V + L);

        float roughness = clamp(u.materialParams.x, 0.04, 1.0);
        float metallic  = clamp(u.materialParams.y, 0.0, 1.0);
        float a  = roughness * roughness;
        float a2 = a * a;

        float NdotL = max(dot(N, L), 0.0);
        float NdotV = max(dot(N, V), 0.001);
        float NdotH = max(dot(N, H), 0.0);
        float HdotV = max(dot(H, V), 0.0);

        float denom = (NdotH * NdotH * (a2 - 1.0) + 1.0);
        float D = a2 / (3.14159265 * denom * denom + 1e-5);

        float k = (roughness + 1.0) * (roughness + 1.0) / 8.0;
        float Gv = NdotV / (NdotV * (1.0 - k) + k);
        float Gl = NdotL / (NdotL * (1.0 - k) + k);
        float G = Gv * Gl;

        float3 F0 = mix(float3(0.04), albedo, metallic);
        float3 F = F0 + (1.0 - F0) * pow(1.0 - HdotV, 5.0);

        float3 spec = (D * G * F) / (4.0 * NdotV * NdotL + 1e-4);
        float3 kD = (1.0 - F) * (1.0 - metallic);
        float3 diffuse = kD * albedo / 3.14159265;

        float3 ambient = mix(float3(0.06, 0.08, 0.12), float3(0.18, 0.22, 0.30), 0.5 + 0.5 * N.y) * albedo * (1.0 - metallic * 0.5);
        radiance = ambient + (diffuse + spec) * NdotL * u.lightDirIntensity.w * 2.2;
    }

    if (u.materialParams.w > 0.5) {
        // Intentional gamma-space output for RGBA8_UNORM gamma blending contrast
        radiance = linearToSrgb(clamp(radiance, float3(0.0), float3(1.0)));
    }
    return float4(radiance, alpha);
}

struct PostVertOut {
    float4 pos [[position]];
    float2 uv;
};

vertex PostVertOut postVertexMain(uint vid [[vertex_id]]) {
    PostVertOut out;
    float2 p = float2((vid == 1) ? 3.0 : -1.0, (vid == 2) ? 3.0 : -1.0);
    out.pos = float4(p, 0.0, 1.0);
    out.uv  = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
    return out;
}

static float3 acesFilm(float3 x) {
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), float3(0.0), float3(1.0));
}

fragment float4 postFragmentMain(PostVertOut in [[stage_in]],
                                 texture2d<float> sceneTex [[texture(0)]],
                                 sampler sceneSampler [[sampler(0)]],
                                 constant PostUniforms& u [[buffer(1)]]) {
    float3 c = sceneTex.sample(sceneSampler, in.uv).rgb;
    if (u.decodeGammaInput != 0) {
        c = srgbToLinear(c);
    }

    c *= u.exposure;

    if (u.toneMapMode == 0) {
        c = clamp(c, float3(0.0), float3(1.0));
    } else if (u.toneMapMode == 1) {
        c = c / (c + float3(1.0));
    } else {
        c = acesFilm(c);
    }

    if (u.srgbEncode != 0) {
        c = linearToSrgb(c);
    }

    if (u.quantizeBits < 8) {
        float levels = float((1 << u.quantizeBits) - 1);
        c = round(clamp(c, float3(0.0), float3(1.0)) * levels) / levels;
    }

    return float4(c, 1.0);
}
)";
