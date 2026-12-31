// Shader pack translation for builds without the Direct3D 9 renderer: the OpenGL renderers compile a
// pack's GLSL themselves, so there is nothing to translate and nothing to show (see
// falcon/gfx/shader_translation.hpp).

#include "falcon/gfx/shader_translation.hpp"

namespace falcon {

namespace {
ShaderTranslationStatus g_idle;
}

void shaderTranslationBegin(const std::string&, const std::vector<ShaderTranslationProgram>&) { g_idle = {}; }
void shaderTranslationCancel() { g_idle = {}; }
ShaderTranslationStatus shaderTranslationStatus() { return g_idle; }
bool shaderTranslationSupported() { return false; }
void shaderTranslationClearCache() {}

}  // namespace falcon
