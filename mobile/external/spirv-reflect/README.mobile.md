# SPIRV-Reflect dependency

The files `spirv_reflect.c`, `spirv_reflect.h`, and
`include/spirv/unified1/spirv.h` are unmodified from KhronosGroup/SPIRV-Reflect
commit `6002a58dfc83cad60f206c5fc99b5a39d1623dcb`. The upstream project and
license are at https://github.com/KhronosGroup/SPIRV-Reflect; its Apache 2.0
`LICENSE` is included here. The SPIR-V header retains its own copyright and
MIT license notice; `LICENSE.spirv-headers` is the upstream SPIRV-Headers
license text. This is a minimal subset, used only by the optional
`VK_MOBILE_WITH_SPIRV_REFLECT` build, not by the default library.
