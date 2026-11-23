import common;
import lights;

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
    float4 wind;             // x = dir.x, y = dir.y, z = strength, w = speed
    float4 wind2;            // x = gust strength, y = flutter strength, z = noise scale, w = time
    float4 color;            // xyz = base color, w = variation
    float4 tipColor;         // xyz = tip color, w = interactorCount
    float4 lod;              // x = lod0 distance, y = lod1 distance, z = cull distance, w = density scale
};

public struct GrassInteractor
{
    float3 position;         // World-space feet/capsule center
    float  radius;           // Influence radius in meters (e.g., 0.8f - 1.5f)
    float3 velocity;         // World-space XZ velocity (for directional push)
    float  strength;         // 1.0f = normal walk, 2.0f = sprint/dash/roll
    float  height;           // Capsule height in meters
    float  affectWhenStill;  // 1 = stationary interactors still bend grass
    float2 padding;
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

[[vk::binding(14, 0)]]
StructuredBuffer<GrassInteractor> Interactors;

public struct VertexOut
{
    public float4 position : SV_Position;
    public float3 worldPos;
    public float3 normal : NORMAL;
    public float2 uv : TEXCOORD0;
    public float density;
    public float variation;
    public float ao;
    public float crush;
};

public struct GrassPayload
{
    public uint chunkIndex;
    public uint lod;
    public uint bladeBudget;
};

static const uint BLADES_PER_GROUP = 24;
static const uint MAX_SEGMENTS     = 4;

static const uint MAX_VERTS_PER_BLADE = 2 * (MAX_SEGMENTS + 1); // 10
static const uint MAX_TRIS_PER_BLADE  = 2 * MAX_SEGMENTS;       // 8

static const uint MAX_VERTICES   = BLADES_PER_GROUP * MAX_VERTS_PER_BLADE; // 240
static const uint MAX_PRIMITIVES = BLADES_PER_GROUP * MAX_TRIS_PER_BLADE;  // 192

static const uint  BLADES_PER_CLUMP = 12;
static const float CLUMP_RADIUS     = 0.35;

static const uint MAX_INTERACTORS = 16;

// Interactor velocity is normalized against this speed. 
// A slow walk bends less than a sprint, and both Strength and speed feed the crush depth.
static const float TRAMPLE_REFERENCE_SPEED = 4.5;
// Below this speed an interactor counts as standing still.
static const float TRAMPLE_STILL_SPEED     = 0.35;
// Maximum tip rotation from trampling (radians, ~83 degrees).
static const float TRAMPLE_MAX_BEND        = 1.45;
// Wind bend plus trample bend is clamped here so blades never fold through the ground.
static const float TRAMPLE_MAX_TOTAL_BEND  = 1.60;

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
    return float(Hash(seed) & 0x00FFFFFFu) / 16777216.0;
}

float2 Rand2(uint seed)
{
    return float2(Rand(seed * 2u + 1u), Rand(seed * 2u + 2u));
}

float2 DiskSample(float2 u)
{
    const float r = sqrt(u.x);
    const float theta = 6.28318530718 * u.y;
    return float2(cos(theta), sin(theta)) * r;
}

float2 WorldXZToLocalUV(float2 worldXZ)
{
    const float2 delta = worldXZ - Constants.fieldOriginSize.xy;
    const float2 size = max(Constants.fieldOriginSize.zw, float2(0.0001, 0.0001));
    return float2(
        dot(delta, Constants.fieldAxisX.xy) / size.x + 0.5,
        dot(delta, Constants.fieldAxisZ.xy) / size.y + 0.5);
} 

bool IsFrustumVisible(float3 center, float radius)
{
    [unroll]
    for (int i = 0; i < 6; ++i)
    {
        if (dot(Constants.frustumPlanes[i].xyz, center) + Constants.frustumPlanes[i].w < -radius)
            return false;
    }
    return true;
}

