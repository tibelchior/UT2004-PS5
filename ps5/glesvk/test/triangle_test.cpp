// Draws through the shim without the engine: a vertex coloured triangle with a uniform tint and a texture, into an
// offscreen texture first, then that texture onto the default framebuffer. Writes triangle.ppm.
#define GL_GLEXT_PROTOTYPES 1
#include "../glesvk.h"
#include <GLES3/gl3.h>
#include <cstdio>
#include <cstring>
#include <vector>
static void Present(const void* Rgba, int W, int H, int, void*)
{
	FILE* F = fopen("triangle.ppm", "wb"); fprintf(F, "P6\n%d %d\n255\n", W, H);
	for( int i = 0; i < W * H; i++ ) fwrite((const char*)Rgba + i * 4, 1, 3, F);
	fclose(F);
}
static GLuint MakeProgram(const char* VS, const char* FS)
{
	GLuint V = glCreateShader(GL_VERTEX_SHADER), F = glCreateShader(GL_FRAGMENT_SHADER);
	glShaderSource(V, 1, &VS, 0); glShaderSource(F, 1, &FS, 0);
	GLuint P = glCreateProgram(); glAttachShader(P, V); glAttachShader(P, F);
	glBindAttribLocation(P, 0, "aPosition"); glBindAttribLocation(P, 1, "aColor");
	glLinkProgram(P);
	GLint Ok = 0; glGetProgramiv(P, GL_LINK_STATUS, &Ok);
	if( !Ok ) { char Log[4096]; glGetProgramInfoLog(P, sizeof(Log), 0, Log); fprintf(stderr, "link: %s\n", Log); return 0; }
	return P;
}
int main()
{
	if( !glesvk_Init() ) return 1;
	glesvk_SetPresentCallback(Present, 0);
	glesvk_SetWindowSize(256, 256);
	printf("%s | %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
	GLuint Tri = MakeProgram(
		"#version 300 es\nin vec4 aPosition; in vec4 aColor; out vec4 vColor; uniform vec4 Tint; uniform mat4 M;\n"
		"void main(){ vColor = aColor * Tint; gl_Position = M * aPosition; }\n",
		"#version 300 es\nprecision mediump float; in vec4 vColor; out vec4 FragColor;\nvoid main(){ FragColor = vColor; }\n");
	GLuint Show = MakeProgram(
		"#version 300 es\nin vec4 aPosition; in vec4 aColor; out vec2 vUV; void main(){ vUV = aPosition.xy * 0.5 + 0.5; gl_Position = aPosition; }\n",
		"#version 300 es\nprecision mediump float; uniform sampler2D Tex; in vec2 vUV; out vec4 FragColor;\nvoid main(){ FragColor = vec4(texture(Tex, vUV).rgb, 1.0); }\n");
	if( !Tri || !Show ) return 2;
	float Verts[] = { -0.8f,-0.8f,0,1,  1,0,0,1,   0.8f,-0.8f,0,1,  0,1,0,1,   0.f,0.8f,0,1,  0,0,1,1 };
	float Quad[] = { -1,-1,0,1, 1,1,1,1,  3,-1,0,1, 1,1,1,1,  -1,3,0,1, 1,1,1,1 };
	GLuint Buf[2]; glGenBuffers(2, Buf);
	glBindBuffer(GL_ARRAY_BUFFER, Buf[0]); glBufferData(GL_ARRAY_BUFFER, sizeof(Verts), Verts, GL_STATIC_DRAW);
	glBindBuffer(GL_ARRAY_BUFFER, Buf[1]); glBufferData(GL_ARRAY_BUFFER, sizeof(Quad), Quad, GL_STATIC_DRAW);
	GLuint VAO; glGenVertexArrays(1, &VAO); glBindVertexArray(VAO);
	// Offscreen target.
	GLuint Rt, Fb; glGenTextures(1, &Rt); glBindTexture(GL_TEXTURE_2D, Rt); glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 128, 128);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glGenFramebuffers(1, &Fb); glBindFramebuffer(GL_FRAMEBUFFER, Fb); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, Rt, 0);
	if( glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE ) { fprintf(stderr, "incomplete\n"); return 3; }
	for( int frame = 0; frame < 3; frame++ )
	{
		glBindFramebuffer(GL_FRAMEBUFFER, Fb);
		glViewport(0, 0, 128, 128); glDisable(GL_SCISSOR_TEST);
		glClearColor(0.1f, 0.1f, 0.3f, 1); glClear(GL_COLOR_BUFFER_BIT);
		glUseProgram(Tri);
		float Tint[4] = {1, 1, 0.5f, 1}; glUniform4fv(glGetUniformLocation(Tri, "Tint"), 1, Tint);
		float M[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1}; glUniformMatrix4fv(glGetUniformLocation(Tri, "M"), 1, GL_FALSE, M);
		glBindBuffer(GL_ARRAY_BUFFER, Buf[0]);
		glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 32, (void*)0); glEnableVertexAttribArray(0);
		glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 32, (void*)16); glEnableVertexAttribArray(1);
		glDrawArrays(GL_TRIANGLES, 0, 3);

		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		glViewport(0, 0, 256, 256);
		glClearColor(0.2f, 0.2f, 0.2f, 1); glClear(GL_COLOR_BUFFER_BIT);
		glUseProgram(Show);
		glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, Rt);
		glUniform1i(glGetUniformLocation(Show, "Tex"), 0);
		glBindBuffer(GL_ARRAY_BUFFER, Buf[1]);
		glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 32, (void*)0); glEnableVertexAttribArray(0);
		glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 32, (void*)16); glEnableVertexAttribArray(1);
		glDrawArrays(GL_TRIANGLES, 0, 3);
		glesvk_SwapBuffers();
	}
	printf("done, error %x\n", glGetError());
	return 0;
}
