#pragma once

inline constexpr const char* kDx12LabShaderSource = R"(
cbuffer SceneUniforms : register(b0) {
    float4x4 modelMatrix;
    float4x4 viewMatrix;
    float4x4 projectionMatrix;
    float4   lightDirIntensity;
    float4   cameraPosMode;
    float4   materialParams;
    float4   colorOverride;
};

cbuffer PostUniforms : register(b1) {
    float exposure;
    int   toneMapMode;
    int   srgbEncode;
    int   quantizeBits;
    int   decodeGammaInput;
    int   pad0;
    int   pad1;
    int   pad2;
};

Texture2D    sceneTex     : register(t0);
SamplerState sceneSampler : register(s0);

struct VertexIn {
    float3 position : POSITION;
    float3 normal   : NORMAL;
    float3 color    : COLOR;
};

struct SceneVertOut {
    float4 clipPos     : SV_POSITION;
    float3 worldPos    : TEXCOORD0;
    float3 worldNormal : TEXCOORD1;
    float3 albedo      : TEXCOORD2;
};

SceneVertOut sceneVertexMain(VertexIn input) {
    SceneVertOut output;
    float4 wp = mul(modelMatrix, float4(input.position, 1.0));
    float4 vp = mul(viewMatrix, wp);
    output.clipPos = mul(projectionMatrix, vp);
    output.worldPos = wp.xyz;
    output.worldNormal = normalize(mul(modelMatrix, float4(input.normal, 0.0)).xyz);
    output.albedo = (colorOverride.w > 0.5) ? colorOverride.rgb : input.color;
    return output;
}

float3 linearToSrgb(float3 c) {
    c = max(c, 0.0);
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(c, 1.0 / 2.4) - 0.055;
    return (c <= 0.0031308) ? lo : hi;
}

float3 srgbToLinear(float3 c) {
    c = max(c, 0.0);
    float3 lo = c / 12.92;
    float3 hi = pow((c + 0.055) / 1.055, 2.4);
    return (c <= 0.04045) ? lo : hi;
}

float4 sceneFragmentMain(SceneVertOut input) : SV_TARGET {
    float3 albedo = input.albedo;
    int mode = (int)(cameraPosMode.w + 0.5);
    float alpha = materialParams.z;
    float3 radiance = albedo;

    if (mode == 0) {
        radiance = albedo;
    } else if (mode == 1) {
        float3 N = normalize(input.worldNormal);
        float3 L = normalize(lightDirIntensity.xyz);
        float NdotL = max(dot(N, L), 0.0);
        radiance = albedo * (0.18 + NdotL * 0.82 * lightDirIntensity.w);
    } else {
        float3 N = normalize(input.worldNormal);
        float3 V = normalize(cameraPosMode.xyz - input.worldPos);
        float3 L = normalize(lightDirIntensity.xyz);
        float3 H = normalize(V + L);

        float roughness = clamp(materialParams.x, 0.04, 1.0);
        float metallic  = clamp(materialParams.y, 0.0, 1.0);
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

        float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);
        float3 F = F0 + (1.0 - F0) * pow(1.0 - HdotV, 5.0);

        float3 spec = (D * G * F) / (4.0 * NdotV * NdotL + 1e-4);
        float3 kD = (1.0 - F) * (1.0 - metallic);
        float3 diffuse = kD * albedo / 3.14159265;

        float3 ambient = lerp(float3(0.06, 0.08, 0.12), float3(0.18, 0.22, 0.30), 0.5 + 0.5 * N.y) * albedo * (1.0 - metallic * 0.5);
        radiance = ambient + (diffuse + spec) * NdotL * lightDirIntensity.w * 2.2;
    }

    if (materialParams.w > 0.5) {
        radiance = linearToSrgb(clamp(radiance, 0.0, 1.0));
    }
    return float4(radiance, alpha);
}

struct PostVertOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

PostVertOut postVertexMain(uint vid : SV_VertexID) {
    PostVertOut output;
    float2 p = float2((vid == 1) ? 3.0 : -1.0, (vid == 2) ? 3.0 : -1.0);
    output.pos = float4(p, 0.0, 1.0);
    output.uv  = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
    return output;
}

float3 acesFilm(float3 x) {
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

float4 postFragmentMain(PostVertOut input) : SV_TARGET {
    float3 c = sceneTex.Sample(sceneSampler, input.uv).rgb;
    if (decodeGammaInput != 0) {
        c = srgbToLinear(c);
    }
    c *= exposure;

    if (toneMapMode == 0) {
        c = clamp(c, 0.0, 1.0);
    } else if (toneMapMode == 1) {
        c = c / (c + 1.0);
    } else {
        c = acesFilm(c);
    }

    if (srgbEncode != 0) {
        c = linearToSrgb(c);
    }

    if (quantizeBits < 8) {
        float levels = (float)((1 << quantizeBits) - 1);
        c = round(clamp(c, 0.0, 1.0) * levels) / levels;
    }

    return float4(c, 1.0);
}
)";
