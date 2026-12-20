#version 450 core

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
layout(location = 3) in ivec4 aBoneIds;
layout(location = 4) in vec4 aBoneWeights;

const int MAX_BONES = 128;

uniform mat4 uModel;
uniform mat4 uViewProj;
uniform int uUseSkinning;
uniform mat4 uBoneMatrices[MAX_BONES];

out vec3 vWorldPos;
out vec3 vNormal;
out vec2 vUV;

void main() {
    vec4 localPos = vec4(aPos, 1.0);
    vec3 localNormal = aNormal;

    if (uUseSkinning != 0) {
        mat4 skinMat = mat4(0.0);
        float totalWeight = 0.0;
        for (int i = 0; i < 4; ++i) {
            int boneId = aBoneIds[i];
            float w = aBoneWeights[i];
            if (boneId >= 0 && boneId < MAX_BONES && w > 0.0) {
                skinMat += uBoneMatrices[boneId] * w;
                totalWeight += w;
            }
        }
        if (totalWeight > 0.0001) {
            localPos = skinMat * localPos;
            localNormal = mat3(skinMat) * localNormal;
        }
    }

    vec4 worldPos = uModel * localPos;
    vWorldPos = worldPos.xyz;

    mat3 normalMat = transpose(inverse(mat3(uModel)));
    vec3 worldNormal = normalMat * localNormal;
    vNormal = (length(worldNormal) > 1e-5) ? normalize(worldNormal) : vec3(0.0, 0.0, 1.0);
    vUV = aUV;

    gl_Position = uViewProj * worldPos;
}