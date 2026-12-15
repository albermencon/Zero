[[vk::binding(0, 0)]] Texture2D<float4> textures[];
[[vk::binding(1, 0)]] Texture2DArray<float4> arrays[];
[[vk::binding(2, 0)]] SamplerState samplers[4];
[[vk::binding(3, 0)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> storageImages[];

#if defined(RG_SCENE_VERT) || defined(RG_SCENE_FRAG)
struct SceneOut
{
    float4 pos : SV_Position;
    float4 color : COLOR0;
};

[shader("vertex")]
SceneOut sceneVert(uint vid : SV_VertexID)
{
    // 12 vertices = 2 quads:
    // Quad 0 (left):  x in [-0.85, -0.15], y in [-0.75, 0.75], z = 0.25 (near), blue
    // Quad 1 (right): x in [ 0.15,  0.85], y in [-0.75, 0.75], z = 0.75 (far),  green
    static const float2 corners[6] = {
        float2(0.0, 0.0), float2(1.0, 0.0), float2(0.0, 1.0),
        float2(0.0, 1.0), float2(1.0, 0.0), float2(1.0, 1.0)
    };
    const uint quad = vid / 6u;
    const float2 c = corners[vid % 6u];
    SceneOut o;
    if (quad == 0u)
    {
        o.pos = float4(lerp(-0.85, -0.15, c.x), lerp(-0.75, 0.75, c.y), 0.25, 1.0);
        o.color = float4(0.05, 0.15, 0.90, 1.0);
    }
    else
    {
        o.pos = float4(lerp(0.15, 0.85, c.x), lerp(-0.75, 0.75, c.y), 0.75, 1.0);
        o.color = float4(0.05, 0.80, 0.15, 1.0);
    }
    return o;
}

[shader("fragment")]
float4 sceneFrag(SceneOut input) : SV_Target
{
    return input.color;
}
#endif

#if defined(RG_DEPTH_VIS_COMP)
struct DepthVisParams
{
    uint depthIndex;
    uint outputIndex;
    uint outWidth;
    uint outHeight;
    float hdrScale;
    uint pad0;
    uint pad1;
    uint pad2;
};
[[vk::push_constant]] DepthVisParams params;

[shader("compute")]
[numthreads(8, 8, 1)]
void depthVisComp(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= params.outWidth || id.y >= params.outHeight)
        return;

    const float2 uv = (float2(id.xy) + 0.5) / float2(params.outWidth, params.outHeight);
    const float d = textures[params.depthIndex].SampleLevel(samplers[2], uv, 0).r;
    const float s = params.hdrScale;
    const float4 value = float4(d * s, (1.0 - d) * s, d < 0.99 ? (1.5 * s) : 0.0, 1.0);
    storageImages[params.outputIndex][id.xy] = value;
}
#endif

#if defined(RG_CHAIN_COMP)
struct ChainParams
{
    uint inputIndex;
    uint outputIndex;
    uint outWidth;
    uint outHeight;
};
[[vk::push_constant]] ChainParams params;

[shader("compute")]
[numthreads(8, 8, 1)]
void chainComp(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= params.outWidth || id.y >= params.outHeight)
        return;

    const float2 uv = (float2(id.xy) + 0.5) / float2(params.outWidth, params.outHeight);
    const float4 src = textures[params.inputIndex].SampleLevel(samplers[0], uv, 0);
    storageImages[params.outputIndex][id.xy] = float4(src.g, src.r, src.b, 1.0);
}
#endif

#if defined(RG_COMPOSITE_VERT) || defined(RG_COMPOSITE_FRAG)
struct CompositeParams
{
    uint inputIndex;
    uint samplerIndex;
    float alpha;
    float exposure;
    float4 tint;
};
[[vk::push_constant]] CompositeParams params;

