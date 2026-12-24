/*
 * OpenGL 3.3, core profile, with no window: what 2.1 did not have and the
 * Mac's driver is new at. Each line is "name ok" or "name: what came instead".
 * Run in the guest by tools/gpu/gpu-test.sh. A name as argument: only that.
 */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#define GL_GLEXT_PROTOTYPES
#include <GL/glcorearb.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define W 64

static int bad;

static void check(const char *name, int ok, const char *fmt, double a, double b)
{
	GLenum e = glGetError();

	if (ok && !e)
		printf("%s ok\n", name);
	else {
		printf("%s: ", name);
		printf(fmt, a, b);
		printf(" error %#x\n", e);
		bad++;
	}
	fflush(stdout);
}

static GLuint program(const char *vs, const char *gs, const char *fs, const char *out)
{
	const char *src[3] = { vs, gs, fs };
	GLenum kind[3] = { GL_VERTEX_SHADER, GL_GEOMETRY_SHADER, GL_FRAGMENT_SHADER };
	GLuint p = glCreateProgram();
	char log[1000];
	GLint ok;

	for (int i = 0; i < 3; i++) {
		if (!src[i])
			continue;
		const char *both[2] = { "#version 330 core\n", src[i] };
		GLuint s = glCreateShader(kind[i]);
		glShaderSource(s, 2, both, NULL);
		glCompileShader(s);
		glAttachShader(p, s);
	}
	if (out)
		glTransformFeedbackVaryings(p, 1, &out, GL_INTERLEAVED_ATTRIBS);
	glLinkProgram(p);
	glGetProgramiv(p, GL_LINK_STATUS, &ok);
	if (!ok) {
		glGetProgramInfoLog(p, sizeof(log), NULL, log);
		printf("link: %s\n", log);
		exit(1);
	}
	return p;
}

/* A triangle that covers the whole target */
#define FULL "void main() { gl_Position = vec4(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1, 0, 1); }"

static unsigned pixel(int x, int y)
{
	unsigned char c[4] = { 0 };

	glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
	return (unsigned)c[0] << 16 | c[1] << 8 | c[2];
}

static void clear(void)
{
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
}

/* Nine vertices doubled into a buffer, counted by both queries */
static void feedback(void)
{
	GLuint p = program("out float v; void main() { v = float(gl_VertexID) * 2.0; }",
			   NULL, NULL, "v");
	GLuint buf, q[2], n[2] = { 0, 0 };
	float got[9] = { 0 }, sum = 0;

	glUseProgram(p);
	glGenBuffers(1, &buf);
	glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, buf);
	glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, sizeof(got), NULL, GL_STREAM_READ);
	glGenQueries(2, q);
	glEnable(GL_RASTERIZER_DISCARD);
	glBeginQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, q[0]);
	glBeginTransformFeedback(GL_TRIANGLES);
	glDrawArrays(GL_TRIANGLES, 0, 9);
	glEndTransformFeedback();
	glEndQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN);
	glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof(got), got);
	for (int i = 0; i < 9; i++)
		sum += got[i];
	glGetQueryObjectuiv(q[0], GL_QUERY_RESULT, &n[0]);
	check("feedback", sum == 72 && n[0] == 3, "sum %g, %g triangles", sum, n[0]);
	glBeginQuery(GL_PRIMITIVES_GENERATED, q[1]);
	glBeginTransformFeedback(GL_TRIANGLES);
	glDrawArrays(GL_TRIANGLES, 0, 9);
	glEndTransformFeedback();
	glEndQuery(GL_PRIMITIVES_GENERATED);
	glGetQueryObjectuiv(q[1], GL_QUERY_RESULT, &n[1]);
	check("generated", n[1] == 3, "%g triangles, not %g", n[1], 3);
	/* The Mac's driver cannot count them without feedback */
	n[1] = 0;
	glBeginQuery(GL_PRIMITIVES_GENERATED, q[1]);
	glDrawArrays(GL_TRIANGLES, 0, 9);
	glEndQuery(GL_PRIMITIVES_GENERATED);
	glGetQueryObjectuiv(q[1], GL_QUERY_RESULT, &n[1]);
	glDisable(GL_RASTERIZER_DISCARD);
	printf("generated without feedback: %u of 3\n", n[1]);
}

/* One point made into the whole picture */
static void geometry(void)
{
	GLuint p = program("void main() { gl_Position = vec4(0); }",
		"layout(points) in; layout(triangle_strip, max_vertices = 4) out;"
		"void main() { for (int i = 0; i < 4; i++) {"
		" gl_Position = vec4((i & 1) * 2 - 1, (i & 2) - 1, 0, 1); EmitVertex(); } }",
		"out vec4 c; void main() { c = vec4(0, 1, 0, 1); }", NULL);

	clear();
	glUseProgram(p);
	glDrawArrays(GL_POINTS, 0, 1);
	check("geometry", pixel(1, 1) == 0x00ff00 && pixel(W - 2, W - 2) == 0x00ff00,
	      "%06.0f %06.0f", pixel(1, 1), pixel(W - 2, W - 2));
}

