#version 450

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec3 inColor;

layout(set = 0, binding = 0) uniform SceneUniforms {
    mat4 modelMatrix;
    mat4 viewMatrix;
    mat4 projectionMatrix;
    vec4 lightDirIntensity;
    vec4 cameraPosMode;
    vec4 materialParams;
    vec4 colorOverride;
} u;

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outWorldNormal;
layout(location = 2) out vec3 outAlbedo;

void main() {
    vec4 wp = u.modelMatrix * vec4(inPosition, 1.0);
    vec4 vp = u.viewMatrix * wp;
    gl_Position = u.projectionMatrix * vp;
    outWorldPos = wp.xyz;
    outWorldNormal = normalize((u.modelMatrix * vec4(inNormal, 0.0)).xyz);
    outAlbedo = (u.colorOverride.w > 0.5) ? u.colorOverride.rgb : inColor;
}
