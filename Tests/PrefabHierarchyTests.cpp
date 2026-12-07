#include "Assets/Importers/PrefabPipelineImporter.hpp"
#include "Assets/Pipeline/AssetBuildCoordinator.hpp"
#include "Assets/Pipeline/AssetMetaService.hpp"
#include "Assets/Prefab.hpp"
#include "Assets/Runtime/RuntimeAssetLoader.hpp"
#include "Scene/Components.hpp"
#include "Scene/Components/TerrainComponents.hpp"
#include "Scene/Entity.hpp"
#include "Scene/Scene.hpp"
#include "Serialization/PrefabSerializer.hpp"

#include <gtest/gtest.h>
#include <yaml-cpp/yaml.h>

#include <filesystem>
#include <string>
#include <vector>

import Kerberos;

namespace
{
	Kerberos::Ref<Kerberos::Prefab> MakeCharacterPrefab()
	{
		Kerberos::Ref<Kerberos::Prefab> prefab = Kerberos::CreateRef<Kerberos::Prefab>();
		prefab->Name = "Character";
		prefab->RequiresInstanceRoot = true;

		Kerberos::PrefabEntityData body;
		body.LocalIndex = 0;
		body.Name = "Body";
		prefab->Entities.push_back(body);

		Kerberos::PrefabEntityData hips;
		hips.LocalIndex = 1;
		hips.Name = "Hips";
		hips.ParentLocalIndex = 0;
		prefab->Entities.push_back(hips);

		Kerberos::PrefabEntityData spine;
		spine.LocalIndex = 2;
		spine.Name = "Spine";
		spine.ParentLocalIndex = 1;
		prefab->Entities.push_back(spine);

		return prefab;
	}
}

TEST(PrefabHierarchyTest, SyntheticInstanceRootGroupsPrefabNodes)
{
	const Kerberos::Ref<Kerberos::Scene> scene = Kerberos::CreateRef<Kerberos::Scene>();
	const Kerberos::Ref<Kerberos::Prefab> prefab = MakeCharacterPrefab();
	const Kerberos::UUID prefabHandle(0xC0FFEE);
	prefab->GetHandle() = prefabHandle;

	const Kerberos::Entity instanceRoot = scene->InstantiatePrefab(prefab, "SpawnedCharacter");
	ASSERT_TRUE(instanceRoot);
	EXPECT_EQ(instanceRoot.GetName(), "SpawnedCharacter");
	ASSERT_TRUE(instanceRoot.HasComponent<Kerberos::PrefabInstanceComponent>());
	EXPECT_EQ(instanceRoot.GetComponent<Kerberos::PrefabInstanceComponent>().PrefabAsset, prefabHandle);

	const std::vector<Kerberos::Entity> topLevel = scene->GetChildren(instanceRoot);
	ASSERT_EQ(topLevel.size(), 1u);
	EXPECT_EQ(topLevel[0].GetName(), "Body");
	EXPECT_EQ(scene->GetParent(topLevel[0]).GetUUID(), instanceRoot.GetUUID());

	const std::vector<Kerberos::Entity> bodyChildren = scene->GetChildren(topLevel[0]);
	ASSERT_EQ(bodyChildren.size(), 1u);
	EXPECT_EQ(bodyChildren[0].GetName(), "Hips");
	EXPECT_EQ(scene->GetParent(bodyChildren[0]).GetUUID(), topLevel[0].GetUUID());

	const std::vector<Kerberos::Entity> hipsChildren = scene->GetChildren(bodyChildren[0]);
	ASSERT_EQ(hipsChildren.size(), 1u);
	EXPECT_EQ(hipsChildren[0].GetName(), "Spine");
	EXPECT_EQ(scene->GetParent(hipsChildren[0]).GetUUID(), bodyChildren[0].GetUUID());
}

TEST(PrefabHierarchyTest, RootIsReturnedWhenInstanceRootIsNotRequired)
{
	const Kerberos::Ref<Kerberos::Scene> scene = Kerberos::CreateRef<Kerberos::Scene>();
	const Kerberos::Ref<Kerberos::Prefab> prefab = MakeCharacterPrefab();
	prefab->RequiresInstanceRoot = false;
	prefab->RootLocalIndex = 0;
	const Kerberos::UUID prefabHandle(0x1234);
	prefab->GetHandle() = prefabHandle;

	const Kerberos::Entity root = scene->InstantiatePrefab(prefab, "RenamedRoot");
	ASSERT_TRUE(root);
	EXPECT_EQ(root.GetName(), "RenamedRoot");
	ASSERT_TRUE(root.HasComponent<Kerberos::PrefabInstanceComponent>());
	EXPECT_EQ(root.GetComponent<Kerberos::PrefabInstanceComponent>().PrefabAsset, prefabHandle);

	const std::vector<Kerberos::Entity> children = scene->GetChildren(root);
	ASSERT_EQ(children.size(), 1u);
	EXPECT_EQ(children[0].GetName(), "Hips");
	EXPECT_EQ(scene->GetParent(children[0]).GetUUID(), root.GetUUID());
}

