#version 450

layout(set = 0, binding = 0) uniform sampler2D hdr10Image;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outputColor;

vec3 pqToLinear(vec3 pq)
{
    const float m1 = 2610.0 / 16384.0;
    const float m2 = 2523.0 / 32.0;
    const float c1 = 3424.0 / 4096.0;
    const float c2 = 2413.0 / 128.0;
    const float c3 = 2392.0 / 128.0;
    vec3 p = pow(max(pq, vec3(0.0)), vec3(1.0 / m2));
    return pow(max(p - c1, vec3(0.0)) / max(c2 - c3 * p, vec3(1e-6)), vec3(1.0 / m1));
}

void main()
{
    vec3 rec2020 = pqToLinear(texture(hdr10Image, uv).rgb);
    mat3 rec2020To709 = mat3(
         1.660496, -0.124547, -0.018154,
        -0.587656,  1.132895, -0.100597,
        -0.072840, -0.008348,  1.118751);
    // PQ decoding is relative to 10,000 nits; scRGB 1.0 represents 80 nits.
    outputColor = vec4(rec2020To709 * rec2020 * 125.0, 1.0);
}
