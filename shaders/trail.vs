#version 330

// one instance per segment, A and B are the samples at its ends
in vec2 vertexPosition;   // corner: end of the segment (0 or 1), side of the strip (-1 or 1)
in vec3 trailPosA;
in vec3 trailDirA;        // direction into the sample for a line, cross-section axis for a ribbon
in vec4 trailColorA;
in vec3 trailDataA;       // sample number, speed, acceleration
in vec3 trailPosB;
in vec3 trailDirB;
in vec4 trailColorB;
in vec3 trailDataB;

uniform mat4 mvp;
uniform vec3 camPos;
uniform vec4 flatColor;   // rgb replaces the stored color by the weight in a
uniform vec3 fade;        // oldest sample number, 1 / sample count, newest alpha
uniform vec4 ribbon;      // on, top speed, half width at rest, half width added at top speed

out vec4 fragColor;
out float fragHeat;       // below 0 for a line

void main() {
    bool atB = vertexPosition.x > 0.5;
    float side = vertexPosition.y;
    vec3 pos = atB ? trailPosB : trailPosA;
    vec3 dir = atB ? trailDirB : trailDirA;
    if (dot(dir, dir) < 0.25) dir = trailDirB;   // the oldest sample has no direction in
    vec4 color = atB ? trailColorB : trailColorA;
    vec3 data = atB ? trailDataB : trailDataA;

    float age = (data.x - fade.x) * fade.y;
    vec3 offset;
    if (ribbon.x > 0.5) {
        float sn = min(data.y / ribbon.y, 1.0);
        offset = dir * (ribbon.z + sn * sn * ribbon.w);
        fragHeat = clamp(sn + clamp(data.z / 40.0, -0.15, 0.15), 0.0, 1.0);
        fragColor = vec4(0.0, 0.0, 0.0, age * fade.z);
    } else {
        vec3 toCam = camPos - pos;
        vec3 perp = cross(dir, toCam);
        float len = length(perp);
        perp = len > 0.001 ? perp / len : vec3(0.0);
        // about 2.5 px on screen, clamped
        offset = perp * clamp(length(toCam) * 0.0014, 0.012, 1.0);
        fragHeat = -1.0;
        fragColor = vec4(mix(color.rgb, flatColor.rgb, flatColor.a), age * fade.z);
    }
    gl_Position = mvp * vec4(pos + offset * side, 1.0);
}