TEST(PrefabHierarchyTest, NullPrefabReturnsInvalidEntity)
{
	const Kerberos::Ref<Kerberos::Scene> scene = Kerberos::CreateRef<Kerberos::Scene>();
	const Kerberos::Entity entity = scene->InstantiatePrefab(Kerberos::Ref<Kerberos::Prefab>{}, "Missing");
	EXPECT_FALSE(entity);
}

TEST(AuthoredPrefabTest, RoundTripPreservesHierarchyScaleAndInternalReferences)
{
	const std::filesystem::path prefabPath =
		std::filesystem::temp_directory_path() / "kerberos_authored_prefab_test.kbrprefab";

	std::error_code ec;
	std::filesystem::remove(prefabPath, ec);

	const Kerberos::Ref<Kerberos::Scene> sourceScene = Kerberos::CreateRef<Kerberos::Scene>();
	Kerberos::Entity root = sourceScene->CreateEntity("AuthoredRoot");
	root.GetComponent<Kerberos::TransformComponent>().Scale = glm::vec3(2.0f);

	const Kerberos::Entity target = sourceScene->CreateEntity("Target");
	sourceScene->SetParent(target, root, false);

	const Kerberos::Entity child = sourceScene->CreateEntity("Child");
	child.GetComponent<Kerberos::TransformComponent>().Translation = glm::vec3(1.0f, 2.0f, 3.0f);
	sourceScene->SetParent(child, root, false);

	auto& interactor = root.AddComponent<Kerberos::GrassInteractorComponent>();
	interactor.Radius = 1.5f;
	interactor.RigidbodyEntity = target.GetUUID();

	ASSERT_TRUE(Kerberos::PrefabSerializer::SerializePrefabFromEntity(
		sourceScene, root, prefabPath, "AuthoredRoot"));

	std::string validationError;
	EXPECT_TRUE(Kerberos::PrefabSerializer::ValidatePrefab(prefabPath, &validationError))
		<< validationError;

	const YAML::Node document = YAML::LoadFile(prefabPath.string());
	ASSERT_TRUE(document["Prefab"]);
	EXPECT_EQ(document["Prefab"]["Version"].as<uint32_t>(), 2u);

	const Kerberos::Ref<Kerberos::Prefab> prefab =
		Kerberos::PrefabSerializer::DeserializePrefab(prefabPath);
	ASSERT_NE(prefab, nullptr);
	EXPECT_EQ(prefab->Format, Kerberos::PrefabFormat::Authored);
	EXPECT_FALSE(prefab->AuthoredYaml.empty());
	EXPECT_EQ(prefab->GetName(), "AuthoredRoot");

	const Kerberos::Ref<Kerberos::Scene> firstScene = Kerberos::CreateRef<Kerberos::Scene>();
	const Kerberos::Entity firstRoot = firstScene->InstantiatePrefab(prefab, "FirstInstance");
	ASSERT_TRUE(firstRoot);
	EXPECT_EQ(firstRoot.GetName(), "FirstInstance");
	ASSERT_TRUE(firstRoot.HasComponent<Kerberos::PrefabInstanceComponent>());
	EXPECT_EQ(firstRoot.GetComponent<Kerberos::PrefabInstanceComponent>().PrefabAsset,
		prefab->GetHandle());
	EXPECT_DOUBLE_EQ(firstRoot.GetComponent<Kerberos::TransformComponent>().Scale.x, 2.0);

	const std::vector<Kerberos::Entity> firstChildren = firstScene->GetChildren(firstRoot);
	ASSERT_EQ(firstChildren.size(), 2u);

	Kerberos::Entity firstTarget;
	Kerberos::Entity firstChild;
	for (const Kerberos::Entity entity : firstChildren)
	{
		if (entity.GetName() == "Target")
			firstTarget = entity;
		else if (entity.GetName() == "Child")
			firstChild = entity;
	}

	ASSERT_TRUE(firstTarget);
	ASSERT_TRUE(firstChild);
	EXPECT_DOUBLE_EQ(firstChild.GetComponent<Kerberos::TransformComponent>().Translation.y, 2.0);
	EXPECT_EQ(firstRoot.GetComponent<Kerberos::GrassInteractorComponent>().RigidbodyEntity,
		firstTarget.GetUUID());
	EXPECT_NE(firstTarget.GetUUID(), target.GetUUID());

	const Kerberos::Ref<Kerberos::Scene> secondScene = Kerberos::CreateRef<Kerberos::Scene>();
	const Kerberos::Entity secondRoot = secondScene->InstantiatePrefab(prefab, "SecondInstance");
	ASSERT_TRUE(secondRoot);
	EXPECT_NE(secondRoot.GetUUID(), firstRoot.GetUUID());

	const std::vector<Kerberos::Entity> secondChildren = secondScene->GetChildren(secondRoot);
	ASSERT_EQ(secondChildren.size(), 2u);

	Kerberos::Entity secondTarget;
	for (const Kerberos::Entity entity : secondChildren)
	{
		if (entity.GetName() == "Target")
			secondTarget = entity;
	}

	ASSERT_TRUE(secondTarget);
	EXPECT_EQ(secondRoot.GetComponent<Kerberos::GrassInteractorComponent>().RigidbodyEntity,
		secondTarget.GetUUID());
	EXPECT_NE(secondTarget.GetUUID(), firstTarget.GetUUID());

	std::filesystem::remove(prefabPath, ec);
}