/* A flat colour is the last vertex's, or the first's when asked */
static void flat(void)
{
	GLuint p = program("flat out int v; void main() { v = gl_VertexID;"
		" gl_Position = vec4(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1, 0, 1); }",
		NULL, "flat in int v; out vec4 c; void main() { c = vec4(v == 0, v == 1, v == 2, 1); }",
		NULL);
	unsigned last, first;

	glUseProgram(p);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	last = pixel(W / 2, W / 2);
	glProvokingVertex(GL_FIRST_VERTEX_CONVENTION);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	first = pixel(W / 2, W / 2);
	glProvokingVertex(GL_LAST_VERTEX_CONVENTION);
	check("flat", last == 0x0000ff && first == 0xff0000, "%06.0f %06.0f", last, first);
}

/* A uniform block, 100 instances, and an occlusion query */
static void instances(void)
{
	GLuint p = program(
		"void main() { vec2 at = vec2(gl_InstanceID % 10, gl_InstanceID / 10);"
		" vec2 c = vec2(gl_VertexID & 1, gl_VertexID >> 1);"
		" gl_Position = vec4((at + c) / 5.0 - 1.0, 0, 1); }", NULL,
		"layout(std140) uniform b { vec4 colour; }; out vec4 c; void main() { c = colour; }",
		NULL);
	float colour[4] = { 1, 0, 1, 1 };
	GLuint buf, q, any = 0;

	clear();
	glUseProgram(p);
	glGenBuffers(1, &buf);
	glBindBufferBase(GL_UNIFORM_BUFFER, 0, buf);
	glBufferData(GL_UNIFORM_BUFFER, sizeof(colour), colour, GL_STATIC_DRAW);
	glGenQueries(1, &q);
	glBeginQuery(GL_ANY_SAMPLES_PASSED, q);
	glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, 100);
	glEndQuery(GL_ANY_SAMPLES_PASSED);
	glGetQueryObjectuiv(q, GL_QUERY_RESULT, &any);
	check("instances", any && pixel(1, 1) == 0xff00ff && pixel(W - 2, W - 2) == 0xff00ff,
	      "%06.0f %06.0f", pixel(1, 1), pixel(W - 2, W - 2));
}

/* Drawn with four samples, resolved, then stretched */
static void blits(GLuint to)
{
	GLuint p = program(FULL, NULL, "out vec4 c; void main() { c = vec4(0, 1, 1, 1); }", NULL);
	GLuint fb[2], rb[2];

	glGenFramebuffers(2, fb);
	glGenRenderbuffers(2, rb);
	for (int i = 0; i < 2; i++) {
		glBindRenderbuffer(GL_RENDERBUFFER, rb[i]);
		glRenderbufferStorageMultisample(GL_RENDERBUFFER, i ? 0 : 4, GL_RGBA8, W / 2, W / 2);
		glBindFramebuffer(GL_FRAMEBUFFER, fb[i]);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[i]);
	}
	glBindFramebuffer(GL_FRAMEBUFFER, fb[0]);
	glViewport(0, 0, W / 2, W / 2);
	glUseProgram(p);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fb[1]);
	glBlitFramebuffer(0, 0, W / 2, W / 2, 0, 0, W / 2, W / 2, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, fb[1]);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, to);
	glViewport(0, 0, W, W);
	clear();
	glBlitFramebuffer(0, 0, W / 2, W / 2, 0, 0, W, W, GL_COLOR_BUFFER_BIT, GL_LINEAR);
	glBindFramebuffer(GL_FRAMEBUFFER, to);
	check("blits", pixel(1, 1) == 0x00ffff && pixel(W - 2, W - 2) == 0x00ffff,
	      "%06.0f %06.0f", pixel(1, 1), pixel(W - 2, W - 2));
}

int main(int argc, char **argv)
{
	PFNEGLGETPLATFORMDISPLAYEXTPROC get = (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
	EGLDisplay d = get(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	EGLint want[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3,
		EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE };
	const char *only = argc > 1 ? argv[1] : NULL;
	GLuint vao, fb, rb;
	EGLContext c;

	if (!eglInitialize(d, NULL, NULL) || !eglBindAPI(EGL_OPENGL_API) ||
	    !(c = eglCreateContext(d, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, want)) ||
	    !eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, c)) {
		printf("context: none %#x\n", eglGetError());
		return 1;
	}
	printf("%s | %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
	glGenVertexArrays(1, &vao);
	glBindVertexArray(vao);
	glGenFramebuffers(1, &fb);
	glGenRenderbuffers(1, &rb);
	glBindRenderbuffer(GL_RENDERBUFFER, rb);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, W, W);
	glBindFramebuffer(GL_FRAMEBUFFER, fb);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
	glViewport(0, 0, W, W);
	clear();
#define RUN(name, call) if (!only || !strcmp(only, name)) call
	RUN("feedback", feedback());
	RUN("geometry", geometry());
	RUN("flat", flat());
	RUN("instances", instances());
	RUN("blits", blits(fb));
	return bad != 0;
}
