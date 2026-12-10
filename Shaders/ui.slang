struct UIPushConstants
{
    float2 layoutSize;
    uint texIsSrgb;
    uint targetIsSrgb;
};

[[vk::push_constant]]
UIPushConstants push;

[[vk::binding(0, 0)]]
Sampler2D uiTexture;

struct VSInput
{
    float2 pos   : POSITION;
    float2 uv    : TEXCOORD0;
    float4 color : COLOR0;
};

struct VSOutput
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
    float4 color    : COLOR0;
};

float3 SrgbToLinear(float3 c)
{
    float3 lo = c / 12.92;
    float3 hi = pow(max((c + 0.055) / 1.055, float3(0.0, 0.0, 0.0)), float3(2.4, 2.4, 2.4));
    float3 useHi = step(float3(0.04045, 0.04045, 0.04045), c);
    return lerp(lo, hi, useHi);
}

float3 LinearToSrgb(float3 c)
{
    float3 clamped = max(c, float3(0.0, 0.0, 0.0));
    float3 lo = clamped * 12.92;
    float3 hi = 1.055 * pow(clamped, float3(1.0 / 2.4, 1.0 / 2.4, 1.0 / 2.4)) - 0.055;
    float3 useHi = step(float3(0.0031308, 0.0031308, 0.0031308), clamped);
    return lerp(lo, hi, useHi);
}

[shader("vertex")]
VSOutput vertMain(VSInput input)
{
    VSOutput output;
    float2 safeSize = max(push.layoutSize, float2(1.0, 1.0));
    float2 ndc = (input.pos / safeSize) * 2.0 - 1.0;
    output.position = float4(ndc.x, ndc.y, 0.0, 1.0);
    output.uv = input.uv;
    output.color = input.color;
    return output;
}

[shader("fragment")]
float4 fragMain(VSOutput input) : SV_Target
{
    float4 texSample = uiTexture.Sample(input.uv);
    float3 texLinear = (push.texIsSrgb != 0u) ? texSample.rgb : SrgbToLinear(texSample.rgb);
    float3 tintLinear = SrgbToLinear(input.color.rgb);

    float3 linearRgb = tintLinear * texLinear;
    float alpha = input.color.a * texSample.a;

    if (push.targetIsSrgb == 0u)
    {
        // Fallback UNORM swapchain: encode premultiplied color to sRGB
        linearRgb = LinearToSrgb(linearRgb);
    }

    return float4(linearRgb * alpha, alpha);
}
