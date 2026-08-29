#version 450

// Neutral patches at known absolute luminances on a 0-nit surround, matching the
// VulkanHDRFrameGen validation pattern so results are directly comparable.
layout(push_constant) uniform Push {
    vec2  extent;
    int   mode;   // 0 = linear scRGB (1.0 == 80 nits), 1 = PQ / BT.2020
} pc;

layout(location = 0) out vec4 outColor;

const int   kCount = 12;
const float kNits[kCount] = float[](
    1.0, 5.0, 20.0, 50.0, 100.0, 203.0, 400.0, 600.0, 1000.0, 2000.0, 4000.0, 10000.0);

vec3 PqEncode(vec3 nits)
{
    const float m1 = 2610.0 / 16384.0;
    const float m2 = 2523.0 / 32.0;
    const float c1 = 3424.0 / 4096.0;
    const float c2 = 2413.0 / 128.0;
    const float c3 = 2392.0 / 128.0;
    vec3 y = pow(clamp(nits / 10000.0, 0.0, 1.0), vec3(m1));
    return pow((c1 + c2 * y) / (1.0 + c3 * y), vec3(m2));
}

// Columns, since GLSL matrix constructors are column-major.
vec3 Linear709To2020(vec3 value)
{
    return mat3(
        0.627404, 0.069097, 0.016391,
        0.329283, 0.919540, 0.088013,
        0.043313, 0.011362, 0.895595) * value;
}

void main()
{
    vec2  pixel      = gl_FragCoord.xy;
    float cellWidth  = pc.extent.x / float(kCount);
    int   index      = clamp(int(pixel.x / cellWidth), 0, kCount - 1);
    vec2  center     = vec2((float(index) + 0.5) * cellWidth, pc.extent.y * 0.5);
    float halfExtent = min(cellWidth * 0.35, pc.extent.y * 0.14);
    vec2  delta      = abs(pixel - center);
    float nits       = (delta.x <= halfExtent && delta.y <= halfExtent) ? kNits[index] : 0.0;

    if (pc.mode == 1)
        outColor = vec4(PqEncode(Linear709To2020(vec3(nits))), 1.0);
    else
        outColor = vec4(vec3(nits / 80.0), 1.0);
}