[shader("amplification")]
[numthreads(1, 1, 1)]
void taskMain(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint chunkIndex = dispatchThreadID.x;
    const GrassChunk chunk = Chunks[chunkIndex];
    const uint bladeCount = uint(max(chunk.Params.y, 0.0));

    if (bladeCount == 0 || chunk.BoundsMin.w <= 0.001)
        return;
    
    if (!IsFrustumVisible(chunk.CenterAndRadius.xyz, chunk.CenterAndRadius.w))
        return;

    // Conservative AABB distance, better than sphere distance for long chunks.
    const float3 cam = Constants.cameraPos.xyz;
    const float3 closest = clamp(cam, chunk.BoundsMin.xyz, chunk.BoundsMax.xyz);
    const float distanceToChunk = distance(cam, closest);

    if (distanceToChunk > Constants.lod.z)
        return;

    uint lod = 0;
    if (distanceToChunk > chunk.Params.w)
        lod = 2;
    else if (distanceToChunk > chunk.Params.z)
        lod = 1;

    // Density-scaled blade budget.
    // Cheaper to dispatch fewer groups than to reject blades in the mesh shader.
    const float densityScale = saturate(chunk.BoundsMin.w * Constants.lod.w);
    uint budget = max(1u, uint(float(bladeCount) * densityScale));
    if (lod == 1)
        budget = max(1u, (budget + 1u) / 2u);
    else if (lod == 2)
        budget = max(1u, (budget + 3u) / 4u);
    budget = min(budget, bladeCount);

    GrassPayload payload;
    payload.chunkIndex = chunkIndex;
    payload.lod = lod;
    payload.bladeBudget = budget;

    const uint groupCount = (budget + BLADES_PER_GROUP - 1u) / BLADES_PER_GROUP;
    if (groupCount == 0)
        return;

    DispatchMesh(groupCount, 1, 1, payload);
}

float3 EvalBezier(float3 p0, float3 p1, float3 p2, float t)
{
    float u = 1.0 - t;
    return (u * u) * p0 + (2.0 * u * t) * p1 + (t * t) * p2;
}

float3 EvalBezierTangent(float3 p0, float3 p1, float3 p2, float t)
{
    return normalize(2.0 * (1.0 - t) * (p1 - p0) + 2.0 * t * (p2 - p1));
}

float3 RotateAroundAxis(float3 v, float3 axis, float angle)
{
    const float c = cos(angle);
    const float s = sin(angle);
    return v * c + cross(axis, v) * s + axis * dot(axis, v) * (1.0 - c);
}

