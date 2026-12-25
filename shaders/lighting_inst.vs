#version 330

in vec3 vertexPosition;
in vec3 vertexNormal;
in mat4 instanceTransform;
in vec4 instanceTint;

uniform mat4 mvp;

out vec3 fragNormal;
out vec4 fragTint;

void main() {
    fragNormal = normalize(mat3(instanceTransform) * vertexNormal);
    fragTint = instanceTint;
    gl_Position = mvp * instanceTransform * vec4(vertexPosition, 1.0);
}
