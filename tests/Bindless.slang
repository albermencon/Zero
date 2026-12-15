[[vk::binding(0, 0)]] Texture2D<float4> textures[];
[[vk::binding(1, 0)]] Texture2DArray<float4> arrays[];
[[vk::binding(2, 0)]] SamplerState samplers[4];
[[vk::binding(3, 0)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> storageImages[];

struct Params
{
    uint* outputPixels;
    uint textureIndex;
    uint layer;
    uint samplerIndex;
    uint width;
};
[[vk::push_constant]] Params params;

[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    float2 uv = (float2(id.xy) + 0.5) / float2(params.width, params.width);
    uint index = NonUniformResourceIndex(params.textureIndex);
#if SAMPLE_ARRAY
    float4 color = arrays[index].SampleLevel(samplers[params.samplerIndex], float3(uv, params.layer), 0);
#else
    float4 color = textures[index].SampleLevel(samplers[params.samplerIndex], uv, 0);
#endif
    uint4 rgba = uint4(round(color * 255.0));
    params.outputPixels[id.y * params.width + id.x] =
        rgba.r | (rgba.g << 8) | (rgba.b << 16) | (rgba.a << 24);
}
