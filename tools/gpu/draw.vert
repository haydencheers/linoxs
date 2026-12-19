#version 450
layout(push_constant) uniform K { float time; int mode; float a, b; } k;
layout(location = 0) out vec3 colour;
void main()
{
	int v = gl_VertexIndex % 3, t = gl_VertexIndex / 3;
	vec2 c = vec2(v == 1 ? 2 : 0, v == 2 ? 2 : 0);
	gl_Position = vec4(c * 2 - 1, 0.5, 1);
	colour = vec3(0);
	if (k.mode == 1) {	/* a million on a wavy sheet, some behind others */
		vec2 g = vec2(t % 1000, t / 1000) / 1000 + (c * 0.5 - 0.5) * 0.004;
		float z = sin(g.x * 20 + k.time) * cos(g.y * 20);
		gl_Position = vec4(g * 1.8 - 0.9, z * 0.4 + 0.5, 1);
		gl_Position.y += z * 0.1;
		colour = vec3(g, z * 0.5 + 0.5);
	} else if (k.mode == 2) {
		gl_Position = vec4(vec2(k.a, k.b) * 1.9 - 0.95 + c * 0.005, 0.5, 1);
		colour = vec3(k.a, k.b, 0.7);
	}
}
