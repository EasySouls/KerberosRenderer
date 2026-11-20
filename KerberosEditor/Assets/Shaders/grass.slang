public struct GrassChunk
{
    public float4 CenterAndRadius; // xyz = world center, w = bounding radius
    public float4 BoundsMin;       // xyz = world min, w = average density
    public float4 BoundsMax;       // xyz = world max, w = reserved
    public float4 Params;          // x = seed, y = candidate blades, z = lod0, w = lod1
};

struct GrassConstants
{
    float4x4 viewProjMatrix;
    float4 frustumPlanes[6];
    float4 cameraPos;
    float4 fieldOriginSize;  // xz = world origin, zw = world size
    float4 fieldAxisX;       // xy = unit world XZ axis for local +X
    float4 fieldAxisZ;       // xy = unit world XZ axis for local +Z
    float4 blade;            // x = height, y = width, z = curvature, w = segments
    float4 wind;             // x = dir.x, y = dir.y, z = strenght, w = speed
    float4 wind2;            // x = gust strength, y = flutter strength, z = noise scale, w = time
    float4 color;            // xyz = base color, w = variation
    float4 tipColor;         // xyz = tip color, w = unused
    float4 lod;              // x = lod0 distance, y = lod1 distance, z = cull distance, w = density scale
};


[[vk::binding(0, 0)]]
StructuredBuffer<GrassChunk> Chunks;

[[vk::binding(1, 0)]]
Texture2D<float4> HeightNormal;

[[vk::binding(2, 0)]]
Texture2D<float4> DensityMap;

[[vk::binding(3, 0)]]
SamplerState LinearClampSampler;

[[vk::binding(4, 0)]]
ConstantBuffer<GrassConstants> Constants;

[[vk::binding(5, 0)]]
ConstantBuffer<SceneData> Scene;

[[vk::binding(6, 0)]]
ConstantBuffer<GlobalLighting> GlobalLightingData;

[[vk::binding(7, 0)]]
Sampler2DArrayShadow ShadowMap;

[[vk::binding(8, 0)]]
SamplerCube IrradianceMap;

[[vk::binding(9, 0)]]
SamplerCube PrefilteredEnvironment;

[[vk::binding(10, 0)]]
Sampler2D BrdfLut;

[[vk::binding(11, 0)]]
Sampler2D<float> AmbientOcclusion;

[[vk::binding(12, 0)]]
StructuredBuffer<GPULight> SceneLights;

[[vk::binding(13, 0)]]
SamplerCubeArrayShadow PointShadowMap;

public struct VertexOut
{
    public float4 position : SV_Position;
    public float3 normal : NORMAL;
    public float2 uv : TEXCOORD0;
    public float density : TEXCOORD1;
};

public struct GrassPayload
{
    public uint chunkIndex;
};

static const uint BLADES_PER_GROUP = 64;
static const uint MAX_VERTICES = BLADES_PER_GROUP * 3;
static const uint MAX_PRIMITIVES = BLADES_PER_GROUP;

uint Hash(uint x)
{
    x ^= x >> 16;
    x *= 0x7feb352d;
    x ^= x >> 15;
    x *= 0x846ca68b;
    x ^= x >> 16;
    return x;
}

float Rand(uint seed)
{
    return (Hash(seed) & 0x00FFFFFF) / 16777216.0;
}

float2 WorldXZToLocalUV(float2 worldXZ)
{
    const float2 delta = worldXZ - Constants.fieldOriginSize.xy;
    const float2 size = max(Constants.fieldOriginSize.zw, float2(0.0001, 0.0001));
    return float2(
        dot(delta, Constants.fieldAxisX.xy) / size.x + 0.5,
        dot(delta, Constants.fieldAxisZ.xy) / size.y + 0.5);
}

[shader("amplification")]
[numthreads(1, 1, 1)]
void taskMain(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint chunkIndex = dispatchThreadID.x;
    const GrassChunk chunk = Chunks[chunkIndex];
    const uint bladeCount = (uint)max(chunk.Params.y, 0.0);

    if (bladeCount == 0)
        return;

    GrassPayload payload;
    payload.chunkIndex = chunkIndex;

    const uint groupCount = (bladeCount + BLADES_PER_GROUP - 1) / BLADES_PER_GROUP;
    DispatchMesh(groupCount, 1, 1, payload);
}

