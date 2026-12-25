#include "SceneSerializer.hpp"

#include "Assets/AssetManager.hpp"
#include "Scene/Components.hpp"
#include "Scene/Components/AIComponents.hpp"
#include "AI/AIKeys.hpp"
#include "Scene/Components/AnimationComponents.hpp"
#include "Scene/Components/AudioComponents.hpp"
#include "Scene/Components/ParticleComponents.hpp"
#include "Scene/Components/PhysicsComponents.hpp"
#include "Scene/Components/TerrainComponents.hpp"
#include "Scene/Entity.hpp"
#include "Scripting/ScriptClass.hpp"
#include "Scripting/ScriptEngine.hpp"
#include "Scripting/ScriptUtils.hpp"
#include "Serialization/ScriptFieldSerializer.hpp"
#include "SerializationUtils.hpp"
#include "Profiling/Profilers.hpp"

#include <glm/glm.hpp>

#include <algorithm>
#include <fstream>
#include <type_traits>
#include <yaml-cpp/yaml.h>

import Kerberos;

namespace Kerberos {

namespace {

const char* AudioAttenuationToString(const AudioAttenuation attenuation)
{
    switch (attenuation)
    {
        case AudioAttenuation::None:        return "None";
        case AudioAttenuation::Inverse:     return "Inverse";
        case AudioAttenuation::Linear:      return "Linear";
        case AudioAttenuation::Exponential: return "Exponential";
    }
    return "Inverse";
}

AudioAttenuation AudioAttenuationFromString(const std::string& value, const AudioAttenuation fallback)
{
    if (value == "None") return AudioAttenuation::None;
    if (value == "Inverse") return AudioAttenuation::Inverse;
    if (value == "Linear") return AudioAttenuation::Linear;
    if (value == "Exponential") return AudioAttenuation::Exponential;
    return fallback;
}

const char* AudioBusToString(const AudioBus bus)
{
    switch (bus)
    {
        case AudioBus::Sfx:   return "Sfx";
        case AudioBus::Music: return "Music";
        case AudioBus::Ui:    return "Ui";
    }
    return "Sfx";
}

AudioBus AudioBusFromString(const std::string& value, const AudioBus fallback)
{
    if (value == "Sfx") return AudioBus::Sfx;
    if (value == "Music") return AudioBus::Music;
    if (value == "Ui") return AudioBus::Ui;
    return fallback;
}

template <typename T>
T ReadOptional(const YAML::Node& node, const char* key, const T& fallback)
{
    const YAML::Node value = node[key];
    return value ? value.as<T>() : fallback;
}

const char* BlackboardTypeName(const BlackboardValue& value)
{
    return std::visit([]<typename Type>([[maybe_unused]] const Type& typedValue) -> const char* {
        using T = std::decay_t<Type>;
        if constexpr (std::is_same_v<T, bool>) return "Bool";
        else if constexpr (std::is_same_v<T, std::int64_t>) return "Int";
        else if constexpr (std::is_same_v<T, float>) return "Float";
        else if constexpr (std::is_same_v<T, glm::vec3>) return "Vec3";
        else if constexpr (std::is_same_v<T, UUID>) return "Entity";
        else return "String";
    }, value);
}

void SerializeBlackboardValue(YAML::Emitter& out, const BlackboardValue& value)
{
    std::visit([&out]<typename Type>(const Type& typedValue) {
        using T = std::decay_t<Type>;
        if constexpr (std::is_same_v<T, UUID>)
            out << static_cast<std::uint64_t>(typedValue);
        else
            out << typedValue;
    }, value);
}

bool DeserializeBlackboardValue(const YAML::Node& node, BlackboardValue& out)
{
    const std::string type = node["Type"].as<std::string>("");
    const YAML::Node valueNode = node["Value"];

    if (type == "Bool")
    {
        out = valueNode.as<bool>(false);
        return true;
    }
    if (type == "Int")
    {
        out = valueNode.as<std::int64_t>(0);
        return true;
    }
    if (type == "Float")
    {
        out = valueNode.as<float>(0.0f);
        return true;
    }
    if (type == "Vec3")
    {
        out = valueNode.as<glm::vec3>(glm::vec3(0.0f));
        return true;
    }
    if (type == "Entity")
    {
        out = UUID(valueNode.as<std::uint64_t>(0));
        return true;
    }
    if (type == "String")
    {
        out = valueNode.as<std::string>("");
        return true;
    }

    return false;
}

} // namespace

static void SerializeEntity(YAML::Emitter& out, const Entity entity)
{
    KBR_TRACY_FUNCTION();

    out << YAML::BeginMap;

    out << YAML::Key << "Entity" << YAML::Value << entity.GetUUID();

    if (entity.HasComponent<TagComponent>()) {
        out << YAML::Key << "TagComponent";
        out << YAML::BeginMap;
        const auto& tag = entity.GetComponent<TagComponent>().Tag;
        out << YAML::Key << "Tag" << YAML::Value << tag;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<TransformComponent>()) {
        out << YAML::Key << "TransformComponent";
        out << YAML::BeginMap;

        const auto& transform = entity.GetComponent<TransformComponent>();
        out << YAML::Key << "Translation" << YAML::Value << transform.Translation;
        out << YAML::Key << "Rotation" << YAML::Value << transform.Rotation;
        out << YAML::Key << "Scale" << YAML::Value << transform.Scale;

        out << YAML::EndMap;
    }

    if (entity.HasComponent<SpriteRendererComponent>()) {
        out << YAML::Key << "SpriteRendererComponent";
        out << YAML::BeginMap;

        const auto& color = entity.GetComponent<SpriteRendererComponent>().Color;
        out << YAML::Key << "Color" << YAML::Value << color;

        out << YAML::EndMap;
    }

    if (entity.HasComponent<CameraComponent>()) {
        out << YAML::Key << "CameraComponent";
        out << YAML::BeginMap;

        const auto& cameraComponent = entity.GetComponent<CameraComponent>();
        const auto& camera = cameraComponent.Camera;

        out << YAML::Key << "Camera" << YAML::Value;
        out << YAML::BeginMap;

        out << YAML::Key << "ProjectionType" << YAML::Value << static_cast<int>(camera.GetProjectionType());
        out << YAML::Key << "PerspectiveFOV" << YAML::Value << camera.GetPerspectiveFov();
        out << YAML::Key << "PerspectiveNear" << YAML::Value << camera.GetPerspectiveNearClip();
        out << YAML::Key << "PerspectiveFar" << YAML::Value << camera.GetPerspectiveFarClip();
        out << YAML::Key << "OrthographicSize" << YAML::Value << camera.GetOrthographicSize();
        out << YAML::Key << "OrthographicNear" << YAML::Value << camera.GetOrthographicNearClip();
        out << YAML::Key << "OrthographicFar" << YAML::Value << camera.GetOrthographicFarClip();
        out << YAML::EndMap;

        out << YAML::Key << "IsPrimary" << YAML::Value << cameraComponent.IsPrimary;
        out << YAML::Key << "FixedAspectRatio" << YAML::Value << cameraComponent.FixedAspectRatio;

        out << YAML::EndMap;
    }

    if (entity.HasComponent<HierarchyComponent>()) {
        out << YAML::Key << "HierarchyComponent";
        out << YAML::BeginMap;
        const auto& hierarchy = entity.GetComponent<HierarchyComponent>();
        out << YAML::Key << "Parent" << YAML::Value << hierarchy.Parent;
        out << YAML::Key << "Children" << YAML::Value << YAML::BeginSeq;
        for (const auto& child : hierarchy.Children) {
            out << child;
        }
        out << YAML::EndSeq;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<ScriptComponent>()) {
        out << YAML::Key << "ScriptComponent";
        out << YAML::BeginMap;
        const auto& script = entity.GetComponent<ScriptComponent>();
        out << YAML::Key << "Scripts" << YAML::Value << YAML::BeginSeq;

        for (const auto& className : script.ClassNames) {
            out << YAML::BeginMap;
            out << YAML::Key << "ClassName" << YAML::Value << className;
            out << YAML::Key << "ScriptFields" << YAML::Value << YAML::BeginSeq;

            const auto& fieldInitializers = ScriptEngine::GetScriptFieldInitializerMap(entity, className);

            if (!fieldInitializers.empty()) {
                for (const auto& [name, field] : fieldInitializers) {
                    out << YAML::BeginMap;
                    out << YAML::Key << "Name" << YAML::Value << name;
                    out << YAML::Key << "Type" << YAML::Value << ScriptUtils::ScriptFieldTypeToString(field.Field.Type);
                    ScriptFieldSerializer::Serialize(out, field);
                    out << YAML::EndMap;
                }
            }

            out << YAML::EndSeq;
            out << YAML::EndMap;
        }

        out << YAML::EndSeq;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<NativeScriptComponent>()) {
    }

    if (entity.HasComponent<DirectionalLightComponent>()) {
        out << YAML::Key << "DirectionalLightComponent";
        out << YAML::BeginMap;
        const auto& directionalLight = entity.GetComponent<DirectionalLightComponent>();
        out << YAML::Key << "Color" << YAML::Value << directionalLight.Light.Color;
        out << YAML::Key << "Direction" << YAML::Value << directionalLight.Light.Direction;
        out << YAML::Key << "Intensity" << YAML::Value << directionalLight.Light.Intensity;
        out << YAML::Key << "IntensityUnit" << YAML::Value << "Lux";
        out << YAML::EndMap;
    }

    if (entity.HasComponent<PointLightComponent>()) {
        out << YAML::Key << "PointLightComponent";
        out << YAML::BeginMap;
        const auto& pointLight = entity.GetComponent<PointLightComponent>();
        out << YAML::Key << "Color" << YAML::Value << pointLight.Light.Color;
        out << YAML::Key << "Intensity" << YAML::Value << pointLight.Light.Intensity;
        out << YAML::Key << "Radius" << YAML::Value << pointLight.Light.Radius;
        out << YAML::Key << "IntensityUnit" << YAML::Value << "Candela";
        out << YAML::EndMap;
    }

    if (entity.HasComponent<SpotLightComponent>()) {
        out << YAML::Key << "SpotLightComponent";
        out << YAML::BeginMap;
        const auto& spotLight = entity.GetComponent<SpotLightComponent>();
        out << YAML::Key << "Color" << YAML::Value << spotLight.Light.Color;
        out << YAML::Key << "Direction" << YAML::Value << spotLight.Light.Direction;
        out << YAML::Key << "Intensity" << YAML::Value << spotLight.Light.Intensity;
        out << YAML::Key << "Radius" << YAML::Value << spotLight.Light.Radius;
        out << YAML::Key << "CutOffAngleRadians" << YAML::Value << spotLight.Light.CutOffAngleRadians;
        out << YAML::Key << "OuterCutOffAngleRadians" << YAML::Value << spotLight.Light.OuterCutOffAngleRadians;
        out << YAML::Key << "IntensityUnit" << YAML::Value << "Candela";
        out << YAML::EndMap;
    }

    if (entity.HasComponent<RigidBody3DComponent>()) {
        out << YAML::Key << "RigidBody3DComponent";
        out << YAML::BeginMap;
        const auto& rigidBody = entity.GetComponent<RigidBody3DComponent>();
        out << YAML::Key << "Mass" << YAML::Value << rigidBody.Mass;
        out << YAML::Key << "Type" << YAML::Value << static_cast<int>(rigidBody.Type);
        out << YAML::Key << "Velocity" << YAML::Value << rigidBody.Velocity;
        out << YAML::Key << "AngularVelocity" << YAML::Value << rigidBody.AngularVelocity;
        out << YAML::Key << "UseGravity" << YAML::Value << rigidBody.UseGravity;
        out << YAML::Key << "Friction" << YAML::Value << rigidBody.Friction;
        out << YAML::Key << "Restitution" << YAML::Value << rigidBody.Restitution;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<BoxCollider3DComponent>()) {
        out << YAML::Key << "BoxCollider3DComponent";
        out << YAML::BeginMap;
        const auto& boxCollider = entity.GetComponent<BoxCollider3DComponent>();
        out << YAML::Key << "Size" << YAML::Value << boxCollider.Size;
        out << YAML::Key << "Offset" << YAML::Value << boxCollider.Offset;
        out << YAML::Key << "IsTrigger" << YAML::Value << boxCollider.IsTrigger;
        out << YAML::Key << "Enabled" << YAML::Value << boxCollider.Enabled;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<SphereCollider3DComponent>()) {
        out << YAML::Key << "SphereCollider3DComponent";
        out << YAML::BeginMap;
        const auto& sphereCollider = entity.GetComponent<SphereCollider3DComponent>();
        out << YAML::Key << "Radius" << YAML::Value << sphereCollider.Radius;
        out << YAML::Key << "Offset" << YAML::Value << sphereCollider.Offset;
        out << YAML::Key << "IsTrigger" << YAML::Value << sphereCollider.IsTrigger;
        out << YAML::Key << "Enabled" << YAML::Value << sphereCollider.Enabled;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<CapsuleCollider3DComponent>()) {
        out << YAML::Key << "CapsuleCollider3DComponent";
        out << YAML::BeginMap;
        const auto& capsuleCollider = entity.GetComponent<CapsuleCollider3DComponent>();
        out << YAML::Key << "Radius" << YAML::Value << capsuleCollider.Radius;
        out << YAML::Key << "Height" << YAML::Value << capsuleCollider.Height;
        out << YAML::Key << "Offset" << YAML::Value << capsuleCollider.Offset;
        out << YAML::Key << "IsTrigger" << YAML::Value << capsuleCollider.IsTrigger;
        out << YAML::Key << "Enabled" << YAML::Value << capsuleCollider.Enabled;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<MeshCollider3DComponent>()) {
        out << YAML::Key << "MeshCollider3DComponent";
        out << YAML::BeginMap;
        const auto& meshCollider = entity.GetComponent<MeshCollider3DComponent>();
        out << YAML::Key << "Mesh" << YAML::Value
            << (meshCollider.Mesh ? meshCollider.Mesh->GetHandle() : UUID::Invalid());
        out << YAML::Key << "IsTrigger" << YAML::Value << meshCollider.IsTrigger;
        out << YAML::Key << "Enabled" << YAML::Value << meshCollider.Enabled;
        out << YAML::Key << "Offset" << YAML::Value << meshCollider.Offset;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<StaticMeshComponent>()) {
        out << YAML::Key << "StaticMeshComponent";
        out << YAML::BeginMap;
        const auto& staticMesh = entity.GetComponent<StaticMeshComponent>();
        const AssetHandle meshHandle = staticMesh.StaticMesh ? staticMesh.StaticMesh->GetHandle() : UUID::Invalid();
        out << YAML::Key << "Mesh" << YAML::Value << meshHandle;
        const AssetHandle materialHandle =
            staticMesh.MeshMaterial ? staticMesh.MeshMaterial->GetHandle() : UUID::Invalid();
        out << YAML::Key << "Material" << YAML::Value << materialHandle;
        out << YAML::Key << "Visible" << YAML::Value << staticMesh.Visible;
        out << YAML::Key << "CastShadows" << YAML::Value << staticMesh.CastShadows;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<ModelComponent>()) {
        out << YAML::Key << "ModelComponent";
        out << YAML::BeginMap;
        const auto& modelComponent = entity.GetComponent<ModelComponent>();
        out << YAML::Key << "ModelAsset" << YAML::Value << modelComponent.ModelAsset;
        out << YAML::Key << "Visible" << YAML::Value << modelComponent.Visible;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<EnvironmentComponent>()) {
        out << YAML::Key << "EnvironmentComponent";
        out << YAML::BeginMap;
        const auto& environmentComponent = entity.GetComponent<EnvironmentComponent>();
        out << YAML::Key << "SkyboxTexture" << YAML::Value << environmentComponent.SkyboxTexture;
        out << YAML::Key << "IsSkyboxEnabled" << YAML::Value << environmentComponent.IsSkyboxEnabled;
        out << YAML::Key << "Intensity" << YAML::Value << environmentComponent.Intensity;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<UICanvasComponent>()) {
        out << YAML::Key << "UICanvasComponent";
        out << YAML::BeginMap;
        const auto& canvas = entity.GetComponent<UICanvasComponent>();
        out << YAML::Key << "Visible" << YAML::Value << canvas.Visible;
        out << YAML::Key << "SortOrder" << YAML::Value << canvas.SortOrder;
        out << YAML::Key << "InputEnabled" << YAML::Value << canvas.InputEnabled;
        out << YAML::Key << "BlockSceneInput" << YAML::Value << canvas.BlockSceneInput;
        out << YAML::Key << "ScaleMode" << YAML::Value << ToString(canvas.ScaleMode);
        out << YAML::Key << "ReferenceHeight" << YAML::Value << canvas.ReferenceHeight;
        out << YAML::Key << "ReferenceWidth" << YAML::Value << canvas.ReferenceWidth;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<UIElementComponent>()) {
        out << YAML::Key << "UIElementComponent";
        out << YAML::BeginMap;
        const auto& element = entity.GetComponent<UIElementComponent>();

        out << YAML::Key << "Type" << YAML::Value << ToString(element.Type);
        out << YAML::Key << "Space" << YAML::Value << ToString(element.Space);
        out << YAML::Key << "Anchor" << YAML::Value << ToString(element.Anchor);
        out << YAML::Key << "Pivot" << YAML::Value << element.Pivot;
        out << YAML::Key << "Offset" << YAML::Value << element.Offset;
        out << YAML::Key << "Size" << YAML::Value << element.Size;
        out << YAML::Key << "Margin" << YAML::Value << element.Margin;
        out << YAML::Key << "SortOrder" << YAML::Value << element.SortOrder;
        out << YAML::Key << "Visible" << YAML::Value << element.Visible;
        out << YAML::Key << "Interactable" << YAML::Value << element.Interactable;
        out << YAML::Key << "ClipChildren" << YAML::Value << element.ClipChildren;
        out << YAML::Key << "Opacity" << YAML::Value << element.Opacity;

        out << YAML::Key << "Color" << YAML::Value << element.Color;
        out << YAML::Key << "GradientColor" << YAML::Value << element.GradientColor;
        out << YAML::Key << "GradientDirection" << YAML::Value << ToString(element.GradientDirection);
        out << YAML::Key << "BorderColor" << YAML::Value << element.BorderColor;
        out << YAML::Key << "BorderWidth" << YAML::Value << element.BorderWidth;
        out << YAML::Key << "CornerRadius" << YAML::Value << element.CornerRadius;
        out << YAML::Key << "Texture" << YAML::Value << element.Texture;

        out << YAML::Key << "Text" << YAML::Value << element.Text;
        out << YAML::Key << "FontPath" << YAML::Value << element.FontPath;
        out << YAML::Key << "FontSize" << YAML::Value << element.FontSize;
        out << YAML::Key << "TextAlign" << YAML::Value << ToString(element.TextAlign);
        out << YAML::Key << "WrapWidth" << YAML::Value << element.WrapWidth;
        out << YAML::Key << "TextColor" << YAML::Value << element.TextColor;
        out << YAML::Key << "ShadowColor" << YAML::Value << element.ShadowColor;
        out << YAML::Key << "ShadowOffset" << YAML::Value << element.ShadowOffset;

        out << YAML::Key << "HoverColor" << YAML::Value << element.HoverColor;
        out << YAML::Key << "PressColor" << YAML::Value << element.PressColor;
        out << YAML::Key << "DisabledColor" << YAML::Value << element.DisabledColor;

        out << YAML::Key << "Value" << YAML::Value << element.Value;
        out << YAML::Key << "FillColor" << YAML::Value << element.FillColor;
        out << YAML::Key << "BackgroundColor" << YAML::Value << element.BackgroundColor;
        out << YAML::Key << "FillDirection" << YAML::Value << ToString(element.FillDirection);

        out << YAML::Key << "IsOn" << YAML::Value << element.IsOn;
        out << YAML::Key << "Placeholder" << YAML::Value << element.Placeholder;
        out << YAML::Key << "MaxLength" << YAML::Value << element.MaxLength;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<TextComponent>()) {
        out << YAML::Key << "TextComponent";
        out << YAML::BeginMap;
        const auto& textComponent = entity.GetComponent<TextComponent>();
        out << YAML::Key << "Text" << YAML::Value << textComponent.Text;
        out << YAML::Key << "FontSize" << YAML::Value << textComponent.FontSize;
        out << YAML::Key << "Color" << YAML::Value << textComponent.Color;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<AudioSource3DComponent>()) {
        out << YAML::Key << "AudioSource3DComponent";
        out << YAML::BeginMap;
        const auto& audioSource = entity.GetComponent<AudioSource3DComponent>();
        out << YAML::Key << "SoundAsset" << YAML::Value
            << (audioSource.SoundAsset ? audioSource.SoundAsset->GetHandle() : UUID::Invalid());
        out << YAML::Key << "Loop" << YAML::Value << audioSource.Loop;
        out << YAML::Key << "PlayOnStart" << YAML::Value << audioSource.PlayOnStart;
        out << YAML::Key << "Volume" << YAML::Value << audioSource.Volume;
        out << YAML::Key << "Pitch" << YAML::Value << audioSource.Pitch;
        out << YAML::Key << "Bus" << YAML::Value << AudioBusToString(audioSource.Bus);
        out << YAML::Key << "MinDistance" << YAML::Value << audioSource.MinDistance;
        out << YAML::Key << "MaxDistance" << YAML::Value << audioSource.MaxDistance;
        out << YAML::Key << "Rolloff" << YAML::Value << audioSource.Rolloff;
        out << YAML::Key << "DopplerFactor" << YAML::Value << audioSource.DopplerFactor;
        out << YAML::Key << "AttenuationModel" << YAML::Value << AudioAttenuationToString(audioSource.AttenuationModel);
        out << YAML::Key << "InnerConeAngle" << YAML::Value << audioSource.InnerConeAngle;
        out << YAML::Key << "OuterConeAngle" << YAML::Value << audioSource.OuterConeAngle;
        out << YAML::Key << "OuterConeGain" << YAML::Value << audioSource.OuterConeGain;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<AudioSource2DComponent>()) {
        out << YAML::Key << "AudioSource2DComponent";
        out << YAML::BeginMap;
        const auto& audioSource = entity.GetComponent<AudioSource2DComponent>();
        out << YAML::Key << "SoundAsset" << YAML::Value
            << (audioSource.SoundAsset ? audioSource.SoundAsset->GetHandle() : UUID::Invalid());
        out << YAML::Key << "Loop" << YAML::Value << audioSource.Loop;
        out << YAML::Key << "PlayOnStart" << YAML::Value << audioSource.PlayOnStart;
        out << YAML::Key << "Volume" << YAML::Value << audioSource.Volume;
        out << YAML::Key << "Pitch" << YAML::Value << audioSource.Pitch;
        out << YAML::Key << "Bus" << YAML::Value << AudioBusToString(audioSource.Bus);
        out << YAML::EndMap;
    }

    if (entity.HasComponent<AudioListenerComponent>()) {
        out << YAML::Key << "AudioListenerComponent";
        out << YAML::BeginMap;
        const auto& audioListener = entity.GetComponent<AudioListenerComponent>();
        out << YAML::Key << "Volume" << YAML::Value << audioListener.Volume;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<ParticleEmitterComponent>()) {
        out << YAML::Key << "ParticleEmitterComponent";
        out << YAML::BeginMap;
        const auto& particleEmitter = entity.GetComponent<ParticleEmitterComponent>();
        out << YAML::Key << "IsActive" << YAML::Value << particleEmitter.IsActive;
        out << YAML::Key << "SpawnRate" << YAML::Value << particleEmitter.SpawnRate;
        out << YAML::Key << "MinLifetime" << YAML::Value << particleEmitter.MinLifetime;
        out << YAML::Key << "MaxLifetime" << YAML::Value << particleEmitter.MaxLifetime;
        out << YAML::Key << "MinVelocity" << YAML::Value << particleEmitter.MinVelocity;
        out << YAML::Key << "MaxVelocity" << YAML::Value << particleEmitter.MaxVelocity;
        out << YAML::Key << "MinAcceleration" << YAML::Value << particleEmitter.MinAcceleration;
        out << YAML::Key << "MaxAcceleration" << YAML::Value << particleEmitter.MaxAcceleration;
        out << YAML::Key << "StartColor" << YAML::Value << particleEmitter.StartColor;
        out << YAML::Key << "EndColor" << YAML::Value << particleEmitter.EndColor;
        out << YAML::Key << "EmissiveIntensity" << YAML::Value << particleEmitter.EmissiveIntensity;
        out << YAML::Key << "StartSize" << YAML::Value << particleEmitter.StartSize;
        out << YAML::Key << "EndSize" << YAML::Value << particleEmitter.EndSize;
        out << YAML::Key << "SubUVGrid" << YAML::Value << particleEmitter.SubUVGrid;
        out << YAML::Key << "ParticleTexture" << YAML::Value << particleEmitter.ParticleTexture;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<GrassFieldComponent>()) {
        out << YAML::Key << "GrassFieldComponent";
        out << YAML::BeginMap;
        const auto& field = entity.GetComponent<GrassFieldComponent>();

        out << YAML::Key << "Size" << YAML::Value << field.Size;
        out << YAML::Key << "Density" << YAML::Value << field.Density;
        out << YAML::Key << "BladeHeight" << YAML::Value << field.BladeHeight;
        out << YAML::Key << "BladeWidth" << YAML::Value << field.BladeWidth;
        out << YAML::Key << "BladeCurvature" << YAML::Value << field.BladeCurvature;
        out << YAML::Key << "BladeSegments" << YAML::Value << field.BladeSegments;
        out << YAML::Key << "BaseColor" << YAML::Value << field.BaseColor;
        out << YAML::Key << "TipColor" << YAML::Value << field.TipColor;
        out << YAML::Key << "ColorVariation" << YAML::Value << field.ColorVariation;
        out << YAML::Key << "WindStrength" << YAML::Value << field.WindStrength;
        out << YAML::Key << "WindSpeed" << YAML::Value << field.WindSpeed;
        out << YAML::Key << "GustStrength" << YAML::Value << field.GustStrength;
        out << YAML::Key << "FlutterStrength" << YAML::Value << field.FlutterStrength;
        out << YAML::Key << "InteractionRadius" << YAML::Value << field.InteractionRadius;
        out << YAML::Key << "InteractionStrength" << YAML::Value << field.InteractionStrength;
        out << YAML::Key << "RecoveryRate" << YAML::Value << field.RecoveryRate;
        out << YAML::Key << "LOD0Distance" << YAML::Value << field.LOD0Distance;
        out << YAML::Key << "LOD1Distance" << YAML::Value << field.LOD1Distance;
        out << YAML::Key << "CullDistance" << YAML::Value << field.CullDistance;
        out << YAML::Key << "GroundSource" << YAML::Value << static_cast<int>(field.GroundSource);
        out << YAML::Key << "PlaneUseEntityHeight" << YAML::Value << field.PlaneUseEntityHeight;
        out << YAML::Key << "PlaneY" << YAML::Value << field.PlaneY;
        out << YAML::Key << "Heightmap" << YAML::Value << field.Heightmap;
        out << YAML::Key << "HeightmapWorldSize" << YAML::Value << field.HeightmapWorldSize;
        out << YAML::Key << "HeightScale" << YAML::Value << field.HeightScale;
        out << YAML::Key << "HeightOffset" << YAML::Value << field.HeightOffset;
        out << YAML::Key << "HeightmapFlipY" << YAML::Value << field.HeightmapFlipY;
        out << YAML::Key << "HeightmapClampToEdge" << YAML::Value << field.HeightmapClampToEdge;
        out << YAML::Key << "GroundMesh" << YAML::Value << field.GroundMesh;
        out << YAML::Key << "DensityMask" << YAML::Value << field.DensityMask;
        out << YAML::Key << "BakeResolution" << YAML::Value << field.BakeResolution;
        out << YAML::Key << "Seed" << YAML::Value << field.Seed;
        out << YAML::Key << "Enabled" << YAML::Value << field.Enabled;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<GrassInteractorComponent>()) {
        out << YAML::Key << "GrassInteractorComponent";
        out << YAML::BeginMap;
        const auto& interactor = entity.GetComponent<GrassInteractorComponent>();
        out << YAML::Key << "Radius" << YAML::Value << interactor.Radius;
        out << YAML::Key << "Height" << YAML::Value << interactor.Height;
        out << YAML::Key << "Strength" << YAML::Value << interactor.Strength;
        out << YAML::Key << "AffectWhenStill" << YAML::Value << interactor.AffectWhenStill;
        out << YAML::Key << "Enabled" << YAML::Value << interactor.Enabled;
        out << YAML::Key << "Velocity" << YAML::Value << interactor.Velocity;
        out << YAML::Key << "AutoCalculateVelocity" << YAML::Value << interactor.AutoCalculateVelocity;
        out << YAML::Key << "UseRigidbodyForVelocityCalculation"
            << YAML::Value << interactor.UseRigidbodyForVelocityCalculation;
        out << YAML::Key << "RigidbodyEntity" << YAML::Value << interactor.RigidbodyEntity;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<PrefabInstanceComponent>()) {
        out << YAML::Key << "PrefabInstanceComponent";
        out << YAML::BeginMap;
        const auto& prefabInstance = entity.GetComponent<PrefabInstanceComponent>();
        out << YAML::Key << "PrefabAsset" << YAML::Value << prefabInstance.PrefabAsset;
        out << YAML::Key << "IsExpandedInHierarchy" << YAML::Value << prefabInstance.IsExpandedInHierarchy;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<SkinnedMeshComponent>()) {
        out << YAML::Key << "SkinnedMeshComponent";
        out << YAML::BeginMap;
        const auto& skinnedMesh = entity.GetComponent<SkinnedMeshComponent>();
        out << YAML::Key << "MeshAsset" << YAML::Value << skinnedMesh.MeshAsset;
        out << YAML::Key << "SkeletonAsset" << YAML::Value << skinnedMesh.SkeletonAsset;
        out << YAML::Key << "MaterialAsset" << YAML::Value << skinnedMesh.MaterialAsset;
        out << YAML::Key << "SkeletonEntity" << YAML::Value << skinnedMesh.SkeletonEntity;
        out << YAML::Key << "Visible" << YAML::Value << skinnedMesh.Visible;
        out << YAML::Key << "CastShadows" << YAML::Value << skinnedMesh.CastShadows;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<JointComponent>()) {
        out << YAML::Key << "JointComponent";
        out << YAML::BeginMap;
        out << YAML::Key << "JointIndex" << YAML::Value << entity.GetComponent<JointComponent>().JointIndex;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<SkeletonComponent>()) {
        out << YAML::Key << "SkeletonComponent";
        out << YAML::BeginMap;
        const auto& skin = entity.GetComponent<SkeletonComponent>();
        out << YAML::Key << "SkeletonAsset" << YAML::Value << skin.SkeletonAsset;
        out << YAML::Key << "JointEntities" << YAML::Value << YAML::BeginSeq;
        for (const auto& jointEntity : skin.JointEntities) {
            out << jointEntity;
        }
        out << YAML::EndSeq;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<AnimatorComponent>()) {
        out << YAML::Key << "AnimatorComponent";
        out << YAML::BeginMap;
        const auto& animation = entity.GetComponent<AnimatorComponent>();
        out << YAML::Key << "SkeletonEntity" << YAML::Value << animation.SkeletonEntity;
        out << YAML::Key << "AnimationClips" << YAML::Value << YAML::BeginSeq;
        for (const auto& clip : animation.AnimationClips) {
            out << clip;
        }
        out << YAML::EndSeq;
        out << YAML::Key << "ActiveClip" << YAML::Value << animation.ActiveClip;
        out << YAML::Key << "PlaybackSpeed" << YAML::Value << animation.PlaybackSpeed;
        out << YAML::Key << "IsPlaying" << YAML::Value << animation.IsPlaying;
        out << YAML::Key << "IsLooping" << YAML::Value << animation.IsLooping;
        out << YAML::Key << "PlayOnStart" << YAML::Value << animation.PlayOnStart;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<RagdollComponent>()) {
        out << YAML::Key << "RagdollComponent";
        out << YAML::BeginMap;
        const auto& ragdoll = entity.GetComponent<RagdollComponent>();
        out << YAML::Key << "SkeletonEntity" << YAML::Value << ragdoll.SkeletonEntity;
        out << YAML::Key << "BlendDuration" << YAML::Value << ragdoll.BlendDuration;
        out << YAML::Key << "StartInRagdoll" << YAML::Value << ragdoll.StartInRagdoll;
        out << YAML::Key << "JointRadiusScale" << YAML::Value << ragdoll.JointRadiusScale;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<SocketComponent>()) {
        out << YAML::Key << "SocketComponent";
        out << YAML::BeginMap;
        const auto& socket = entity.GetComponent<SocketComponent>();
        out << YAML::Key << "SkeletonEntity" << YAML::Value << socket.SkeletonEntity;
        out << YAML::Key << "JointName" << YAML::Value << socket.JointName;
        out << YAML::Key << "LocalTranslation" << YAML::Value << socket.LocalTranslation;
        out << YAML::Key << "LocalRotation" << YAML::Value << socket.LocalRotation;
        out << YAML::Key << "LocalScale" << YAML::Value << socket.LocalScale;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<AIBlackboardComponent>()) {
        out << YAML::Key << "AIBlackboardComponent";
        out << YAML::BeginMap;
        const auto& blackboard = entity.GetComponent<AIBlackboardComponent>();
        out << YAML::Key << "Values" << YAML::Value << YAML::BeginSeq;
        for (const NamedBlackboardValue& entry : blackboard.AuthoredValues) {
            if (entry.Key.empty())
                continue;

            out << YAML::BeginMap;
            out << YAML::Key << "Key" << YAML::Value << entry.Key;
            out << YAML::Key << "Type" << YAML::Value << BlackboardTypeName(entry.Value);
            out << YAML::Key << "Value" << YAML::Value;
            SerializeBlackboardValue(out, entry.Value);
            out << YAML::EndMap;
        }
        out << YAML::EndSeq;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<AIStateMachineComponent>()) {
        out << YAML::Key << "AIStateMachineComponent";
        out << YAML::BeginMap;
        const auto& stateMachine = entity.GetComponent<AIStateMachineComponent>();
        out << YAML::Key << "TreeAsset" << YAML::Value
            << static_cast<std::uint64_t>(stateMachine.TreeAsset);
        out << YAML::Key << "TreeName" << YAML::Value << stateMachine.TreeName;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<AIPerceptionComponent>()) {
        out << YAML::Key << "AIPerceptionComponent";
        out << YAML::BeginMap;
        const auto& perception = entity.GetComponent<AIPerceptionComponent>();
        out << YAML::Key << "TargetKey" << YAML::Value << perception.TargetKey;
        out << YAML::Key << "SightRadius" << YAML::Value << perception.SightRadius;
        out << YAML::Key << "LoseRadius" << YAML::Value << perception.LoseRadius;
        out << YAML::Key << "FieldOfViewDegrees" << YAML::Value << perception.FieldOfViewDegrees;
        out << YAML::Key << "EyeHeight" << YAML::Value << perception.EyeHeight;
        out << YAML::Key << "RequireLineOfSight" << YAML::Value << perception.RequireLineOfSight;
        out << YAML::Key << "PerceptionInterval" << YAML::Value << perception.PerceptionInterval;
        out << YAML::Key << "FactionId" << YAML::Value << perception.FactionId;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<AIControllerComponent>()) {
        out << YAML::Key << "AIControllerComponent";
        out << YAML::BeginMap;
        out << YAML::Key << "Enabled" << YAML::Value
            << entity.GetComponent<AIControllerComponent>().Enabled;
        out << YAML::EndMap;
    }

    if (entity.HasComponent<AITargetableComponent>()) {
        out << YAML::Key << "AITargetableComponent";
        out << YAML::BeginMap;
        out << YAML::Key << "FactionId" << YAML::Value
            << entity.GetComponent<AITargetableComponent>().FactionId;
        out << YAML::EndMap;
    }

    out << YAML::EndMap;
}

void SceneSerializer::Serialize(const std::filesystem::path& filepath) const
{
    KBR_TRACY_FUNCTION();

    YAML::Emitter out;
    out << YAML::BeginMap;
    out << YAML::Key << "Scene" << YAML::Value << m_Scene->GetName();
    out << YAML::Key << "Entities" << YAML::Value << YAML::BeginSeq;
    for (const auto entityId : m_Scene->m_Registry.view<entt::entity>()) {
        const Entity entity{ entityId, m_Scene.get() };
        if (!entity)
            continue;

        SerializeEntity(out, entity);
    }
    out << YAML::EndSeq;
    out << YAML::EndMap;

    /// Check if there's a parent directory
    if (const std::filesystem::path parentDir = filepath.parent_path(); !parentDir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(parentDir, ec);
        if (ec) {
            Log::CoreError("Could not create directory {0}: {1}", parentDir.string(), ec.message());
        }
    }

    if (std::ofstream fileOut(filepath); fileOut) {
        fileOut << out.c_str();
        fileOut.close();
    }
    else {
        Log::CoreError("Could not open file {0} for writing!", filepath.string());
    }
}

void SceneSerializer::SerializeRuntime([[maybe_unused]] const std::filesystem::path& filepath)
{
    throw std::logic_error("Not implemented");
}

static void DeserializeScriptFieldInitializers(const YAML::Node& scriptFields, const Entity entity, const std::string& className)
{
    auto& scriptFieldInitializers = ScriptEngine::GetScriptFieldInitializerMap(entity, className);

    for (const auto& field : scriptFields) {
        const std::string name = field["Name"].as<std::string>();
        const ScriptFieldType type =
            ScriptUtils::StringToScriptFieldType(field["Type"].as<std::string>());
        ScriptFieldInitializer initializer;
        initializer.Field.Name = name;
        initializer.Field.Type = type;
        ScriptFieldSerializer::Deserialize(field, initializer);

        scriptFieldInitializers[name] = initializer;
    }

    /// Reconcile the serialized values with the current script class definition
    /// so fields removed from the script stop showing up (and get dropped on the
    /// next save) and fields added to the script get defaults immediately,
    /// before the inspector is ever drawn.
    if (ScriptEngine::ClassExists(className))
        ScriptEngine::CreateScriptFieldInitializers(entity, className);
}

Entity SceneSerializer::DeserializeEntity(const Ref<Scene>& scene, const YAML::Node& node)
{
    uint64_t uuid = node["Entity"].as<uint64_t>();
    std::string tag;
    if (node["TagComponent"])
        tag = node["TagComponent"]["Tag"].as<std::string>();

    /// Create the entity with the given tag and id
    Entity deserializedEntity = scene->CreateEntityWithUUID(tag, uuid);

    if (auto transformComponent = node["TransformComponent"]) {
        auto& transform = deserializedEntity.GetComponent<TransformComponent>();
        transform.Translation = transformComponent["Translation"].as<glm::vec3>();
        transform.Rotation = transformComponent["Rotation"].as<glm::vec3>();
        transform.Scale = transformComponent["Scale"].as<glm::vec3>();
    }

    if (auto cameraComponent = node["CameraComponent"]) {
        auto& comp = deserializedEntity.AddComponent<CameraComponent>();
        auto cameraData = cameraComponent["Camera"];

        comp.Camera.SetProjectionType(
            static_cast<SceneCamera::ProjectionType>(cameraData["ProjectionType"].as<int>()));

        comp.Camera.SetPerspectiveFov(cameraData["PerspectiveFOV"].as<float>());
        comp.Camera.SetPerspectiveNearClip(cameraData["PerspectiveNear"].as<float>());
        comp.Camera.SetPerspectiveFarClip(cameraData["PerspectiveFar"].as<float>());

        comp.Camera.SetOrthographicSize(cameraData["OrthographicSize"].as<float>());
        comp.Camera.SetOrthographicNearClip(cameraData["OrthographicNear"].as<float>());
        comp.Camera.SetOrthographicFarClip(cameraData["OrthographicFar"].as<float>());

        comp.IsPrimary = cameraComponent["IsPrimary"].as<bool>();
        comp.FixedAspectRatio = cameraComponent["FixedAspectRatio"].as<bool>();
    }

    if (auto spriteRendererComponent = node["SpriteRendererComponent"]) {
        auto& spriteRenderer = deserializedEntity.AddComponent<SpriteRendererComponent>();
        spriteRenderer.Color = spriteRendererComponent["Color"].as<glm::vec4>();
    }

    if (auto hierarchyComponent = node["HierarchyComponent"]) {
        /// The entity must have a HierarchyComponent already when created
        auto& hierarchy = deserializedEntity.GetComponent<HierarchyComponent>();
        const UUID parentId = static_cast<UUID>(hierarchyComponent["Parent"].as<uint64_t>());

        hierarchy.Parent = parentId;
        if (parentId.IsValid()) {
            /// If the entity has a parent, it should not be a root entity
            auto& rootEntities = scene->m_RootEntities;
            auto it = std::ranges::find(rootEntities, static_cast<entt::entity>(deserializedEntity));
            if (it != rootEntities.end())
                rootEntities.erase(it);
        }

        for (const auto& child : hierarchyComponent["Children"]) {
            const uint64_t childUUID = child.as<uint64_t>();
            hierarchy.Children.emplace_back(childUUID);
        }
    }

    if (auto scriptComponent = node["ScriptComponent"]) {
        auto& script = deserializedEntity.AddComponent<ScriptComponent>();

        if (auto scripts = scriptComponent["Scripts"]) {
            for (const auto& scriptNode : scripts) {
                const std::string className =
                    ScriptUtils::MigrateLegacyScriptClassName(scriptNode["ClassName"].as<std::string>());
                script.ClassNames.push_back(className);
                if (auto scriptFields = scriptNode["ScriptFields"]) {
                    DeserializeScriptFieldInitializers(scriptFields, deserializedEntity, className);
                }
            }
        }
        else if (auto className = scriptComponent["ClassName"]) {
            /// Legacy single-script format.
            const std::string legacyClassName =
                ScriptUtils::MigrateLegacyScriptClassName(className.as<std::string>());
            script.ClassNames.push_back(legacyClassName);
            if (auto scriptFields = scriptComponent["ScriptFields"]) {
                DeserializeScriptFieldInitializers(scriptFields, deserializedEntity, legacyClassName);
            }
        }
    }

    if (auto nativeScriptComponent = node["NativeScriptComponent"]) {
        // Handle NativeScriptComponent deserialization here
        // This is a placeholder as the actual implementation depends on the scripting system used
    }

    if (auto directionalLightComponent = node["DirectionalLightComponent"]) {
        auto& directionalLight = deserializedEntity.AddComponent<DirectionalLightComponent>();
        directionalLight.Light.Color = directionalLightComponent["Color"].as<glm::vec3>();
        directionalLight.Light.Direction = directionalLightComponent["Direction"].as<glm::vec3>();

        const float storedIntensity = directionalLightComponent["Intensity"].as<float>();
        // Older scenes stored directional intensity as a relative multiplier
        // where 1.0 was the default sun. Migrate that to lux on load.
        directionalLight.Light.Intensity = directionalLightComponent["IntensityUnit"].IsDefined()
            ? storedIntensity
            : storedIntensity * DefaultSunIntensityLux;
    }

    if (auto pointLightComponent = node["PointLightComponent"]) {
        auto& pointLight = deserializedEntity.AddComponent<PointLightComponent>();
        pointLight.Light.Color = pointLightComponent["Color"].as<glm::vec3>();
        pointLight.Light.Intensity = pointLightComponent["Intensity"].as<float>();
        pointLight.Light.Radius = pointLightComponent["Radius"].as<float>();
    }

    if (auto spotLightComponent = node["SpotLightComponent"]) {
        auto& spotLight = deserializedEntity.AddComponent<SpotLightComponent>();
        spotLight.Light.Color = spotLightComponent["Color"].as<glm::vec3>();
        spotLight.Light.Direction = spotLightComponent["Direction"].as<glm::vec3>();
        spotLight.Light.Intensity = spotLightComponent["Intensity"].as<float>();
        spotLight.Light.Radius = spotLightComponent["Radius"].as<float>();
        spotLight.Light.CutOffAngleRadians = spotLightComponent["CutOffAngleRadians"].as<float>();
        spotLight.Light.OuterCutOffAngleRadians = spotLightComponent["OuterCutOffAngleRadians"].as<float>();
    }

    if (auto rigidBodyComponent = node["RigidBody3DComponent"]) {
        auto& rigidBody = deserializedEntity.AddComponent<RigidBody3DComponent>();
        rigidBody.Mass = rigidBodyComponent["Mass"].as<float>();
        rigidBody.Type = static_cast<RigidBody3DComponent::BodyType>(rigidBodyComponent["Type"].as<int>());
        rigidBody.Velocity = rigidBodyComponent["Velocity"].as<glm::vec3>();
        rigidBody.AngularVelocity = rigidBodyComponent["AngularVelocity"].as<glm::vec3>();
        rigidBody.UseGravity = rigidBodyComponent["UseGravity"].as<bool>();
        rigidBody.Friction = rigidBodyComponent["Friction"].as<float>();
        rigidBody.Restitution = rigidBodyComponent["Restitution"].as<float>();
    }

    if (auto boxColliderComponent = node["BoxCollider3DComponent"]) {
        auto& boxCollider = deserializedEntity.AddComponent<BoxCollider3DComponent>();
        boxCollider.Size = boxColliderComponent["Size"].as<glm::vec3>();
        boxCollider.Offset = boxColliderComponent["Offset"].as<glm::vec3>();
        boxCollider.IsTrigger = boxColliderComponent["IsTrigger"].as<bool>(false);
        boxCollider.Enabled = boxColliderComponent["Enabled"].as<bool>(true);
    }

    if (auto sphereColliderComponent = node["SphereCollider3DComponent"]) {
        auto& sphereCollider = deserializedEntity.AddComponent<SphereCollider3DComponent>();
        sphereCollider.Radius = sphereColliderComponent["Radius"].as<float>();
        sphereCollider.Offset = sphereColliderComponent["Offset"].as<glm::vec3>();
        sphereCollider.IsTrigger = sphereColliderComponent["IsTrigger"].as<bool>(false);
        sphereCollider.Enabled = sphereColliderComponent["Enabled"].as<bool>(true);
    }

    if (auto capsuleColliderComponent = node["CapsuleCollider3DComponent"]) {
        auto& capsuleCollider = deserializedEntity.AddComponent<CapsuleCollider3DComponent>();
        capsuleCollider.Radius = capsuleColliderComponent["Radius"].as<float>();
        capsuleCollider.Height = capsuleColliderComponent["Height"].as<float>();
        capsuleCollider.Offset = capsuleColliderComponent["Offset"].as<glm::vec3>();
        capsuleCollider.IsTrigger = capsuleColliderComponent["IsTrigger"].as<bool>(false);
        capsuleCollider.Enabled = capsuleColliderComponent["Enabled"].as<bool>(true);
    }

    if (auto meshColliderComponent = node["MeshCollider3DComponent"]) {
        auto& meshCollider = deserializedEntity.AddComponent<MeshCollider3DComponent>();
        meshCollider.IsTrigger = meshColliderComponent["IsTrigger"].as<bool>(false);
        meshCollider.Enabled = meshColliderComponent["Enabled"].as<bool>(true);
        meshCollider.Offset = meshColliderComponent["Offset"].as<glm::vec3>(glm::vec3(0.0f));
        const AssetHandle meshHandle = AssetHandle(meshColliderComponent["Mesh"].as<uint64_t>());
        if (meshHandle.IsValid()) {
            meshCollider.Mesh = AssetManager::GetAsset<Mesh>(meshHandle);
        }
    }

    if (auto staticMeshComponent = node["StaticMeshComponent"]) {
        auto& staticMesh = deserializedEntity.AddComponent<StaticMeshComponent>();

        const AssetHandle materialHandle = AssetHandle(staticMeshComponent["Material"].as<uint64_t>());
        if (materialHandle.IsValid())
            staticMesh.MeshMaterial = AssetManager::GetAsset<Material>(materialHandle);

        const AssetHandle meshHandle = AssetHandle(staticMeshComponent["Mesh"].as<uint64_t>());
        if (meshHandle.IsValid()) {
            staticMesh.StaticMesh = AssetManager::GetAsset<Mesh>(meshHandle);
        }
        else {
            Log::CoreWarn("AssetHandle for mesh is invalid, using default cube mesh.");
            staticMesh.StaticMesh = AssetManager::GetDefaultCubeMesh();
        }

        staticMesh.Visible = staticMeshComponent["Visible"].as<bool>(true);
        staticMesh.CastShadows = staticMeshComponent["CastShadows"].as<bool>(true);
    }

    if (auto modelComponent = node["ModelComponent"]) {
        auto& model = deserializedEntity.AddComponent<ModelComponent>();
        model.ModelAsset = AssetHandle(modelComponent["ModelAsset"].as<uint64_t>());
        model.Visible = modelComponent["Visible"].as<bool>(true);
    }

    if (auto environmentComponent = node["EnvironmentComponent"]) {
        auto& environment = deserializedEntity.AddComponent<EnvironmentComponent>();
        environment.SkyboxTexture = AssetHandle(environmentComponent["SkyboxTexture"].as<uint64_t>());
        environment.IsSkyboxEnabled = environmentComponent["IsSkyboxEnabled"].as<bool>();
        environment.Intensity = environmentComponent["Intensity"].as<float>(DefaultEnvironmentIntensity);
    }

    if (auto canvasNode = node["UICanvasComponent"]) {
        auto& canvas = deserializedEntity.AddComponent<UICanvasComponent>();
        canvas.Visible = canvasNode["Visible"].as<bool>(true);
        canvas.SortOrder = canvasNode["SortOrder"].as<int>(0);
        canvas.InputEnabled = canvasNode["InputEnabled"].as<bool>(true);
        canvas.BlockSceneInput = canvasNode["BlockSceneInput"].as<bool>(false);
        canvas.ScaleMode = UIScaleModeFromString(canvasNode["ScaleMode"].as<std::string>("MatchHeight"));
        canvas.ReferenceHeight = canvasNode["ReferenceHeight"].as<float>(1080.0f);
        canvas.ReferenceWidth = canvasNode["ReferenceWidth"].as<float>(1920.0f);
    }

    if (auto elementNode = node["UIElementComponent"]) {
        auto& element = deserializedEntity.AddComponent<UIElementComponent>();

        element.Type = UIElementTypeFromString(elementNode["Type"].as<std::string>("Panel"));
        element.Space = UISpaceFromString(elementNode["Space"].as<std::string>("Canvas"));
        element.Anchor = UIAnchorFromString(elementNode["Anchor"].as<std::string>("TopLeft"));
        element.Pivot = elementNode["Pivot"].as<glm::vec2>(element.Pivot);
        element.Offset = elementNode["Offset"].as<glm::vec2>(element.Offset);
        element.Size = elementNode["Size"].as<glm::vec2>(element.Size);
        element.Margin = elementNode["Margin"].as<glm::vec4>(element.Margin);
        element.SortOrder = elementNode["SortOrder"].as<int>(0);
        element.Visible = elementNode["Visible"].as<bool>(true);
        element.Interactable = elementNode["Interactable"].as<bool>(true);
        element.ClipChildren = elementNode["ClipChildren"].as<bool>(false);
        element.Opacity = elementNode["Opacity"].as<float>(1.0f);

        element.Color = elementNode["Color"].as<glm::vec4>(element.Color);
        element.GradientColor = elementNode["GradientColor"].as<glm::vec4>(element.GradientColor);
        element.GradientDirection =
            UIGradientDirectionFromString(elementNode["GradientDirection"].as<std::string>("None"));
        element.BorderColor = elementNode["BorderColor"].as<glm::vec4>(element.BorderColor);
        element.BorderWidth = elementNode["BorderWidth"].as<float>(0.0f);
        element.CornerRadius = elementNode["CornerRadius"].as<float>(0.0f);
        element.Texture = AssetHandle(elementNode["Texture"].as<uint64_t>(0));

        element.Text = elementNode["Text"].as<std::string>("");
        element.FontPath = elementNode["FontPath"].as<std::string>(element.FontPath);
        element.FontSize = elementNode["FontSize"].as<float>(20.0f);
        element.TextAlign = UITextAlignFromString(elementNode["TextAlign"].as<std::string>("Left"));
        element.WrapWidth = elementNode["WrapWidth"].as<float>(0.0f);
        element.TextColor = elementNode["TextColor"].as<glm::vec4>(element.TextColor);
        element.ShadowColor = elementNode["ShadowColor"].as<glm::vec4>(element.ShadowColor);
        element.ShadowOffset = elementNode["ShadowOffset"].as<glm::vec2>(element.ShadowOffset);

        element.HoverColor = elementNode["HoverColor"].as<glm::vec4>(element.HoverColor);
        element.PressColor = elementNode["PressColor"].as<glm::vec4>(element.PressColor);
        element.DisabledColor = elementNode["DisabledColor"].as<glm::vec4>(element.DisabledColor);

        element.Value = elementNode["Value"].as<float>(1.0f);
        element.FillColor = elementNode["FillColor"].as<glm::vec4>(element.FillColor);
        element.BackgroundColor = elementNode["BackgroundColor"].as<glm::vec4>(element.BackgroundColor);
        element.FillDirection =
            UIFillDirectionFromString(elementNode["FillDirection"].as<std::string>("LeftToRight"));

        element.IsOn = elementNode["IsOn"].as<bool>(false);
        element.Placeholder = elementNode["Placeholder"].as<std::string>("");
        element.MaxLength = elementNode["MaxLength"].as<uint32_t>(64);
    }

    if (auto textComponent = node["TextComponent"]) {
        auto& text = deserializedEntity.AddComponent<TextComponent>();
        text.Text = textComponent["Text"].as<std::string>();
        text.Color = textComponent["Color"].as<glm::vec4>();
        text.FontSize = textComponent["FontSize"].as<float>();
    }

    if (auto audioSource3DComponent = node["AudioSource3DComponent"]) {
        auto& audioSource3D = deserializedEntity.AddComponent<AudioSource3DComponent>();
        if (const YAML::Node assetNode = audioSource3DComponent["SoundAsset"]) {
            const uint64_t handle = assetNode.as<uint64_t>();
            if (handle != 0)
                audioSource3D.SoundAsset = AssetManager::GetAsset<Sound>(AssetHandle(handle));
        }
        audioSource3D.Loop = ReadOptional<bool>(audioSource3DComponent, "Loop", audioSource3D.Loop);
        audioSource3D.PlayOnStart = ReadOptional<bool>(audioSource3DComponent, "PlayOnStart", audioSource3D.PlayOnStart);
        audioSource3D.Volume = ReadOptional<float>(audioSource3DComponent, "Volume", audioSource3D.Volume);
        audioSource3D.Pitch = ReadOptional<float>(audioSource3DComponent, "Pitch", audioSource3D.Pitch);
        audioSource3D.Bus = AudioBusFromString(
            ReadOptional<std::string>(audioSource3DComponent, "Bus", AudioBusToString(audioSource3D.Bus)), audioSource3D.Bus);
        audioSource3D.MinDistance = ReadOptional<float>(audioSource3DComponent, "MinDistance", audioSource3D.MinDistance);
        audioSource3D.MaxDistance = ReadOptional<float>(audioSource3DComponent, "MaxDistance", audioSource3D.MaxDistance);
        audioSource3D.Rolloff = ReadOptional<float>(audioSource3DComponent, "Rolloff", audioSource3D.Rolloff);
        audioSource3D.DopplerFactor = ReadOptional<float>(audioSource3DComponent, "DopplerFactor", audioSource3D.DopplerFactor);
        audioSource3D.AttenuationModel = AudioAttenuationFromString(
            ReadOptional<std::string>(audioSource3DComponent, "AttenuationModel", AudioAttenuationToString(audioSource3D.AttenuationModel)),
            audioSource3D.AttenuationModel);
        audioSource3D.InnerConeAngle = ReadOptional<float>(audioSource3DComponent, "InnerConeAngle", audioSource3D.InnerConeAngle);
        audioSource3D.OuterConeAngle = ReadOptional<float>(audioSource3DComponent, "OuterConeAngle", audioSource3D.OuterConeAngle);
        audioSource3D.OuterConeGain = ReadOptional<float>(audioSource3DComponent, "OuterConeGain", audioSource3D.OuterConeGain);
    }

    if (auto audioSource2DComponent = node["AudioSource2DComponent"]) {
        auto& audioSource2D = deserializedEntity.AddComponent<AudioSource2DComponent>();
        if (const YAML::Node assetNode = audioSource2DComponent["SoundAsset"]) {
            const uint64_t handle = assetNode.as<uint64_t>();
            if (handle != 0)
                audioSource2D.SoundAsset = AssetManager::GetAsset<Sound>(AssetHandle(handle));
        }
        audioSource2D.Loop = ReadOptional<bool>(audioSource2DComponent, "Loop", audioSource2D.Loop);
        audioSource2D.PlayOnStart = ReadOptional<bool>(audioSource2DComponent, "PlayOnStart", audioSource2D.PlayOnStart);
        audioSource2D.Volume = ReadOptional<float>(audioSource2DComponent, "Volume", audioSource2D.Volume);
        audioSource2D.Pitch = ReadOptional<float>(audioSource2DComponent, "Pitch", audioSource2D.Pitch);
        audioSource2D.Bus = AudioBusFromString(
            ReadOptional<std::string>(audioSource2DComponent, "Bus", AudioBusToString(audioSource2D.Bus)), audioSource2D.Bus);
    }

    if (auto audioListenerComponent = node["AudioListenerComponent"]) {
        auto& audioListener = deserializedEntity.AddComponent<AudioListenerComponent>();
        audioListener.Volume = ReadOptional<float>(audioListenerComponent, "Volume", audioListener.Volume);
    }

    if (auto particleEmitterComponent = node["ParticleEmitterComponent"]) {
        auto& particleEmitter = deserializedEntity.AddComponent<ParticleEmitterComponent>();
        particleEmitter.IsActive = particleEmitterComponent["IsActive"].as<bool>();
        particleEmitter.SpawnRate = particleEmitterComponent["SpawnRate"].as<float>();
        particleEmitter.MinLifetime = particleEmitterComponent["MinLifetime"].as<float>();
        particleEmitter.MaxLifetime = particleEmitterComponent["MaxLifetime"].as<float>();
        particleEmitter.MinVelocity = particleEmitterComponent["MinVelocity"].as<glm::vec3>();
        particleEmitter.MaxVelocity = particleEmitterComponent["MaxVelocity"].as<glm::vec3>();
        particleEmitter.MinAcceleration = particleEmitterComponent["MinAcceleration"].as<glm::vec3>();
        particleEmitter.MaxAcceleration = particleEmitterComponent["MaxAcceleration"].as<glm::vec3>();
        particleEmitter.StartColor = particleEmitterComponent["StartColor"].as<glm::vec4>();
        particleEmitter.EndColor = particleEmitterComponent["EndColor"].as<glm::vec4>();
        particleEmitter.EmissiveIntensity = particleEmitterComponent["EmissiveIntensity"].as<float>(1.0f);
        particleEmitter.StartSize = particleEmitterComponent["StartSize"].as<float>();
        particleEmitter.EndSize = particleEmitterComponent["EndSize"].as<float>();
        particleEmitter.SubUVGrid = particleEmitterComponent["SubUVGrid"].as<glm::vec2>();
        particleEmitter.ParticleTexture =
            AssetHandle(particleEmitterComponent["ParticleTexture"].as<uint64_t>());
    }

    if (auto grassFieldComponent = node["GrassFieldComponent"]) {
        auto& field = deserializedEntity.AddComponent<GrassFieldComponent>();

        field.Size = grassFieldComponent["Size"].as<glm::vec2>(field.Size);
        field.Density = grassFieldComponent["Density"].as<float>(field.Density);
        field.BladeHeight = grassFieldComponent["BladeHeight"].as<float>(field.BladeHeight);
        field.BladeWidth = grassFieldComponent["BladeWidth"].as<float>(field.BladeWidth);
        field.BladeCurvature = grassFieldComponent["BladeCurvature"].as<float>(field.BladeCurvature);
        field.BladeSegments = grassFieldComponent["BladeSegments"].as<uint32_t>(field.BladeSegments);
        field.BaseColor = grassFieldComponent["BaseColor"].as<glm::vec4>(field.BaseColor);
        field.TipColor = grassFieldComponent["TipColor"].as<glm::vec4>(field.TipColor);
        field.ColorVariation = grassFieldComponent["ColorVariation"].as<float>(field.ColorVariation);
        field.WindStrength = grassFieldComponent["WindStrength"].as<float>(field.WindStrength);
        field.WindSpeed = grassFieldComponent["WindSpeed"].as<float>(field.WindSpeed);
        field.GustStrength = grassFieldComponent["GustStrength"].as<float>(field.GustStrength);
        field.FlutterStrength = grassFieldComponent["FlutterStrength"].as<float>(field.FlutterStrength);
        field.InteractionRadius =
            grassFieldComponent["InteractionRadius"].as<float>(field.InteractionRadius);
        field.InteractionStrength =
            grassFieldComponent["InteractionStrength"].as<float>(field.InteractionStrength);
        field.RecoveryRate = grassFieldComponent["RecoveryRate"].as<float>(field.RecoveryRate);
        field.LOD0Distance = grassFieldComponent["LOD0Distance"].as<float>(field.LOD0Distance);
        field.LOD1Distance = grassFieldComponent["LOD1Distance"].as<float>(field.LOD1Distance);
        field.CullDistance = grassFieldComponent["CullDistance"].as<float>(field.CullDistance);
        field.GroundSource = static_cast<GrassGroundSource>(
            grassFieldComponent["GroundSource"].as<int>(static_cast<int>(field.GroundSource)));
        field.PlaneUseEntityHeight =
            grassFieldComponent["PlaneUseEntityHeight"].as<bool>(field.PlaneUseEntityHeight);
        field.PlaneY = grassFieldComponent["PlaneY"].as<float>(field.PlaneY);
        field.Heightmap = AssetHandle(grassFieldComponent["Heightmap"].as<uint64_t>(0));
        field.HeightmapWorldSize =
            grassFieldComponent["HeightmapWorldSize"].as<glm::vec2>(field.HeightmapWorldSize);
        field.HeightScale = grassFieldComponent["HeightScale"].as<float>(field.HeightScale);
        field.HeightOffset = grassFieldComponent["HeightOffset"].as<float>(field.HeightOffset);
        field.HeightmapFlipY = grassFieldComponent["HeightmapFlipY"].as<bool>(field.HeightmapFlipY);
        field.HeightmapClampToEdge =
            grassFieldComponent["HeightmapClampToEdge"].as<bool>(field.HeightmapClampToEdge);
        field.GroundMesh = AssetHandle(grassFieldComponent["GroundMesh"].as<uint64_t>(0));
        field.DensityMask = AssetHandle(grassFieldComponent["DensityMask"].as<uint64_t>(0));
        field.BakeResolution =
            grassFieldComponent["BakeResolution"].as<uint32_t>(field.BakeResolution);
        field.Seed = grassFieldComponent["Seed"].as<uint32_t>(field.Seed);
        field.Enabled = grassFieldComponent["Enabled"].as<bool>(field.Enabled);
    }

    if (auto grassInteractorComponent = node["GrassInteractorComponent"]) {
        auto& interactor = deserializedEntity.AddComponent<GrassInteractorComponent>();
        interactor.Radius = grassInteractorComponent["Radius"].as<float>(interactor.Radius);
        interactor.Height = grassInteractorComponent["Height"].as<float>(interactor.Height);
        interactor.Strength = grassInteractorComponent["Strength"].as<float>(interactor.Strength);
        interactor.AffectWhenStill =
            grassInteractorComponent["AffectWhenStill"].as<bool>(interactor.AffectWhenStill);
        interactor.Enabled = grassInteractorComponent["Enabled"].as<bool>(interactor.Enabled);

        if (const auto velocity = grassInteractorComponent["Velocity"])
            interactor.Velocity = velocity.as<glm::vec3>(interactor.Velocity);
        interactor.AutoCalculateVelocity =
            grassInteractorComponent["AutoCalculateVelocity"].as<bool>(interactor.AutoCalculateVelocity);
        interactor.UseRigidbodyForVelocityCalculation =
            grassInteractorComponent["UseRigidbodyForVelocityCalculation"]
                .as<bool>(interactor.UseRigidbodyForVelocityCalculation);
        interactor.RigidbodyEntity =
            UUID(grassInteractorComponent["RigidbodyEntity"].as<uint64_t>(0));
    }

    if (auto prefabInstanceComponent = node["PrefabInstanceComponent"]) {
        auto& prefabInstance = deserializedEntity.AddComponent<PrefabInstanceComponent>();
        prefabInstance.PrefabAsset = AssetHandle(prefabInstanceComponent["PrefabAsset"].as<uint64_t>());
        prefabInstance.IsExpandedInHierarchy =
            prefabInstanceComponent["IsExpandedInHierarchy"].as<bool>(true);
    }

    if (auto skinnedMeshComponent = node["SkinnedMeshComponent"]) {
        auto& skinnedMesh = deserializedEntity.AddComponent<SkinnedMeshComponent>();
        skinnedMesh.MeshAsset = AssetHandle(skinnedMeshComponent["MeshAsset"].as<uint64_t>());
        skinnedMesh.SkeletonAsset = AssetHandle(skinnedMeshComponent["SkeletonAsset"].as<uint64_t>());
        skinnedMesh.MaterialAsset = AssetHandle(skinnedMeshComponent["MaterialAsset"].as<uint64_t>());
        skinnedMesh.SkeletonEntity = UUID(skinnedMeshComponent["SkeletonEntity"].as<uint64_t>(0));
        skinnedMesh.Visible = skinnedMeshComponent["Visible"].as<bool>(true);
        skinnedMesh.CastShadows = skinnedMeshComponent["CastShadows"].as<bool>(true);
        skinnedMesh.Mesh = AssetManager::AsAsset<SkeletalMesh>(skinnedMesh.MeshAsset);
        skinnedMesh.Material = AssetManager::AsAsset<Material>(skinnedMesh.MaterialAsset);
    }

    if (auto jointComponent = node["JointComponent"]) {
        auto& joint = deserializedEntity.AddComponent<JointComponent>();
        joint.JointIndex = jointComponent["JointIndex"].as<uint32_t>(0);
    }

    if (auto skinComponent = node["SkeletonComponent"]) {
        auto& skin = deserializedEntity.AddComponent<SkeletonComponent>();
        skin.SkeletonAsset = AssetHandle(skinComponent["SkeletonAsset"].as<uint64_t>());
        if (auto jointEntities = skinComponent["JointEntities"]) {
            for (const auto& jointEntity : jointEntities) {
                skin.JointEntities.emplace_back(jointEntity.as<uint64_t>());
            }
        }
        skin.Skeleton = AssetManager::AsAsset<Skeleton>(skin.SkeletonAsset);
    }

    if (auto animationComponent = node["AnimatorComponent"]) {
        auto& animation = deserializedEntity.AddComponent<AnimatorComponent>();
        animation.SkeletonEntity = UUID(animationComponent["SkeletonEntity"].as<uint64_t>(0));
        const YAML::Node clipsNode = animationComponent["AnimationClips"].IsDefined()
            ? animationComponent["AnimationClips"] : animationComponent["Clips"];
        if (clipsNode) {
            for (const auto& clip : clipsNode) {
                animation.AnimationClips.emplace_back(AssetHandle(clip.as<uint64_t>()));
            }
        }
        animation.ActiveClip = animationComponent["ActiveClip"].as<int32_t>(-1);
        animation.PlaybackSpeed = animationComponent["PlaybackSpeed"].as<float>(1.0f);
        animation.IsPlaying = animationComponent["IsPlaying"].as<bool>(false);
        animation.IsLooping = animationComponent["IsLooping"].as<bool>(true);
        animation.PlayOnStart = animationComponent["PlayOnStart"].as<bool>(false);
    }
    else if (auto legacyAnimationComponent = node["AnimationComponent"]) {
        auto& animation = deserializedEntity.AddComponent<AnimatorComponent>();
        const AssetHandle clip = AssetHandle(legacyAnimationComponent["AnimationAsset"].as<uint64_t>(0));
        if (clip.IsValid())
            animation.AnimationClips.push_back(clip);
        animation.ActiveClip = animation.AnimationClips.empty() ? -1 : 0;
        animation.PlaybackSpeed = legacyAnimationComponent["PlaybackSpeed"].as<float>(1.0f);
        animation.IsPlaying = legacyAnimationComponent["IsPlaying"].as<bool>(false);
        animation.IsLooping = legacyAnimationComponent["IsLooping"].as<bool>(true);
        animation.PlayOnStart = legacyAnimationComponent["PlayOnStart"].as<bool>(false);
    }

    if (auto ragdollComponent = node["RagdollComponent"]) {
        auto& ragdoll = deserializedEntity.AddComponent<RagdollComponent>();
        ragdoll.SkeletonEntity = UUID(ragdollComponent["SkeletonEntity"].as<uint64_t>(0));
        ragdoll.BlendDuration = std::max(0.0f, ragdollComponent["BlendDuration"].as<float>(0.25f));
        ragdoll.StartInRagdoll = ragdollComponent["StartInRagdoll"].as<bool>(false);
        ragdoll.JointRadiusScale = std::max(0.01f, ragdollComponent["JointRadiusScale"].as<float>(1.0f));
    }

    if (auto socketComponent = node["SocketComponent"]) {
        auto& socket = deserializedEntity.AddComponent<SocketComponent>();
        socket.SkeletonEntity = UUID(socketComponent["SkeletonEntity"].as<uint64_t>(0));
        socket.JointName = socketComponent["JointName"].as<std::string>("");
        socket.LocalTranslation = socketComponent["LocalTranslation"].as<glm::vec3>(glm::vec3(0.0f));
        socket.LocalRotation = socketComponent["LocalRotation"].as<glm::vec3>(glm::vec3(0.0f));
        socket.LocalScale = socketComponent["LocalScale"].as<glm::vec3>(glm::vec3(1.0f));
    }

    if (auto aiBlackboard = node["AIBlackboardComponent"]) {
        auto& blackboard = deserializedEntity.AddComponent<AIBlackboardComponent>();
        const YAML::Node values = aiBlackboard["Values"];
        if (values && values.IsSequence()) {
            for (const auto& valueNode : values) {
                NamedBlackboardValue entry;
                entry.Key = valueNode["Key"].as<std::string>("");
                if (entry.Key.empty()) {
                    Log::CoreWarn("Skipping AI blackboard entry with an empty key.");
                    continue;
                }

                if (!DeserializeBlackboardValue(valueNode, entry.Value)) {
                    Log::CoreWarn("Skipping AI blackboard entry '{}' with an unknown value type.", entry.Key);
                    continue;
                }

                blackboard.AuthoredValues.push_back(std::move(entry));
            }
        }
    }

    if (auto aiStateMachine = node["AIStateMachineComponent"]) {
        auto& stateMachine = deserializedEntity.AddComponent<AIStateMachineComponent>();
        stateMachine.TreeAsset = AssetHandle(aiStateMachine["TreeAsset"].as<std::uint64_t>(0));
        stateMachine.TreeName = aiStateMachine["TreeName"].as<std::string>("");
        stateMachine.Tree = nullptr;
        stateMachine.ResolutionFailed = false;
        stateMachine.IsInitialized = false;
        stateMachine.CurrentState = AI::InvalidState;
        stateMachine.PreviousState = AI::InvalidState;
        stateMachine.PendingState = AI::InvalidState;
        stateMachine.TimeInState = 0.0f;
        stateMachine.TaskInstances.clear();
    }

    if (auto aiPerception = node["AIPerceptionComponent"]) {
        auto& perception = deserializedEntity.AddComponent<AIPerceptionComponent>();
        perception.TargetKey = aiPerception["TargetKey"].as<std::uint64_t>(AI::TargetEntity);
        perception.SightRadius = std::max(0.0f, aiPerception["SightRadius"].as<float>(15.0f));
        perception.LoseRadius = std::max(perception.SightRadius,
            aiPerception["LoseRadius"].as<float>(std::max(20.0f, perception.SightRadius)));
        perception.FieldOfViewDegrees = std::clamp(
            aiPerception["FieldOfViewDegrees"].as<float>(120.0f), 0.0f, 360.0f);
        perception.EyeHeight = std::max(0.0f, aiPerception["EyeHeight"].as<float>(1.5f));
        perception.RequireLineOfSight = aiPerception["RequireLineOfSight"].as<bool>(true);
        perception.PerceptionInterval = std::max(0.0f, aiPerception["PerceptionInterval"].as<float>(0.2f));
        perception.TimeSincePerception = 0.0f;
        perception.FactionId = aiPerception["FactionId"].as<std::uint32_t>(0);
    }

    if (auto aiController = node["AIControllerComponent"]) {
        auto& controller = deserializedEntity.AddComponent<AIControllerComponent>();
        controller.Enabled = aiController["Enabled"].as<bool>(true);
        controller.DesiredVelocity = glm::vec3(0.0f);
        controller.LookAtTarget = glm::vec3(0.0f);
        controller.HasLookAt = false;
        controller.WantsToAttack = false;
        controller.WarnedDynamicBody = false;
    }

    if (auto aiTargetable = node["AITargetableComponent"]) {
        auto& targetable = deserializedEntity.AddComponent<AITargetableComponent>();
        targetable.FactionId = aiTargetable["FactionId"].as<std::uint32_t>(1);
    }

    return deserializedEntity;
}

bool SceneSerializer::Deserialize(const std::filesystem::path& filepath) const
{
    KBR_TRACY_FUNCTION();

    const std::ifstream inFile(filepath);
    std::stringstream stream;
    stream << inFile.rdbuf();

    YAML::Node data = YAML::Load(stream.str());
    if (!data["Scene"]) {
        Log::CoreError("Invalid Scene file {0}", filepath.string());
        return false;
    }

    const std::string sceneName = data["Scene"].as<std::string>();
    m_Scene->SetName(sceneName);
    m_Scene->GetAnimationRuntime().Reset();

    if (auto entities = data["Entities"]) {
        for (const auto& entity : entities) {
            DeserializeEntity(m_Scene, entity);
        }
    }

    m_Scene->MarkAllTransformsDirty();

    return true;
}

bool SceneSerializer::DeserializeRuntime([[maybe_unused]] const std::filesystem::path& filepath) const
{
    throw std::logic_error("Not implemented");
}

static void SerializeEntitySubtreeRecursive(YAML::Emitter& out, const Ref<Scene>& scene, const Entity& entity)
{
    SerializeEntity(out, entity);

    if (!entity.HasComponent<HierarchyComponent>())
        return;

    for (const UUID& childID : entity.GetComponent<HierarchyComponent>().Children) {
        if (const Entity child = scene->TryGetEntityByUUID(childID))
            SerializeEntitySubtreeRecursive(out, scene, child);
    }
}

std::string SceneSerializer::SerializeEntitySubtree(const Ref<Scene>& scene, const Entity& entity)
{
    if (!scene || !entity)
        return {};

    YAML::Emitter out;
    out << YAML::BeginMap;
    out << YAML::Key << "Root" << YAML::Value << entity.GetUUID();
    out << YAML::Key << "Entities" << YAML::Value << YAML::BeginSeq;
    SerializeEntitySubtreeRecursive(out, scene, entity);
    out << YAML::EndSeq;
    out << YAML::EndMap;

    return out.c_str();
}

Entity SceneSerializer::DeserializeEntitySubtree(const Ref<Scene>& scene, const std::string& data)
{
    if (!scene || data.empty())
        return {};

    const YAML::Node root = YAML::Load(data);
    if (const auto entities = root["Entities"]) {
        for (const auto& entity : entities) {
            DeserializeEntity(scene, entity);
        }
    }

    if (const auto rootID = root["Root"]) {
        return scene->TryGetEntityByUUID(UUID(rootID.as<uint64_t>()));
    }

    return {};
}

}