TEST(AuthoredPrefabTest, SavingChildClearsExternalParent)
{
	const std::filesystem::path prefabPath =
		std::filesystem::temp_directory_path() / "kerberos_authored_child_prefab_test.kbrprefab";

	std::error_code ec;
	std::filesystem::remove(prefabPath, ec);

	const Kerberos::Ref<Kerberos::Scene> scene = Kerberos::CreateRef<Kerberos::Scene>();
	const Kerberos::Entity parent = scene->CreateEntity("Parent");
	const Kerberos::Entity child = scene->CreateEntity("Child");
	scene->SetParent(child, parent, false);

	ASSERT_TRUE(Kerberos::PrefabSerializer::SerializePrefabFromEntity(
		scene, child, prefabPath, "ChildPrefab"));

	const YAML::Node document = YAML::LoadFile(prefabPath.string());
	ASSERT_TRUE(document["Entities"]);
	ASSERT_EQ(document["Entities"].size(), 1u);
	const YAML::Node hierarchy = document["Entities"][0]["HierarchyComponent"];
	ASSERT_TRUE(hierarchy);
	EXPECT_EQ(hierarchy["Parent"].as<uint64_t>(), 0u);

	std::filesystem::remove(prefabPath, ec);
}

TEST(AuthoredPrefabTest, PipelineImporterCopiesSourceIntoCache)
{
	const std::filesystem::path root =
		std::filesystem::temp_directory_path() / "kerberos_prefab_pipeline_test";
	const std::filesystem::path assetsRoot = root / "Assets";
	const std::filesystem::path cacheRoot = root / "Cache";
	const std::filesystem::path sourcePath = assetsRoot / "Prefabs" / "PipelinePrefab.kbrprefab";

	std::error_code ec;
	std::filesystem::remove_all(root, ec);
	std::filesystem::create_directories(sourcePath.parent_path(), ec);
	ASSERT_FALSE(ec);

	const Kerberos::Ref<Kerberos::Scene> scene = Kerberos::CreateRef<Kerberos::Scene>();
	const Kerberos::Entity rootEntity = scene->CreateEntity("PipelineRoot");
	ASSERT_TRUE(Kerberos::PrefabSerializer::SerializePrefabFromEntity(
		scene, rootEntity, sourcePath, "PipelinePrefab"));

	Kerberos::PrefabPipelineImporter importer;
	EXPECT_TRUE(importer.SupportsExtension(".kbrprefab"));
	EXPECT_TRUE(importer.SupportsExtension("KBRPREFAB"));

	Kerberos::ImportContext context{
		.SourceAbsolutePath = sourcePath,
		.AssetRootAbsolutePath = assetsRoot,
		.CacheRootAbsolutePath = cacheRoot,
		.Meta = Kerberos::AssetMetaFile{}
	};

	const Kerberos::ImportResult result = importer.Import(context);
	EXPECT_EQ(result.SourceLibraryPath.generic_string(), "Prefabs/PipelinePrefab.kbrprefab");
	EXPECT_TRUE(std::filesystem::exists(cacheRoot / result.SourceLibraryPath));

	std::filesystem::remove_all(root, ec);
}

