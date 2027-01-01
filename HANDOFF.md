# OhMyShoulder handoff

## Final state (2027-01-02)

OhMyShoulder is an xNVSE plugin experiment for Fallout: New Vegas runtime 1.4.0.525. Its goal was to implement dual quaternion skinning into the body and hopefully fix the body. It didn't really work out yet. 
## Current source

- `SkinningDQS.hlsl` replaces `SKIN2001.vso` with a D3D9 `vs_3_0` shader. It applies normal-strength DQS to the full SKIN2001 mesh when the contributing transforms are valid, and falls back to LBS otherwise. LBS remains for tangent, binormal, and normal directions.
- `SkinningDqsBytecode.h` was regenerated from that HLSL with the Windows SDK x86 `fxc`; the shader compiled successfully to 5036 bytes.
- `SkinningHook.cpp` uploads the converted palette and keeps the backslash / pipe A/B toggle. The temporary F7 vertex-color diagnostic and upper-arm name gate have been removed.
- No SLS shader is replaced. NVGX compatibility is out of scope.
- The DLL was not built in this final cleanup. Dev builds it in Visual Studio (Debug Win32).

## What the tests established

- A temporary position-offset shader moved the undressed third-person body, head, and exposed arms, confirming SKIN2001 is visible in game.
- A temporary 10x DQS-minus-LBS displacement visibly distorted the character, confirming the computed DQS path differs from LBS. That diagnostic was removed.
- At normal strength, same-pose comparisons did not show a meaningful shoulder change. The DQS experiment therefore did not solve the target deformation. The likely next direction, if the work is resumed, is correcting the mesh's shoulder weights in Outfit Studio rather than expanding shader coverage.

## Build and install notes
 
- Earlier post-build commands copied a DLL directly into the game's real `Data\NVSE\Plugins`, outside MO2's virtualized mod path. That deployment was not confirmed cleaned up; check it before any future game test.
- Shader captures and game logs are outside the repository. Captures were under MO2 Overwrite  
