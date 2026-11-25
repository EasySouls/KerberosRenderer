import particles;
import common;

[vk::binding(0, 0)]
StructuredBuffer<Particle> particlePool;
[vk::binding(2, 0)]
StructuredBuffer<uint> activeListA;
[vk::binding(3, 0)]
StructuredBuffer<uint> counters;
[vk::binding(4, 0)]
StructuredBuffer<uint> activeListB;

[vk::binding(1, 1)]
ConstantBuffer<ParticleFrameData> scene;

[vk::binding(0, 2)]
Texture2D particleTexture;
[vk::binding(1, 2)]
SamplerState particleSampler;
[vk::binding(2, 2)]
Texture2D sceneDepthTexture;
[vk::binding(3, 2)]
SamplerState pointSampler;

struct VertexOutput
{
    float4 position : SV_Position;
    float4 color : COLOR;
    float2 uv1 : TEXCOORD0;    // UV for current frame
    float2 uv2 : TEXCOORD1;    // UV for next frame
    float blendFactor : BLEND; // Transition between frames
    float viewZ : VIEWZ;       // View space Z for depth sorting
};

struct PSOutput
{
    float4 Color : SV_Target0;
    float Reactive : SV_Target1;
};

static const float2 QUAD_POSITIONS[6] = {
    float2(-0.5, -0.5), float2(0.5, -0.5), float2(-0.5, 0.5),
    float2(0.5, -0.5), float2(0.5, 0.5), float2(-0.5, 0.5)
};
static const float2 QUAD_UVS[6] = {
    float2(0.0, 1.0), float2(1.0, 1.0), float2(0.0, 0.0),
    float2(1.0, 1.0), float2(1.0, 0.0), float2(0.0, 0.0)
};

[shader("vertex")]
VertexOutput vertexMain(uint vertexID: SV_VulkanVertexID, uint instanceID: SV_VulkanInstanceID)
{
    VertexOutput output;

    uint poolIndex = counters[3] == 0 ? activeListA[instanceID] : activeListB[instanceID];
    Particle p = particlePool[poolIndex];

    float age = 1.0 - (p.life / p.maxLife);

    uint columns = (uint)max(1.0, p.subUVGrid.x);
    uint rows = (uint)max(1.0, p.subUVGrid.y);
    uint totalFrames = columns * rows;

    float frameProgress = age * (float)totalFrames;
    frameProgress = clamp(frameProgress, 0.0, (float)totalFrames - 1.0001);

    uint frame1 = (uint)floor(frameProgress);
    uint frame2 = min(frame1 + 1, totalFrames - 1);
    float blend = frac(frameProgress);

    float2 uvSize = float2(1.0 / (float)columns, 1.0 / (float)rows);

    float2 offset1 = float2((float)(frame1 % columns), (float)(frame1 / columns)) * uvSize;
    float2 offset2 = float2((float)(frame2 % columns), (float)(frame2 / columns)) * uvSize;

    float2 baseUV = QUAD_UVS[vertexID];
    output.uv1 = baseUV * uvSize + offset1;
    output.uv2 = baseUV * uvSize + offset2;
    output.blendFactor = blend;

    float2 quadPos = QUAD_POSITIONS[vertexID] * p.size;

    // quadPos.x *= p.frameAspect; // Adjust for frame aspect ratio

    float3 worldPos = p.position + (scene.cameraRight * quadPos.x) + (scene.cameraUp * quadPos.y);

    output.position = mul(scene.viewProj, float4(worldPos, 1.0));
    output.color = p.color;

    output.viewZ = output.position.w;

    return output;
}

[shader("fragment")]
PSOutput fragmentMain(VertexOutput input)
{
    float4 texColor1 = particleTexture.Sample(particleSampler, input.uv1);
    float4 texColor2 = particleTexture.Sample(particleSampler, input.uv2);
    float4 blendedTexColor = lerp(texColor1, texColor2, input.blendFactor);

    float4 finalColor = blendedTexColor * input.color;
    finalColor.rgb *= ExposureCompensation(scene.exposureScale);

    float2 screenUV = input.position.xy / scene.viewportSize;
    float rawDepth = sceneDepthTexture.SampleLevel(pointSampler, screenUV, 0).r;

    float n = max(scene.nearPlane, 0.01);
    float f = max(scene.farPlane, max(n + 0.01, 100));
    // Convert raw depth to linear depth
    float sceneLinearZ = n * f / (f - rawDepth * (f - n));

    float softnessDistance = 0.1; 
    float depthFade = saturate((sceneLinearZ - input.viewZ) / softnessDistance);
    //float depthFade = smoothstep(0.0, 1.0, (sceneLinearZ - input.viewZ) * 0.1);
    //finalColor *= depthFade;

    // Premultiply alpha for correct blending
    finalColor.rgb *= finalColor.a;

    if (finalColor.a < 0.01)
        discard;

    PSOutput output;
    // The 0 alpha is important, because the alpha of every pass before the bloom pass
    // is considered to be the bloom mask, and we don't want to bloom the particles.
    output.Color = float4(finalColor.rgb, 0);
    output.Reactive = 1.0;
    return output;
}
