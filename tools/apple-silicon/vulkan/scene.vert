#version 450
layout(location = 0) in vec3 inPos;
layout(location = 1) in vec4 inColor;
layout(location = 2) in vec2 inUV;
layout(location = 0) out vec4 color;
layout(location = 1) out vec2 uv;
layout(push_constant) uniform Push { vec2 offset; float scale; float pad; } pc;
void main() {
	color = inColor;
	uv = inUV;
	gl_Position = vec4(inPos.xy * pc.scale + pc.offset, inPos.z, 1.0);
}
