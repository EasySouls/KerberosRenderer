#pragma once

namespace Kerberos {

/// Registers the renderer's runtime-changeable globals in the automation
/// settings registry. Called once at the end of Renderer::Init.
void RegisterRendererSettings();

}