[shader("mesh")]
[numthreads(BLADES_PER_GROUP, 1, 1)]
[outputtopology("triangle")]
void meshMain(
    in payload GrassPayload payload,
    uint localID : SV_GroupIndex,
    uint groupID : SV_GroupID,
    OutputVertices<VertexOut, MAX_VERTICES> verts,
    OutputIndices<uint3, MAX_PRIMITIVES> tris)
{
    const GrassChunk chunk = Chunks[payload.chunkIndex];
    const uint bladeCount = (uint)max(chunk.Params.y, 0.0);
    const uint groupFirst = groupID * BLADES_PER_GROUP;
    const uint active = bladeCount > groupFirst
        ? min(BLADES_PER_GROUP, bladeCount - groupFirst)
        : 0;

    if (localID == 0)
        SetMeshOutputCounts(active * 3, active);

    GroupMemoryBarrierWithGroupSync();

    if (active == 0 || localID >= active)
        return;

    const uint bladeIndex = groupFirst + localID;

    // Spread candidates inside the baked chunk bounds.
    const float2 rel = float2(Rand(bladeIndex * 2 + 1), Rand(bladeIndex * 2 + 2));
    const float2 worldXZ = lerp(chunk.BoundsMin.xz, chunk.BoundsMax.xz, rel);
    const float2 uv = WorldXZToLocalUV(worldXZ);

    const float4 heightNormal = HeightNormal.SampleLevel(LinearClampSampler, uv, 0);
    const float density = saturate(DensityMap.SampleLevel(LinearClampSampler, uv, 0).r);

    const float3 groundNormal = normalize(heightNormal.yzw);
    const float3 up = normalize(lerp(float3(0, 1, 0), groundNormal, 0.7));
    const float3 side = normalize(cross(up, float3(0.31, 0.0, 1.0)));

    const float height = 0.65 * max(density, 0.15);
    const float3 root = float3(worldXZ.x, heightNormal.x, worldXZ.y);
    const float time = Constants.wind2.w;
    const float3 wind = float3(
        sin(time * 1.3 + root.x * 0.7) * 0.12,
        0.0,
        cos(time * 1.1 + root.z * 0.5) * 0.12) * density;

    VertexOut v0;
    VertexOut v1;
    VertexOut v2;

    v0.position = mul(Constants.viewProjMatrix, float4(root, 1.0));
    v1.position = mul(Constants.viewProjMatrix, float4(root + side * 0.035, 1.0));
    v2.position = mul(Constants.viewProjMatrix, float4(root + up * height + wind, 1.0));

    v0.uv = float2(0.0, 0.0);
    v1.uv = float2(1.0, 0.0);
    v2.uv = float2(0.5, 1.0);

    v0.normal = groundNormal;
    v1.normal = groundNormal;
    v2.normal = up;

    v0.density = density;
    v1.density = density;
    v2.density = density;

    const uint vertexOffset = localID * 3;
    verts[vertexOffset + 0] = v0;
    verts[vertexOffset + 1] = v1;
    verts[vertexOffset + 2] = v2;

    tris[localID] = uint3(vertexOffset + 0, vertexOffset + 1, vertexOffset + 2);
}

struct FragmentOut
{
    float4 color : SV_Target0;
};

[shader("fragment")]
FragmentOut fragmentMain(VertexOut input)
{
    FragmentOut output;

    const float3 baseColor = float3(0.04, 0.10, 0.025);
    const float3 tipColor = float3(0.30, 0.55, 0.14);
    float3 albedo = lerp(baseColor, tipColor, saturate(input.uv.y));
    albedo *= 0.45 + 0.55 * saturate(input.density);

    const float3 lightDir = normalize(float3(0.5, 1.0, 0.3));
    const float ndotl = max(dot(normalize(input.normal), lightDir), 0.2);

    output.color = float4(albedo * ndotl, 1.0);
    return output;
}
