#version 450

layout(set = 0, binding = 0) uniform SceneUniforms {
    mat4 modelMatrix;
    mat4 viewMatrix;
    mat4 projectionMatrix;
    vec4 lightDirIntensity;
    vec4 cameraPosMode;
    vec4 materialParams;
    vec4 colorOverride;
} u;

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inWorldNormal;
layout(location = 2) in vec3 inAlbedo;

layout(location = 0) out vec4 outColor;

vec3 linearToSrgb(vec3 c) {
    c = max(c, vec3(0.0));
    vec3 lo = c * 12.92;
    vec3 hi = 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055;
    return mix(hi, lo, lessThanEqual(c, vec3(0.0031308)));
}

void main() {
    vec3 albedo = inAlbedo;
    int mode = int(u.cameraPosMode.w + 0.5);
    float alpha = u.materialParams.z;
    vec3 radiance = albedo;

    if (mode == 0) {
        radiance = albedo;
    } else if (mode == 1) {
        vec3 N = normalize(inWorldNormal);
        vec3 L = normalize(u.lightDirIntensity.xyz);
        float NdotL = max(dot(N, L), 0.0);
        radiance = albedo * (0.18 + NdotL * 0.82 * u.lightDirIntensity.w);
    } else {
        vec3 N = normalize(inWorldNormal);
        vec3 V = normalize(u.cameraPosMode.xyz - inWorldPos);
        vec3 L = normalize(u.lightDirIntensity.xyz);
        vec3 H = normalize(V + L);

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

        vec3 F0 = mix(vec3(0.04), albedo, metallic);
        vec3 F = F0 + (1.0 - F0) * pow(1.0 - HdotV, 5.0);

        vec3 spec = (D * G * F) / (4.0 * NdotV * NdotL + 1e-4);
        vec3 kD = (1.0 - F) * (1.0 - metallic);
        vec3 diffuse = kD * albedo / 3.14159265;

        vec3 ambient = mix(vec3(0.06, 0.08, 0.12), vec3(0.18, 0.22, 0.30), 0.5 + 0.5 * N.y) * albedo * (1.0 - metallic * 0.5);
        radiance = ambient + (diffuse + spec) * NdotL * u.lightDirIntensity.w * 2.2;
    }

    if (u.materialParams.w > 0.5) {
        radiance = linearToSrgb(clamp(radiance, vec3(0.0), vec3(1.0)));
    }
    outColor = vec4(radiance, alpha);
}
