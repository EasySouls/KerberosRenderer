module particles;

public struct Particle
{
    public float3 position;
    public float size;
    public float3 velocity;
    public float life;

    public float4 color;

    public float3 acceleration;
    public float maxLife;
    public float4 startColor;
    public float4 endColor;
    public float startSize;
    public float endSize;

    public float2 subUVGrid;
    public float frameAspect;
    public uint texIndex;
}

public struct Counters
{
    public Atomic<uint> deadCount;
    public Atomic<uint> activeCount;
    public Atomic<uint> nextActiveCount;
    public Atomic<uint> activeListIndex;
};

public struct SpawnRequest
{
    public float3 emitterPosition;
    public uint spawnCount;

    public float minLife;
    public float maxLife;
    public uint texIdx;
    public float frameAspect;

    public float3 minVelocity;
    public float3 maxVelocity;

    public float3 minAcceleration;
    public float3 maxAcceleration;
    public float4 startColor;
    public float4 endColor;

    public float startSize;
    public float endSize;

    public float2 subUVGrid;
}

public struct ParticleFrameData
{
    public float4x4 viewProj;
    public float3 cameraUp;
    public float deltaTime;
    public float3 cameraRight;
    public float time;
    public float3 camPos;
    public float nearPlane;
    public float2 viewportSize;
    public float farPlane;
    public float exposureScale;
};