/// Returns a normalized push direction and a 0..1 crush amount for one blade root.
/// The direction follows travel under the actor and turns radial toward the rim, so
/// there is no dead spot at the center and no fixed world-space bias.
void EvaluateTrample(
    float3 root,
    float2 fallbackDir,
    float radiusScale,
    uint interactorCount,
    out float3 outPushDir,
    out float outFlatten)
{
    outPushDir = float3(0.0, 0.0, 0.0);
    outFlatten = 0.0;

    float3 directionSum = float3(0.0, 0.0, 0.0);

    for (uint i = 0; i < interactorCount; ++i)
    {
        const GrassInteractor actor = Interactors[i];
        if (actor.radius <= 0.001)
            continue;

        const float3 toBlade = root - actor.position;

        // Vertical capsule test using the authored height: walking under a bridge or
        // jumping well above the field should not flatten grass.
        const float verticalLimit = max(actor.height, 0.5) + 0.5;
        if (abs(toBlade.y) > verticalLimit)
            continue;

        // Per-blade radius jitter softens the footprint boundary instead of leaving a
        // clean ring where deformation stops.
        const float radius = max(actor.radius * radiusScale, 1e-4);

        const float distXZ = length(toBlade.xz);
        if (distXZ >= radius)
            continue;

        const float speed = length(actor.velocity.xz);
        const float speedNorm = saturate(speed / TRAMPLE_REFERENCE_SPEED);
        if (actor.affectWhenStill < 0.5 && speed < TRAMPLE_STILL_SPEED)
            continue;

        // Smooth cubic falloff: 1.0 at center -> 0.0 at radius edge
        float falloff = saturate(1.0 - distXZ / radius);
        falloff = falloff * falloff * (3.0 - 2.0 * falloff);

        const float2 radialDir = (distXZ > 1e-4) ? (toBlade.xz / distXZ) : fallbackDir;
        const float2 moveDir = (speed > 1e-4) ? (actor.velocity.xz / speed) : float2(0.0, 0.0);

        // Underfoot blades follow the travel direction, rim blades part outward. The
        // radial weight fades at the center so the footprint centre is not a dead spot.
        const float radialWeight = saturate(distXZ / max(radius * 0.35, 1e-4));
        float2 pushXZ = radialDir * radialWeight +
            moveDir * (1.0 - 0.35 * radialWeight) * lerp(0.35, 1.0, speedNorm);
        if (length(pushXZ) < 1e-4)
            pushXZ = fallbackDir;
        pushXZ = normalize(pushXZ);

        // Standing still barely bends, walking bends, sprinting presses deepest.
        const float amplitude = lerp(0.55, 1.0, speedNorm) * saturate(actor.strength);
        const float weight = falloff * amplitude;

        directionSum += float3(pushXZ.x, 0.0, pushXZ.y) * weight;
        outFlatten = max(outFlatten, saturate(weight));
    }

    outPushDir = length(directionSum.xz) > 1e-4
        ? normalize(directionSum)
        : float3(fallbackDir.x, 0.0, fallbackDir.y);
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
    const uint bladeCount = uint(max(chunk.Params.y, 0.0));
    const uint bladeBudget = min(payload.bladeBudget, bladeCount);

    const uint groupFirst = groupID * BLADES_PER_GROUP;
    const uint active = bladeBudget > groupFirst
        ? min(BLADES_PER_GROUP, bladeBudget - groupFirst)
        : 0;

    // Segment count is uniform per group, so this branch is coherent.
    uint segments = min(max(uint(Constants.blade.w), 1u), MAX_SEGMENTS);
    if (payload.lod == 1)
        segments = min(segments, 2u);
    else if (payload.lod == 2)
        segments = 1u;

    const uint vertsPerBlade = 2u * (segments + 1u);
    const uint trisPerBlade = 2u * segments;

    const uint chunkSeed = uint(chunk.Params.x);
    const uint bladeIndex = groupFirst + localID;

    const uint clumpIndex = bladeIndex / BLADES_PER_CLUMP;
    const uint bladeInClump = bladeIndex % BLADES_PER_CLUMP;

    // LOD reduces the number of clumps, so widen them to keep the same coverage.
    const uint clumpCount = max(1u, (bladeBudget + BLADES_PER_CLUMP - 1u) / BLADES_PER_CLUMP);
    const uint clumpsPerAxis = max(1u, uint(ceil(sqrt(float(clumpCount)))));
    const float coverageScale = sqrt(float(max(bladeCount, 1u)) / float(max(bladeBudget, 1u)));

    const uint2 cell = uint2(clumpIndex % clumpsPerAxis, clumpIndex / clumpsPerAxis);
    const float2 chunkMin = chunk.BoundsMin.xz;
    const float2 chunkMax = chunk.BoundsMax.xz;
    const float2 chunkSize = max(chunkMax - chunkMin, float2(0.0001, 0.0001));
    const float2 cellSize = chunkSize / float(clumpsPerAxis);

    const float2 jitter = Rand2(chunkSeed * 73856093u + clumpIndex * 19349663u);
    const float2 cellCoord = float2(float(cell.x), float(cell.y));
    const float2 clumpCenter = chunkMin + (cellCoord + jitter) * cellSize;

    const float clumpRadius = CLUMP_RADIUS * coverageScale *
        lerp(0.7, 1.3, Rand(chunkSeed + clumpIndex * 83492791u));

    const float2 offset = DiskSample(Rand2(
        chunkSeed * 83492791u + clumpIndex * 19349663u + bladeInClump * 2654435761u)) * clumpRadius;

    const float2 worldXZ = clamp(
        clumpCenter + offset,
        chunkMin,
        chunkMax);
    const float2 uv = WorldXZToLocalUV(worldXZ);

    const float4 heightNormal = HeightNormal.SampleLevel(LinearClampSampler, uv, 0);
    const float4 densitySample = DensityMap.SampleLevel(LinearClampSampler, uv, 0);

    const float density = densitySample.x;
    const float variation = densitySample.y;
    const float valid = densitySample.w;

    const bool alive = (localID < active) && (valid >= 0.5) && (density > 0.001);

    // Compact alive blades within the subgroup so dead blades consume no
    // output vertex/primitive slots.
    const uint outSlot = WavePrefixCountBits(alive);
    const uint aliveCount = WaveActiveCountBits(alive);

    if (localID == 0)
        SetMeshOutputCounts(aliveCount * vertsPerBlade, aliveCount * trisPerBlade);

    GroupMemoryBarrierWithGroupSync();

    if (!alive)
        return;

    const float3 groundNormal = normalize(heightNormal.yzw);
    const float3 up = normalize(lerp(groundNormal, float3(0.0, 1.0, 0.0), 0.65));
    const float3 root = float3(worldXZ.x, heightNormal.x, worldXZ.y);

    // Sample GTAO once per blade at the static root, not per fragment. Grass is
    // not in the depth prepass, so per-fragment AO would pick up terrain
    // crevices behind the blade and shimmer as the blade moves.
    const float4 rootClip = mul(Constants.viewProjMatrix, float4(root, 1.0));
    const float2 rootUV = saturate(rootClip.xy / max(rootClip.w, 1e-5) * 0.5 + 0.5);
    const float rootScreenAO = AmbientOcclusion.SampleLevel(rootUV, 0).r;

    // Random blade facing so the field has volume.
    const float clumpYaw = 6.28318530718 * Rand(chunkSeed + clumpIndex * 1664525u + 17u);
    const float bladeYaw = 6.28318530718 * Rand(chunkSeed + bladeIndex * 1367130551u);
    // 65% shared clump direction + 35% individual blade variation
    const float yaw = lerp(clumpYaw, bladeYaw, 0.35);
    const float3 faceDir = float3(cos(yaw), 0.0, sin(yaw));
    const float3 side = normalize(cross(up, faceDir));

    const float heightScale = lerp(0.7, 1.3, variation);
    const float widthScale = lerp(0.8, 1.2, Rand(chunkSeed + bladeIndex * 747796405u));
    const float leanScale = lerp(-1.0, 1.0, Rand(chunkSeed + bladeIndex * 2891336453u));

    const float densityFactor = saturate(density * Constants.lod.w);

    float bladeHeight = Constants.blade.x * heightScale *
        lerp(0.35, 1.0, densityFactor);
    float bladeWidth = Constants.blade.y * widthScale *
        lerp(0.6, 1.0, densityFactor);

    const float distanceToCamera = distance(Constants.cameraPos.xyz, root);

    // Clamp the width in screen space so thin blades do not shimmer.
    bladeWidth = max(bladeWidth, distanceToCamera * 0.0015);

    const float2 windDir2 = normalize(Constants.wind.xy + float2(1e-5, 0.0));
    const float3 windDir = float3(windDir2.x, 0.0, windDir2.y);

    const float bladePhase = 6.28318530718 * Rand(chunkSeed + bladeIndex * 1013904223u);
    const float clumpPhase = 6.28318530718 * Rand(chunkSeed + clumpIndex * 1664525u);

    const float gust = 0.5 + 0.5 * sin(
        dot(worldXZ, windDir2) * Constants.wind2.z
        - Constants.wind2.w * Constants.wind.w
        + clumpPhase);

    const float gustBend = Constants.wind.z *
        (0.30 + Constants.wind2.x * gust * gust);

    const float flutter = Constants.wind2.y *
        sin(Constants.wind2.w * 3.0 + bladePhase);

    const float3 windBendDir = normalize(windDir + side * (flutter * 0.15));
    const float3 lean = side * (leanScale * bladeHeight * Constants.blade.z * 0.25);
    
    // Evaluate active interactors at the blade's root.
    const uint interactorCount = min(uint(Constants.tipColor.w), MAX_INTERACTORS);
    float3 trampleDir = windBendDir;
    float  trampleFlatten = 0.0;
    const float trampleRadiusScale = lerp(0.86, 1.14, Rand(chunkSeed + bladeIndex * 3266489917u));
    EvaluateTrample(root, float2(faceDir.x, faceDir.z), trampleRadiusScale,
                    interactorCount, trampleDir, trampleFlatten);

    // Per-blade stiffness keeps a trampled patch from folding as one rigid sheet.
    const float bladeStiffness = lerp(0.72, 1.15, Rand(chunkSeed + bladeIndex * 2246822519u));
    const float crush = trampleFlatten;

    // Wind is damped underfoot, then wind and crush become one tip angle. Rotating the
    // blade (instead of offsetting the control points and squashing height) keeps the
    // blade's arc length, so trampled grass folds over instead of stretching.
    const float windDamp        = lerp(1.0, 0.15, crush);
    const float windBendAmount  = (gustBend + flutter) * windDamp;
    const float windHorizontal  = bladeHeight * (Constants.blade.z + windBendAmount);
    const float windAngle       = asin(saturate(windHorizontal / max(bladeHeight, 1e-3)));
    const float crushAngle      = crush * TRAMPLE_MAX_BEND * bladeStiffness;
    const float bendAngle       = min(
        windAngle * lerp(1.0, 0.20, crush) + crushAngle,
        TRAMPLE_MAX_TOTAL_BEND);

    const float3 bendDir = normalize(
        lerp(windBendDir, trampleDir, saturate(crush * 1.35)) + float3(0.0, 1e-5, 0.0));

    float3 bendAxis = cross(up, bendDir);
    const float bendAxisLength = length(bendAxis);
    bendAxis = bendAxisLength > 1e-5
        ? bendAxis / bendAxisLength
        : normalize(cross(up, side) + float3(1e-5, 0.0, 0.0));

    const float3 dirMid = RotateAroundAxis(up, bendAxis, bendAngle * 0.55);
    const float3 dirTip = RotateAroundAxis(up, bendAxis, bendAngle);
    // Crushed blades compress slightly in addition to folding.
    const float foldedHeight = bladeHeight * lerp(1.0, 0.90, crush);

    const float3 p0 = root;
    const float3 p1 = root
        + dirMid * (foldedHeight * 0.55)
        + lean * 0.25;
    const float3 p2 = root
        + dirTip * foldedHeight
        + lean;

    // Update ribbon orientation so the blade face twists cleanly with the push direction
    const float3 sideAtT = normalize(cross(up, bendDir));

    const uint vertexOffset = outSlot * vertsPerBlade;
    const uint indexOffset = outSlot * trisPerBlade;

    for (uint s = 0; s <= segments; ++s)
    {
        const float t = float(s) / float(segments);

        const float width = max(
            bladeWidth * pow(1.0 - t, 0.7) * 0.5,
            bladeWidth * 0.05); // keep a visible tip for AA

        const float3 center = EvalBezier(p0, p1, p2, t);

        // Per-segment normal from the real curve tangent so bends catch light.
        const float3 tangent = normalize(EvalBezierTangent(p0, p1, p2, t) + float3(0.0, 1e-5, 0.0));
        const float3 n = normalize(cross(sideAtT, tangent));

        const float3 left = center - sideAtT * width;
        const float3 right = center + sideAtT * width;
        // Crushed blades sit in their own contact shadow instead of catching open sky.
        const float ao = lerp(0.35, 1.0, t) * lerp(1.0, rootScreenAO, 0.7) *
            lerp(1.0, 0.55, crush);

        VertexOut l;
        VertexOut r;

        l.position = mul(Constants.viewProjMatrix, float4(left, 1.0));
        r.position = mul(Constants.viewProjMatrix, float4(right, 1.0));
        l.worldPos = left;
        r.worldPos = right;
        // Tilt left/right normals outward for a rounded cross-section
        l.normal = normalize(n - sideAtT * 0.35);
        r.normal = normalize(n + sideAtT * 0.35);
        l.uv = float2(0.0, t);
        r.uv = float2(1.0, t);
        l.density = density;
        r.density = density;
        l.variation = variation;
        r.variation = variation;
        l.ao = ao;
        r.ao = ao;
        l.crush = crush;
        r.crush = crush;

        const uint v = vertexOffset + s * 2;
        verts[v + 0] = l;
        verts[v + 1] = r;
    }

    for (uint s = 0; s < segments; ++s)
    {
        const uint v = vertexOffset + s * 2;
        const uint i = indexOffset + s * 2;

        tris[i + 0] = uint3(v + 0, v + 1, v + 2);
        tris[i + 1] = uint3(v + 1, v + 3, v + 2);
    }
}