TEST(AuthoredPrefabTest, BuildCoordinatorRegistersAuthoredPrefabLibraryPath)
{
	const std::filesystem::path root =
		std::filesystem::temp_directory_path() / "kerberos_prefab_build_test";
	const std::filesystem::path assetsRoot = root / "Assets";
	const std::filesystem::path cacheRoot = root / "Cache";
	const std::filesystem::path sourcePath = assetsRoot / "Prefabs" / "BuiltPrefab.kbrprefab";

	std::error_code ec;
	std::filesystem::remove_all(root, ec);
	std::filesystem::create_directories(sourcePath.parent_path(), ec);
	ASSERT_FALSE(ec);

	const Kerberos::Ref<Kerberos::Scene> scene = Kerberos::CreateRef<Kerberos::Scene>();
	const Kerberos::Entity rootEntity = scene->CreateEntity("BuiltRoot");
	ASSERT_TRUE(Kerberos::PrefabSerializer::SerializePrefabFromEntity(
		scene, rootEntity, sourcePath, "BuiltPrefab"));

	Kerberos::AssetMetaService metaService(assetsRoot);
	Kerberos::ImporterRegistry importers;
	importers.Register(Kerberos::CreateRef<Kerberos::PrefabPipelineImporter>());
	Kerberos::AssetRegistry registry;
	Kerberos::AssetBuildCoordinator coordinator(
		assetsRoot, cacheRoot, metaService, importers, &registry);

	const Kerberos::AssetBuildReport report = coordinator.Build(sourcePath, true);
	EXPECT_TRUE(report.Built);
	for (const std::string& error : report.Errors)
		ADD_FAILURE() << error;

	const std::filesystem::path registryPath = std::filesystem::path{"Prefabs"} / "BuiltPrefab.kbrprefab";
	ASSERT_TRUE(registry.ContainsPath(registryPath));
	const Kerberos::AssetHandle handle = registry.GetHandle(registryPath);
	ASSERT_TRUE(handle.IsValid());
	ASSERT_TRUE(registry.Contains(handle));

	const Kerberos::AssetMetadata& metadata = registry.Get(handle);
	EXPECT_EQ(metadata.Type, Kerberos::AssetType::Prefab);
	EXPECT_EQ(metadata.RootSourceHandle, handle);
	EXPECT_FALSE(metadata.LibraryPath.empty());
	EXPECT_TRUE(std::filesystem::exists(cacheRoot / metadata.LibraryPath));

	std::filesystem::remove_all(root, ec);
}

TEST(AuthoredPrefabTest, RuntimeAssetLoaderReadsAuthoredPrefab)
{
	const std::filesystem::path prefabPath =
		std::filesystem::temp_directory_path() / "kerberos_authored_loader_test.kbrprefab";

	std::error_code ec;
	std::filesystem::remove(prefabPath, ec);

	const Kerberos::Ref<Kerberos::Scene> scene = Kerberos::CreateRef<Kerberos::Scene>();
	const Kerberos::Entity root = scene->CreateEntity("LoaderRoot");
	ASSERT_TRUE(Kerberos::PrefabSerializer::SerializePrefabFromEntity(
		scene, root, prefabPath, "LoaderPrefab"));

	const Kerberos::AssetHandle handle = Kerberos::AssetHandle(0xA11CE5U);
	Kerberos::AssetMetadata metadata;
	metadata.Type = Kerberos::AssetType::Prefab;
	metadata.Filepath = prefabPath.filename();
	metadata.LibraryPath = prefabPath.filename();

	const auto prefab = std::dynamic_pointer_cast<Kerberos::Prefab>(
		Kerberos::RuntimeAssetLoader::Load(handle, metadata, prefabPath));
	ASSERT_NE(prefab, nullptr);
	EXPECT_EQ(prefab->GetHandle(), handle);
	EXPECT_EQ(prefab->Format, Kerberos::PrefabFormat::Authored);
	EXPECT_EQ(prefab->GetName(), "LoaderPrefab");
	EXPECT_FALSE(prefab->AuthoredYaml.empty());

	std::filesystem::remove(prefabPath, ec);
}