struct CompositeOut
{
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
CompositeOut compositeVert(uint vid : SV_VertexID)
{
    CompositeOut o;
    const float2 uv = float2((vid << 1) & 2u, vid & 2u);
    o.uv = uv;
    o.pos = float4(uv * 2.0 - 1.0, 0.5, 1.0);
    return o;
}

[shader("fragment")]
float4 compositeFrag(CompositeOut input) : SV_Target
{
    const float4 sampled = textures[params.inputIndex].SampleLevel(samplers[params.samplerIndex], input.uv, 0);
    const float3 rgb = saturate(sampled.rgb * params.exposure) * params.tint.rgb;
    const float a = saturate(sampled.a * params.alpha);
    return float4(rgb, a);
}
#endif

#if defined(RG_FRAG_DEPTH_VERT) || defined(RG_FRAG_DEPTH_FRAG)
struct FragDepthParams
{
    uint depthIndex;
    uint pad0;
    uint pad1;
    uint pad2;
};
[[vk::push_constant]] FragDepthParams params;

struct FragDepthOut
{
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
FragDepthOut fragDepthVert(uint vid : SV_VertexID)
{
    FragDepthOut o;
    const float2 uv = float2((vid << 1) & 2u, vid & 2u);
    o.uv = uv;
    // Depth z = 0.5: fails against near quad (0.25), passes against far quad (0.75) and clear (1.0)
    o.pos = float4(uv * 2.0 - 1.0, 0.5, 1.0);
    return o;
}

[shader("fragment")]
float4 fragDepthFrag(FragDepthOut input) : SV_Target
{
    const float d = textures[params.depthIndex].SampleLevel(samplers[2], input.uv, 0).r;
    if (d < 0.99)
        return float4(d, d, 0.0, 1.0); // yellow encoding sampled depth (~0.75 over far quad)
    return float4(0.9, 0.1, 0.9, 1.0); // magenta over clear background (depth 1.0)
}
#endif

#if defined(RG_OUTLINE_COMP)
struct OutlineParams
{
    uint depthIndex;
    uint outputIndex;
    uint outWidth;
    uint outHeight;
};
[[vk::push_constant]] OutlineParams params;

[shader("compute")]
[numthreads(8, 8, 1)]
void outlineComp(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= params.outWidth || id.y >= params.outHeight)
        return;

    const float2 invSize = 1.0 / float2(params.outWidth, params.outHeight);
    const float2 uv = (float2(id.xy) + 0.5) * invSize;
    const float c = textures[params.depthIndex].SampleLevel(samplers[2], uv, 0).r;
    const float l = textures[params.depthIndex].SampleLevel(samplers[2], uv - float2(invSize.x, 0.0), 0).r;
    const float r = textures[params.depthIndex].SampleLevel(samplers[2], uv + float2(invSize.x, 0.0), 0).r;
    const float u = textures[params.depthIndex].SampleLevel(samplers[2], uv - float2(0.0, invSize.y), 0).r;
    const float d = textures[params.depthIndex].SampleLevel(samplers[2], uv + float2(0.0, invSize.y), 0).r;
    const float edge = max(max(abs(c - l), abs(c - r)), max(abs(c - u), abs(c - d)));
    // Produce strong distinct mask over geometry & edges so composition order is clearly visible
    const float isEdge = edge > 0.05 ? 1.0 : 0.0;
    const float fill = c < 0.99 ? 0.6 : 0.0;
    storageImages[params.outputIndex][id.xy] = float4(isEdge, fill, 1.0, max(isEdge, fill));
}
#endif

#if defined(RG_HISTORY_COMP)
struct HistoryParams
{
    uint depthIndex;
    uint prevHistoryIndex;
    uint nextHistoryIndex;
    uint outWidth;
    uint outHeight;
    uint hasHistory;
    float injectValue;
    uint pad0;
};
[[vk::push_constant]] HistoryParams params;

[shader("compute")]
[numthreads(8, 8, 1)]
void historyComp(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= params.outWidth || id.y >= params.outHeight)
        return;

    const float2 uv = (float2(id.xy) + 0.5) / float2(params.outWidth, params.outHeight);
    const float d = textures[params.depthIndex].SampleLevel(samplers[2], uv, 0).r;
    const float4 current = float4(params.injectValue, d, 0.5, 1.0);
    if (params.hasHistory != 0u)
    {
        const float4 prev = textures[params.prevHistoryIndex].SampleLevel(samplers[2], uv, 0);
        storageImages[params.nextHistoryIndex][id.xy] = 0.5 * prev + 0.5 * current;
    }
    else
    {
        storageImages[params.nextHistoryIndex][id.xy] = current;
    }
}
#endif
