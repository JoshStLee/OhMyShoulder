#pragma once

// Hooks the game's vertex-shader factory early and saves the original D3D9 bytecode.
void InstallVertexShaderCaptureHook();

// Hooks SkinShader::SetupTransformationsAlt after the game has loaded.
void InstallSkinningHook();
