#version 450 core

in vec3 vWorldPos;
in vec3 vNormal;
in vec2 vUV;

uniform sampler2D uAlbedoTex;
uniform vec3 uCameraPos;
uniform vec4 uDiffuseColor;
uniform vec3 uTintRgb;
uniform float uSaturation;
uniform int uUseTextures;
uniform int uShowNormals;

out vec4 FragColor;

void main() {
    vec3 n = (length(vNormal) > 1e-5) ? normalize(vNormal) : vec3(0.0, 0.0, 1.0);

    if (uShowNormals != 0) {
        FragColor = vec4(n * 0.5 + 0.5, 1.0);
        return;
    }

    vec3 viewDir = normalize(uCameraPos - vWorldPos);

    // Студийное 3-точечное освещение (ключ + заполнение + контровой) в Z-up системе Quake
    vec3 keyDir  = normalize(vec3(0.65, 0.45, 0.72));
    vec3 fillDir = normalize(vec3(-0.75, -0.35, 0.30));

    float keyDot  = max(dot(n, keyDir), 0.0);
    float fillDot = max(dot(n, fillDir), 0.0);
    float camDot  = max(dot(n, viewDir), 0.0);
    float rim     = pow(1.0 - camDot, 3.0) * 0.18;
    float hemi    = mix(0.24, 0.48, n.z * 0.5 + 0.5);

    vec3 light = vec3(hemi)
               + vec3(1.00, 0.96, 0.90) * (keyDot * 0.62)
               + vec3(0.68, 0.78, 0.92) * (fillDot * 0.28)
               + vec3(0.95, 0.97, 1.00) * (camDot * 0.14 + rim);

    vec3 albedo = uDiffuseColor.rgb;
    if (uUseTextures != 0) {
        albedo *= texture(uAlbedoTex, vUV).rgb;
    }

    // Цветокоррекция 1-к-1 с ModelBaker::ApplyColorGrade (для живого предпросмотра Tint в Model Studio)
    float luma = dot(albedo, vec3(0.299, 0.587, 0.114));
    albedo = mix(vec3(luma), albedo, uSaturation) * uTintRgb;
    albedo = clamp(albedo, vec3(0.0), vec3(1.0));

    FragColor = vec4(albedo * clamp(light, vec3(0.18), vec3(1.25)), 1.0);
}