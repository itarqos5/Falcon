#version 450
// The Vulkan twin of kCopyFragment in src/gfx/post_process.cpp.
layout(set = 1, binding = 0) uniform sampler2D uSource;
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;
void main() {
    fragColor = texture(uSource, vUv);
}
