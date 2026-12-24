#version 330

in vec4 fragColor;
in float fragHeat;

uniform vec3 thermal[7];   // theme heat ramp for ribbons

out vec4 finalColor;

void main() {
    if (fragHeat < 0.0) { finalColor = fragColor; return; }
    float scaled = fragHeat * 6.0;
    int idx = int(min(scaled, 5.0));
    finalColor = vec4(mix(thermal[idx], thermal[idx + 1], scaled - float(idx)), fragColor.a);
}
