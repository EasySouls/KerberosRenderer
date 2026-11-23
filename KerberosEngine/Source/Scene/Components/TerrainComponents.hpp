#pragma once

#include "Renderer/Terrain/GrassTypes.hpp"
#include "Assets/Asset.hpp"
#include "Core/UUID.hpp"

#include <cstdint>

#include <glm/glm.hpp>

namespace Kerberos {

struct GrassFieldComponent
{
    glm::vec2 Size{100.0f, 100.0f};
    float Density = 20.0f; // blades/m^2
    float BladeHeight = 0.6f;
    float BladeWidth = 0.03f;
    float BladeCurvature = 0.35f;
    uint32_t BladeSegments = 16;

    glm::vec4 BaseColor{0.05f, 0.12f, 0.03f, 1.0f};
    glm::vec4 TipColor{0.35f, 0.55f, 0.15f, 1.0f};
    float ColorVariation = 0.15f;

    float WindStrength = 0.35f;
    float WindSpeed = 1.0f;
    float GustStrength = 0.8f;
    float FlutterStrength = 0.15f;

    float InteractionRadius = 1.0f;
    float InteractionStrength = 1.0f;
    float RecoveryRate = 3.0f;

    float LOD0Distance = 35.0f;
    float LOD1Distance = 100.0f;
    float CullDistance = 150.0f;

    GrassGroundSource GroundSource = GrassGroundSource::Auto;

    /// When true, the plane source uses the field entity's world Y as its height.
    bool PlaneUseEntityHeight = true;
    float PlaneY = 0.0f;

    AssetHandle Heightmap = AssetHandle::Invalid();
    glm::vec2 HeightmapWorldSize{100.0f, 100.0f};
    float HeightScale = 1.0f;
    float HeightOffset = 0.0f;

    /// Reconciles authored raster orientation with the engine texture import flip.
    bool HeightmapFlipY = true;
    bool HeightmapClampToEdge = true;

    AssetHandle GroundMesh = AssetHandle::Invalid();
    AssetHandle DensityMask = AssetHandle::Invalid();
    uint32_t BakeResolution = 512;
    uint32_t Seed = 0;

    bool Enabled = true;
};

struct GrassInteractorComponent
{
    float Radius = 0.4f;
    float Height = 1.8f;
    float Strength = 1.0f;
    bool AffectWhenStill = true;
    bool Enabled = true;

    /// Manual velocity used when neither auto calculation nor a rigidbody is selected.
    /// Scripts may also write this at runtime.
    glm::vec3 Velocity{0.0f};

    /// Derive the velocity from this entity's world-space movement between frames.
    bool AutoCalculateVelocity = true;

    /// Read the velocity from a RigidBody3DComponent instead of deriving it. Only dynamic
    /// bodies report solver velocity, static and kinematic bodies fall back to auto.
    bool UseRigidbodyForVelocityCalculation = false;

    /// Entity that owns the rigidbody when it is not this entity. Invalid means this entity.
    UUID RigidbodyEntity = UUID::Invalid();
};

}
