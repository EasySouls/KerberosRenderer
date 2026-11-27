#include "Scene/Components/UIComponents.hpp"
#include "Scene/Entity.hpp"
#include "Scene/Scene.hpp"

#include <gtest/gtest.h>

#include <glm/glm.hpp>

#include <string>

import Kerberos;

namespace
{
	Kerberos::Entity CreateCanvas(Kerberos::Scene& scene, const std::string& name,
	                              const bool visible, const bool modal)
	{
		Kerberos::Entity entity = scene.CreateEntity(name);
		auto& canvas = entity.AddComponent<Kerberos::UICanvasComponent>();
		canvas.Visible = visible;
		canvas.BlockSceneInput = modal;
		return entity;
	}

	Kerberos::Entity CreatePanel(Kerberos::Scene& scene, const std::string& name,
	                             const Kerberos::Entity parent = {})
	{
		Kerberos::Entity entity = scene.CreateEntity(name);
		auto& element = entity.AddComponent<Kerberos::UIElementComponent>();
		element.Type = Kerberos::UIElementType::Panel;
		element.Size = { 100.0f, 40.0f };

		if (parent)
			scene.SetParent(entity, parent, false);

		return entity;
	}

	void UpdateAndBuild(Kerberos::Scene& scene)
	{
		constexpr glm::vec2 screenSize{ 1920.0f, 1080.0f };
		const glm::mat4 viewProjection{ 1.0f };

		scene.GetUISystem().Update(scene, screenSize, viewProjection, {}, false);
		scene.GetUISystem().BuildDrawData(scene, screenSize, viewProjection,
		                                 [](const Kerberos::AssetHandle&) { return 0u; });
	}
}

TEST(UITest, HiddenCanvasSubtreeProducesNoDrawData)
{
	const Kerberos::Ref<Kerberos::Scene> scene = Kerberos::CreateRef<Kerberos::Scene>();
	const Kerberos::Entity canvas = CreateCanvas(*scene, "HiddenCanvas", false, false);
	CreatePanel(*scene, "Panel", canvas);

	UpdateAndBuild(*scene);

	const Kerberos::UIDrawData& draw = scene->GetUISystem().GetDrawData();
	EXPECT_TRUE(draw.Empty());
}

TEST(UITest, HiddenCanvasWithOwnElementProducesNoDrawData)
{
	const Kerberos::Ref<Kerberos::Scene> scene = Kerberos::CreateRef<Kerberos::Scene>();
	Kerberos::Entity canvas = CreateCanvas(*scene, "HiddenBackdrop", false, false);
	auto& backdrop = canvas.AddComponent<Kerberos::UIElementComponent>();
	backdrop.Type = Kerberos::UIElementType::Panel;
	backdrop.Size = { 1920.0f, 1080.0f };

	UpdateAndBuild(*scene);

	const Kerberos::UIDrawData& draw = scene->GetUISystem().GetDrawData();
	EXPECT_TRUE(draw.Empty());
}

TEST(UITest, VisibleCanvasAndOrphanPanelProduceDrawData)
{
	const Kerberos::Ref<Kerberos::Scene> scene = Kerberos::CreateRef<Kerberos::Scene>();
	const Kerberos::Entity canvas = CreateCanvas(*scene, "VisibleCanvas", true, false);
	CreatePanel(*scene, "CanvasPanel", canvas);
	CreatePanel(*scene, "OrphanPanel");

	UpdateAndBuild(*scene);

	const Kerberos::UIDrawData& draw = scene->GetUISystem().GetDrawData();
	EXPECT_EQ(draw.Vertices.size(), 8u);
	EXPECT_EQ(draw.Indices.size(), 12u);
}

TEST(UITest, InputCaptureRequiresVisibleModalCanvas)
{
	const Kerberos::Ref<Kerberos::Scene> scene = Kerberos::CreateRef<Kerberos::Scene>();
	CreateCanvas(*scene, "HiddenModal", false, true);

	UpdateAndBuild(*scene);
	EXPECT_FALSE(scene->GetUISystem().IsInputCaptured());

	CreateCanvas(*scene, "VisibleModal", true, true);

	UpdateAndBuild(*scene);
	EXPECT_TRUE(scene->GetUISystem().IsInputCaptured());
}
