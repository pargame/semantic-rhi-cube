#version 450

layout(set = 0, binding = 0) uniform PostUniforms {
    float exposure;
    int   toneMapMode;
    int   srgbEncode;
    int   quantizeBits;
    int   decodeGammaInput;
    int   pad0;
    int   pad1;
    int   pad2;
} u;

layout(set = 0, binding = 1) uniform sampler2D sceneTex;

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

vec3 linearToSrgb(vec3 c) {
    c = max(c, vec3(0.0));
    vec3 lo = c * 12.92;
    vec3 hi = 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055;
    return mix(hi, lo, lessThanEqual(c, vec3(0.0031308)));
}

vec3 srgbToLinear(vec3 c) {
    c = max(c, vec3(0.0));
    vec3 lo = c / 12.92;
    vec3 hi = pow((c + 0.055) / 1.055, vec3(2.4));
    return mix(hi, lo, lessThanEqual(c, vec3(0.04045)));
}

vec3 acesFilm(vec3 x) {
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), vec3(0.0), vec3(1.0));
}

void main() {
    vec3 c = texture(sceneTex, inUV).rgb;
    if (u.decodeGammaInput != 0) {
        c = srgbToLinear(c);
    }
    c *= u.exposure;

    if (u.toneMapMode == 0) {
        c = clamp(c, vec3(0.0), vec3(1.0));
    } else if (u.toneMapMode == 1) {
        c = c / (c + vec3(1.0));
    } else {
        c = acesFilm(c);
    }

    if (u.srgbEncode != 0) {
        c = linearToSrgb(c);
    }

    if (u.quantizeBits < 8) {
        float levels = float((1 << u.quantizeBits) - 1);
        c = round(clamp(c, vec3(0.0), vec3(1.0)) * levels) / levels;
    }

    outColor = vec4(c, 1.0);
}
