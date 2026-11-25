@echo off

set SLANGC=%VULKAN_SDK%\bin\slangc.exe

echo Using Slang compiler: %SLANGC%

if not exist "%SLANGC%" (
    echo ERROR: slangc.exe not found at "%SLANGC%". Is VULKAN_SDK set correctly?
    pause
    exit /b 1
)

"%SLANGC%" simple.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/simple.spv
"%SLANGC%" shadowmap_csm.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/shadowmap_csm.spv
"%SLANGC%" shadowmap_omni.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/shadowmap_omni.spv
"%SLANGC%" depthprepass.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/depthprepass.spv
"%SLANGC%" pbrtextured.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/pbrtextured.spv
"%SLANGC%" skybox.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/skybox.spv
"%SLANGC%" genbrdflut.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/genbrdflut.spv
"%SLANGC%" irradiancecube.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/irradiancecube.spv
"%SLANGC%" prefilterenvmap.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/prefilterenvmap.spv
"%SLANGC%" normaldebug.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry geometryMain -entry fragmentMain -o ../Cache/Shaders/normaldebug.spv
"%SLANGC%" pbr_ray_query_shadows.slang -target spirv -profile spirv_1_6 -capability spvRayQueryKHR -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/pbr_ray_query_shadows.spv
"%SLANGC%" collider_lines.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/collider_lines.spv
"%SLANGC%" transparent.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/transparent.spv
"%SLANGC%" transparency_resolve.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry resolveMain -o ../Cache/Shaders/transparency_resolve.spv
"%SLANGC%" gtao.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry computeMain -o ../Cache/Shaders/gtao.spv
"%SLANGC%" light_culling.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry computeMain -o ../Cache/Shaders/light_culling.spv
"%SLANGC%" fxaa.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/fxaa.spv
"%SLANGC%" noop_post_process.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/noop_post_process.spv
"%SLANGC%" tonemapping_resolve.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/tonemapping_resolve.spv
"%SLANGC%" bloom_downsample.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry computeMain -o ../Cache/Shaders/bloom_downsample.spv
"%SLANGC%" bloom_upsample.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry computeMain -o ../Cache/Shaders/bloom_upsample.spv
"%SLANGC%" spatial_cross_bilateral_blur.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry computeMain -o ../Cache/Shaders/spatial_cross_bilateral_blur.spv
"%SLANGC%" smaa_edge.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/smaa_edge.spv
"%SLANGC%" smaa_weights.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/smaa_weights.spv
"%SLANGC%" smaa_neighbourhood_blend.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/smaa_neighbourhood_blend.spv
"%SLANGC%" particle_emit.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry computeMain -o ../Cache/Shaders/particle_emit.spv
"%SLANGC%" particle_prepare_simulation.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry computePrepareSimulate -o ../Cache/Shaders/particle_prepare_simulation.spv
"%SLANGC%" particle_simulate.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry computeMain -o ../Cache/Shaders/particle_simulate.spv
"%SLANGC%" particle_finalize_simulation.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry computeFinalizeSimulate -o ../Cache/Shaders/particle_finalize_simulation.spv
"%SLANGC%" particle_draw.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/particle_draw.spv
"%SLANGC%" skinning.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry computeMain -o ../Cache/Shaders/skinning.spv
"%SLANGC%" grass.slang -target spirv -profile spirv_1_6 -capability spvGroupNonUniform -capability spvGroupNonUniformBallot -emit-spirv-directly -fvk-use-entrypoint-name -entry taskMain -entry meshMain -entry fragmentMain -o ../Cache/Shaders/grass.spv
"%SLANGC%" ui.slang -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name -entry vertexMain -entry fragmentMain -o ../Cache/Shaders/ui.spv

PAUSE