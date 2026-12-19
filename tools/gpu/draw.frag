#version 450
layout(push_constant) uniform K { float time; int mode; float a, b; } k;
layout(location = 0) in vec3 colour;
layout(location = 0) out vec4 o;
void main()
{
	if (k.mode != 0) {
		o = vec4(colour, 1);
		return;
	}
	vec2 c = gl_FragCoord.xy / 1080 * 2.2 - vec2(2.6, 1.1) + k.time * 0.01, z = vec2(0);
	int i = 0;
	for (; i < 200 && dot(z, z) < 16; i++)
		z = vec2(z.x * z.x - z.y * z.y, 2 * z.x * z.y) + c;
	o = vec4(vec3(i * 3 % 256, i * 7 % 256, i * 11 % 256) / 255, 1);
}
