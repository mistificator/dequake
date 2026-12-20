#version 450 core

layout(location = 0) in vec3 aLocalPos;
layout(location = 1) in vec3 aCenter;
layout(location = 2) in vec3 aSize;
layout(location = 3) in vec4 aColor;

uniform mat4 uViewProj;
uniform float uExpand;
uniform float uAlphaScale;
uniform float uBrightness;

out vec4 vColor;

void main() {
    vec3 worldPos = aCenter + aLocalPos * (aSize + vec3(uExpand));
    gl_Position = uViewProj * vec4(worldPos, 1.0);
    vColor = vec4(min(aColor.rgb * uBrightness, vec3(1.0)), aColor.a * uAlphaScale);
}