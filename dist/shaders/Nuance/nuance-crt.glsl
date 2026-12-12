// Display stage adapted from Nuance's video_m32_o32_crt.fs.
// RetroArch supplies the already composited NUON picture.
#if defined(VERTEX)
#if __VERSION__ >= 130
#define ATTRIBUTE in
#define VARYING out
#else
#define ATTRIBUTE attribute
#define VARYING varying
#endif
ATTRIBUTE vec4 VertexCoord;
ATTRIBUTE vec4 TexCoord;
uniform mat4 MVPMatrix;
VARYING vec2 uv;
void main()
{
    gl_Position = MVPMatrix * VertexCoord;
    uv = TexCoord.xy;
}
#elif defined(FRAGMENT)
#ifdef GL_ES
precision highp float;
#endif
#if __VERSION__ >= 130
#define VARYING in
#define SAMPLE texture
out vec4 FragColor;
#else
#define VARYING varying
#define SAMPLE texture2D
#define FragColor gl_FragColor
#endif
VARYING vec2 uv;
uniform sampler2D Texture;
uniform vec2 TextureSize;
uniform vec2 InputSize;
uniform vec2 OutputSize;

vec3 picture(vec2 offset)
{
    vec2 samplePixel = clamp(uv * TextureSize + offset * InputSize,
                             vec2(0.5), InputSize - 0.5);
    return SAMPLE(Texture, samplePixel / TextureSize).rgb;
}

void main()
{
    vec3 color = vec3(picture(vec2(0.001, 0.001)).r,
                      picture(vec2(0.0, -0.002)).g,
                      picture(vec2(-0.002, 0.0)).b) + 0.05;
    vec3 ghost = vec3(picture(vec2(-0.00530, -0.01115)).r,
                      picture(vec2(-0.00855, -0.01100)).g,
                      picture(vec2(-0.00795, -0.00105)).b);
    ghost = clamp(3.0 * ghost, 0.0, 1.0);
    color += vec3(0.03505, 0.02065, 0.0443) * ghost * ghost;
    color = clamp(0.6 * color + 0.4 * color * color, 0.0, 1.0);

    vec2 pos = uv * TextureSize / InputSize;
    float vignette = 0.1 + 16.0 * pos.x * (1.0 - pos.x) * pos.y * (1.0 - pos.y);
    color *= pow(max(vignette, 0.1), 0.2) * vec3(0.95, 1.05, 0.95) * 3.22;
    float y = pos.y * min(OutputSize.y, InputSize.y * 2.0);
    color *= pow(0.35 + 0.18 * sin(y * 1.5), 0.9);
    float x = pos.x * OutputSize.x * (OutputSize.x > 2160.0 ? 0.5 : 1.0);
    color *= 1.0 - 0.23 * clamp(2.0 * mod(x, 2.0) - 2.0, 0.0, 1.0);
    FragColor = vec4(color, 1.0);
}
#endif
