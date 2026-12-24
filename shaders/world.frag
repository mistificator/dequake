#version 450 core

in vec3 vWorldPos;
in vec3 vNormal;
in vec2 vUV;

uniform sampler2D uAlbedoTex;
uniform samplerCube uSkyCube;
uniform vec3 uCameraPos;
uniform vec3 uBatchTint;
uniform vec3 uColorTint;
uniform float uSaturation;
uniform int uHighlightPass;
uniform vec4 uHighlightColor;
uniform mat3 uSkyRotation;
uniform int uUseTextures;
uniform int uIsSky;
uniform int uHasSkyCube;
uniform int uShowUvGrid;
uniform float uAlpha;

out vec4 FragColor;

void main() {
    if (uHighlightPass != 0) {
        FragColor = uHighlightColor;
        return;
    }

    if (uIsSky != 0) {
        if (uUseTextures != 0 && uHasSkyCube != 0) {
            vec3 dir = normalize(vWorldPos - uCameraPos);
            dir = uSkyRotation * dir;
            // Точное отображение Z-up системы Quake II на OpenGL cubemap (ft/bk/up/dn/rt/lf)
            vec3 cubeDir = vec3(-dir.y, dir.z, dir.x);
            FragColor = vec4(texture(uSkyCube, cubeDir).rgb, 1.0);
        } else {
            FragColor = vec4(0.32, 0.21, 0.16, 1.0);
        }
        return;
    }

    vec3 n = normalize(vNormal);
    vec3 toCam = normalize(uCameraPos - vWorldPos);

    vec3 sunDir = normalize(vec3(0.45, 0.35, 0.82));
    float sunDot = max(dot(n, sunDir), 0.0);
    float camDot = max(dot(n, toCam), 0.0);
    float hemi = mix(0.42, 0.72, n.z * 0.5 + 0.5);

    float light = clamp(hemi + sunDot * 0.38 + camDot * 0.22, 0.28, 1.15);

    vec3 baseColor = (uUseTextures != 0) ? texture(uAlbedoTex, vUV).rgb : uBatchTint;
    if (uUseTextures != 0) {
        float luma = dot(baseColor, vec3(0.299, 0.587, 0.114));
        baseColor = mix(vec3(luma), baseColor, uSaturation);
        baseColor *= uColorTint;
    }
    if (uShowUvGrid != 0) {
        vec2 cell = floor(vUV * 2.0);
        float checker = mod(cell.x + cell.y, 2.0);
        baseColor *= mix(0.88, 1.04, checker);
    }

    FragColor = vec4(baseColor * light, uAlpha);
}