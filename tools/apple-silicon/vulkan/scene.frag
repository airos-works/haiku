#version 450
layout(location = 0) in vec4 color;
layout(location = 1) in vec2 uv;
layout(location = 0) out vec4 outColor;
layout(set = 0, binding = 0) uniform sampler2D tex;
void main() {
	vec4 t = texture(tex, uv);
	outColor = vec4(color.rgb * t.rgb + 0.125 * t.aaa, color.a);
}
