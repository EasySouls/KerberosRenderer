#include "Input/InputState.hpp"

#include <gtest/gtest.h>

using namespace Kerberos;

TEST(InputStateTest, PressEdgeIsOnlyOnTransitionFrame)
{
    InputState state;
    state.BeginFrame();
    state.OnKey(Key::W, true);

    EXPECT_TRUE(state.IsKeyDown(Key::W));
    EXPECT_TRUE(state.IsKeyPressed(Key::W));
    EXPECT_FALSE(state.IsKeyReleased(Key::W));

    state.BeginFrame();

    EXPECT_TRUE(state.IsKeyDown(Key::W));
    EXPECT_FALSE(state.IsKeyPressed(Key::W));
    EXPECT_FALSE(state.IsKeyReleased(Key::W));
}

TEST(InputStateTest, ReleaseEdgeIsOnlyOnTransitionFrame)
{
    InputState state;
    state.BeginFrame();
    state.OnKey(Key::W, true);
    state.BeginFrame();
    state.OnKey(Key::W, false);

    EXPECT_FALSE(state.IsKeyDown(Key::W));
    EXPECT_FALSE(state.IsKeyPressed(Key::W));
    EXPECT_TRUE(state.IsKeyReleased(Key::W));

    state.BeginFrame();
    EXPECT_FALSE(state.IsKeyReleased(Key::W));
}

TEST(InputStateTest, RepeatDoesNotProduceANewPress)
{
    InputState state;
    state.BeginFrame();
    state.OnKey(Key::W, true);
    state.BeginFrame();
    state.OnKeyRepeat(Key::W);

    EXPECT_TRUE(state.IsKeyDown(Key::W));
    EXPECT_FALSE(state.IsKeyPressed(Key::W));
}

TEST(InputStateTest, PressAndReleaseBetweenFramesRetainBothEdges)
{
    InputState state;
    state.BeginFrame();
    state.OnKey(Key::Space, true);
    state.OnKey(Key::Space, false);

    EXPECT_FALSE(state.IsKeyDown(Key::Space));
    EXPECT_TRUE(state.IsKeyPressed(Key::Space));
    EXPECT_TRUE(state.IsKeyReleased(Key::Space));
}

TEST(InputStateTest, MouseButtonEdges)
{
    InputState state;
    state.BeginFrame();
    state.OnMouseButton(Mouse::ButtonLeft, true);

    EXPECT_TRUE(state.IsMouseButtonDown(Mouse::ButtonLeft));
    EXPECT_TRUE(state.IsMouseButtonPressed(Mouse::ButtonLeft));
    EXPECT_FALSE(state.IsMouseButtonReleased(Mouse::ButtonLeft));

    state.BeginFrame();
    state.OnMouseButton(Mouse::ButtonLeft, false);

    EXPECT_FALSE(state.IsMouseButtonDown(Mouse::ButtonLeft));
    EXPECT_TRUE(state.IsMouseButtonReleased(Mouse::ButtonLeft));
}

TEST(InputStateTest, MouseDeltaAccumulatesAndResets)
{
    InputState state;
    state.BeginFrame();
    state.OnMouseMoved(100.0f, 200.0f);

    EXPECT_EQ(state.GetMousePosition(), glm::vec2(100.0f, 200.0f));
    EXPECT_EQ(state.GetMouseDelta(), glm::vec2(0.0f)); // first sample only seeds

    state.OnMouseMoved(110.0f, 205.0f);
    EXPECT_EQ(state.GetMouseDelta(), glm::vec2(10.0f, 5.0f));

    state.BeginFrame();
    EXPECT_EQ(state.GetMouseDelta(), glm::vec2(0.0f));
    EXPECT_EQ(state.GetMousePosition(), glm::vec2(110.0f, 205.0f));
}

TEST(InputStateTest, ScrollAccumulatesAndResets)
{
    InputState state;
    state.BeginFrame();
    state.OnMouseScrolled(0.0f, 1.0f);
    state.OnMouseScrolled(0.0f, 1.0f);

    EXPECT_EQ(state.GetMouseScrollDelta(), glm::vec2(0.0f, 2.0f));

    state.BeginFrame();
    EXPECT_EQ(state.GetMouseScrollDelta(), glm::vec2(0.0f));
}

TEST(InputStateTest, FocusLossClearsHeldState)
{
    InputState state;
    state.BeginFrame();
    state.OnKey(Key::W, true);
    state.OnMouseButton(Mouse::ButtonLeft, true);
    state.OnMouseMoved(50.0f, 50.0f);
    state.OnMouseMoved(60.0f, 60.0f);

    state.OnFocusLost();

    EXPECT_FALSE(state.IsKeyDown(Key::W));
    EXPECT_FALSE(state.IsKeyPressed(Key::W));
    EXPECT_FALSE(state.IsKeyReleased(Key::W));
    EXPECT_FALSE(state.IsMouseButtonDown(Mouse::ButtonLeft));
    EXPECT_EQ(state.GetMouseDelta(), glm::vec2(0.0f));
}

TEST(InputStateTest, CursorLockFlagIsCached)
{
    InputState state;
    EXPECT_FALSE(state.IsCursorLocked());

    state.SetCursorLocked(true);
    EXPECT_TRUE(state.IsCursorLocked());

    state.SetCursorLocked(false);
    EXPECT_FALSE(state.IsCursorLocked());
}

TEST(InputStateTest, OutOfRangeCodesAreIgnored)
{
    InputState state;
    state.BeginFrame();
    state.OnKey(10000, true);
    state.OnMouseButton(100, true);

    EXPECT_FALSE(state.IsKeyDown(10000));
    EXPECT_FALSE(state.IsMouseButtonDown(100));
}