struct FragmentOut
{
    float4 color : SV_Target0;
};

float SampleCsmShadow(float3 worldPos, float3 normal, float viewSpaceZ)
{
    const float depth = abs(viewSpaceZ);
    uint cascade = 0;

    for (uint i = 0; i < 3; ++i)
    {
        if (depth > Scene.cascadeSplits[i])
            cascade = i + 1;
    }

    const uint width = uint(Scene.shadowMapSize.x);
    const uint height = uint(Scene.shadowMapSize.y);
    const float2 texelSize = 1.0 / float2(width, height);

    // Normal offset bias.
    const float3 biasedWorldPos = worldPos + normal * (texelSize.x * 5.0);

    const float4 lightSpace =
        mul(Scene.lightSpaceMatrices[cascade], float4(biasedWorldPos, 1.0));

    const float3 proj = lightSpace.xyz / lightSpace.w;
    const float2 uv = proj.xy * 0.5 + 0.5;

    if (proj.z > 1.0 || any(uv < 0.0) || any(uv > 1.0))
        return 0.0; // no occlusion outside the cascade

    const float referenceDepth = proj.z - 0.0001;
    return ShadowMap.SampleCmp(float3(uv, float(cascade)), referenceDepth);
}

[shader("fragment")]
FragmentOut fragmentMain(VertexOut input, bool isFrontFace : SV_IsFrontFace)
{
    FragmentOut output;

    float3 V = normalize(Constants.cameraPos.xyz - input.worldPos);

    float3 N = normalize(input.normal);
    if (!isFrontFace)
        N = -N;

    // The scene projection flips Y for Vulkan, so also guarantee that the
    // visible side normal faces the camera.
    if (dot(N, V) < 0.0)
        N = -N;

    const float heightT = saturate(input.uv.y);
    const float crush = saturate(input.crush);

    float3 albedo = lerp(
        Constants.color.rgb,
        Constants.tipColor.rgb,
        heightT);

    // Per-texel variation baked into DensityMap.g.
    albedo *= lerp(
        1.0 - Constants.color.w,
        1.0 + Constants.color.w,
        input.variation);

    // Thinner / sparser blades are slightly darker.
    albedo *= lerp(0.75, 1.0, saturate(input.density));

    // Trampled grass shows its underside
    const float3 crushedAlbedo =
        (Constants.color.rgb * 0.65 + Constants.tipColor.rgb * 0.12) *
        float3(1.0, 0.92, 0.72);
    albedo = lerp(albedo, crushedAlbedo, crush * 0.65);

    const float3 L = normalize(GlobalLightingData.sunDirection.xyz);
    const float3 sunRadiance =
        GlobalLightingData.sunColor.rgb *
        GlobalLightingData.sunColor.w *      // lux
        GlobalLightingData.sunDirection.w;   // sun enabled

    const float viewSpaceZ = mul(Scene.view, float4(input.worldPos, 1.0)).z;
    const float sunVisibility = 1.0 - SampleCsmShadow(input.worldPos, N, viewSpaceZ);

    const float wrap = 0.35;
    const float ndl = saturate((dot(N, L) + wrap) / (1.0 + wrap));

    // Backlight/transmission: strongest when the sun is behind the blade.
    const float back = pow(saturate(dot(-N, L)), 2.0);
    const float thickness = lerp(0.25, 1.0, heightT);

    const float3 diffuse = albedo * sunRadiance * ndl * sunVisibility;

    // Crushed blades should not be thin upright leaves
    const float3 transmission =
        albedo * Constants.tipColor.rgb * sunRadiance *
        back * sunVisibility * thickness * 0.6 * (1.0 - 0.85 * crush);

    const float ao = input.ao;

    const float environmentIntensity = GlobalLightingData.lightingParams.y;
    const float3 irradiance = IrradianceMap.Sample(N).rgb;
    const float3 ambient = irradiance * environmentIntensity * albedo * ao;

    // Subtle strand sheen.
    const float3 H = normalize(L + V + float3(0.0, 1e-5, 0.0));
    const float sheen = pow(saturate(dot(N, H)), 32.0) * 0.08 * heightT * (1.0 - crush);
    const float3 specular = sunRadiance * sheen * sunVisibility;

    // Very cheap specular IBL; keep it subtle so grass does not look plastic.
    const float roughness = 0.85;
    const float3 R = reflect(-V, N);
    const float3 prefiltered = PrefilteredEnvironment.SampleLevel(R, roughness * 8.0).rgb;
    const float2 brdf = BrdfLut.Sample(float2(max(dot(N, V), 0.0), roughness)).rg;
    const float3 specularAmbient =
        prefiltered * environmentIntensity * (0.04 * brdf.x + brdf.y) * ao;

    const float3 color = diffuse + transmission + ambient + specular +
        specularAmbient * 0.35;

    // Fade distant blades toward the field's base color so the cull transition
    // is less visible.
    const float cameraDistance = distance(Constants.cameraPos.xyz, input.worldPos);
    const float farFade = saturate(
        (cameraDistance - Constants.lod.y) /
        max(Constants.lod.z - Constants.lod.y, 0.001));
    const float3 farTint = lerp(Constants.color.rgb, Constants.tipColor.rgb, 0.35) * 0.75;
    const float3 displayColor = lerp(color, farTint, farFade * 0.45);

    output.color = float4(displayColor, 1.0);
    return output;
}
