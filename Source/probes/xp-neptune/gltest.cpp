// SPDX-License-Identifier: MIT
// Regression test suite for xpopengl32.dll (OpenGL 1.1-1.5 -> Neptune d3d9.dll).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <gl/gl.h>
#include <stdio.h>
#include <string.h>

#ifndef GL_BGR_EXT
#define GL_BGR_EXT 0x80E0
#endif
#ifndef GL_ARRAY_BUFFER_ARB
#define GL_ARRAY_BUFFER_ARB 0x8892
#define GL_STATIC_DRAW_ARB  0x88E4
#endif

typedef void (APIENTRY *PFN_glGenBuffersARB)(GLsizei, GLuint *);
typedef void (APIENTRY *PFN_glBindBufferARB)(GLenum, GLuint);
typedef void (APIENTRY *PFN_glBufferDataARB)(GLenum, int, const void *, GLenum);
typedef void (APIENTRY *PFN_glDeleteBuffersARB)(GLsizei, const GLuint *);

static bool near_c(int a, int b, int tol) { int d = a - b; return (d < 0 ? -d : d) <= tol; }

int main() {
    HMODULE hGL = LoadLibraryA("opengl32.dll");
    if (!hGL) { printf("FAIL: LoadLibrary(opengl32.dll)\n"); return 1; }
    char modPath[MAX_PATH] = { 0 };
    GetModuleFileNameA(hGL, modPath, MAX_PATH);
    printf("Loaded opengl32.dll: %s\n", modPath);

    WNDCLASSA wc; memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "XpGLTestWnd";
    RegisterClassA(&wc);
    HWND hwnd = CreateWindowA("XpGLTestWnd", "GLTest", WS_POPUP, 0, 0, 256, 256, NULL, NULL, wc.hInstance, NULL);
    HDC hdc = GetDC(hwnd);

    PIXELFORMATDESCRIPTOR pfd; memset(&pfd, 0, sizeof(pfd));
    pfd.nSize = sizeof(pfd); pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA; pfd.cColorBits = 32; pfd.cDepthBits = 24;
    int pf = ChoosePixelFormat(hdc, &pfd);
    SetPixelFormat(hdc, pf, &pfd);
    HGLRC rc = wglCreateContext(hdc);
    if (!rc || !wglMakeCurrent(hdc, rc)) { printf("FAIL: wglCreateContext/MakeCurrent\n"); return 1; }

    printf("GL_VENDOR: %s\nGL_RENDERER: %s\nGL_VERSION: %s\n",
           glGetString(GL_VENDOR), glGetString(GL_RENDERER), glGetString(GL_VERSION));

    const char *mods[]={"opengl32.dll","vaggl.dll","vagd3d9.dll","d3d9.dll"};
    for (int i=0;i<4;i++) { HMODULE m=GetModuleHandleA(mods[i]); char path[MAX_PATH]={}; if(m&&GetModuleFileNameA(m,path,MAX_PATH))printf("GL module: %s\n",path); }
    int pass = 0, total = 10;
    BYTE px[4];

    /* Test 1: Clear + Immediate mode quad */
    glViewport(0, 0, 256, 256);
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(-1, 1, -1, 1, -1, 1);
    glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glDisable(GL_DEPTH_TEST); glDisable(GL_LIGHTING); glDisable(GL_TEXTURE_2D);
    glClearColor(0.0f, 0.0f, 0.5f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_QUADS);
    glColor3f(1.0f, 0.0f, 0.0f);
    glVertex2f(-0.5f, -0.5f); glVertex2f(0.5f, -0.5f); glVertex2f(0.5f, 0.5f); glVertex2f(-0.5f, 0.5f);
    glEnd();
    glReadPixels(128, 128, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    bool t1 = near_c(px[0], 255, 20) && near_c(px[1], 0, 20) && near_c(px[2], 0, 20);
    printf("Test1(GL-Clear+Quad): rgb=(%u,%u,%u) %s\n", px[0], px[1], px[2], t1 ? "PASS" : "FAIL");
    if (t1) ++pass;

    /* Test 2: Texture2D with GL_UNPACK_ALIGNMENT=1 and GL_BGR_EXT */
    BYTE bgrTex[4 * 3] = {
        0, 255, 0,   0, 255, 0,
        0, 255, 0,   0, 255, 0
    };
    GLuint tid = 0;
    glGenTextures(1, &tid);
    glBindTexture(GL_TEXTURE_2D, tid);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 2, 2, 0, GL_BGR_EXT, GL_UNSIGNED_BYTE, bgrTex);
    glEnable(GL_TEXTURE_2D);
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_QUADS);
    glColor3f(1.0f, 1.0f, 1.0f);
    glTexCoord2f(0, 0); glVertex2f(-0.5f, -0.5f);
    glTexCoord2f(1, 0); glVertex2f(0.5f, -0.5f);
    glTexCoord2f(1, 1); glVertex2f(0.5f, 0.5f);
    glTexCoord2f(0, 1); glVertex2f(-0.5f, 0.5f);
    glEnd();
    glReadPixels(128, 128, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    bool t2 = near_c(px[0], 0, 20) && near_c(px[1], 255, 20) && near_c(px[2], 0, 20);
    printf("Test2(GL-Tex2D+BGR+Align1): rgb=(%u,%u,%u) %s\n", px[0], px[1], px[2], t2 ? "PASS" : "FAIL");
    if (t2) ++pass;
    glDisable(GL_TEXTURE_2D);
    glDeleteTextures(1, &tid);

    /* Test 3: Display List */
    GLuint dl = glGenLists(1);
    glNewList(dl, GL_COMPILE);
    glBegin(GL_TRIANGLES);
    glColor3f(0.0f, 0.0f, 1.0f);
    glVertex2f(-0.8f, -0.8f); glVertex2f(0.8f, -0.8f); glVertex2f(0.0f, 0.8f);
    glEnd();
    glEndList();
    glClear(GL_COLOR_BUFFER_BIT);
    glCallList(dl);
    glReadPixels(128, 128, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    bool t3 = near_c(px[0], 0, 20) && near_c(px[1], 0, 20) && near_c(px[2], 255, 20);
    printf("Test3(GL-DisplayList): rgb=(%u,%u,%u) %s\n", px[0], px[1], px[2], t3 ? "PASS" : "FAIL");
    if (t3) ++pass;
    glDeleteLists(dl, 1);

    /* Test 4: VBO (GL_ARB_vertex_buffer_object) */
    PFN_glGenBuffersARB pGen = (PFN_glGenBuffersARB)wglGetProcAddress("glGenBuffersARB");
    PFN_glBindBufferARB pBind = (PFN_glBindBufferARB)wglGetProcAddress("glBindBufferARB");
    PFN_glBufferDataARB pData = (PFN_glBufferDataARB)wglGetProcAddress("glBufferDataARB");
    PFN_glDeleteBuffersARB pDel = (PFN_glDeleteBuffersARB)wglGetProcAddress("glDeleteBuffersARB");
    bool t4 = false;
    if (pGen && pBind && pData && pDel) {
        float tri[] = { -0.8f, -0.8f, 0.0f,  0.8f, -0.8f, 0.0f,  0.0f, 0.8f, 0.0f };
        GLuint vbo = 0;
        pGen(1, &vbo);
        pBind(GL_ARRAY_BUFFER_ARB, vbo);
        pData(GL_ARRAY_BUFFER_ARB, sizeof(tri), tri, GL_STATIC_DRAW_ARB);
        glClear(GL_COLOR_BUFFER_BIT);
        glColor3f(1.0f, 1.0f, 0.0f);
        glEnableClientState(GL_VERTEX_ARRAY);
        glVertexPointer(3, GL_FLOAT, 0, NULL);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glDisableClientState(GL_VERTEX_ARRAY);
        pBind(GL_ARRAY_BUFFER_ARB, 0);
        pDel(1, &vbo);
        glReadPixels(128, 128, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        t4 = near_c(px[0], 255, 20) && near_c(px[1], 255, 20) && near_c(px[2], 0, 20);
    }
    printf("Test4(GL-VBO-ARB): rgb=(%u,%u,%u) %s\n", px[0], px[1], px[2], t4 ? "PASS" : "FAIL");
    if (t4) ++pass;

    /* Test 5: PFD enumeration terminates, array queries fill all elements,
     * additional WGL contexts can be created while one is current. */
    bool t5 = true;
    {
        PIXELFORMATDESCRIPTOR epfd;
        int n = 0;
        for (int i = 1; i <= 255; ++i) {
            if (DescribePixelFormat(hdc, i, sizeof(epfd), &epfd) == 0) break;
            ++n;
        }
        if (n < 1 || n >= 255) t5 = false;
        GLint iv[4] = { -1, -1, -1, -1 };
        glGetIntegerv(GL_SCISSOR_BOX, iv);
        if (iv[0] != 0 || iv[1] != 0 || iv[2] != 256 || iv[3] != 256) t5 = false;
        GLdouble dv[16];
        memset(dv, 0xCC, sizeof(dv));
        glGetDoublev(GL_MODELVIEW_MATRIX, dv);
        if (dv[0] != 1.0 || dv[5] != 1.0 || dv[10] != 1.0 || dv[15] != 1.0) t5 = false;
        HGLRC rc2 = wglCreateContext(hdc);
        if (!rc2) {
            t5 = false;
        } else {
            if (!wglMakeCurrent(hdc, rc2)) t5 = false;
            if (wglGetCurrentContext() != rc2) t5 = false;
            if (!wglMakeCurrent(hdc, rc)) t5 = false;
            if (!wglDeleteContext(rc2)) t5 = false;
        }
        typedef const char *(APIENTRY *PFN_wglGetExtensionsStringARB)(HDC);
        PFN_wglGetExtensionsStringARB pExt =
            (PFN_wglGetExtensionsStringARB)wglGetProcAddress("wglGetExtensionsStringARB");
        if (!pExt || !pExt(hdc) || !strstr(pExt(hdc), "WGL_ARB_extensions_string")) t5 = false;
    }
    printf("Test5(GL-Queries+PFD+MultiCtx): %s\n", t5 ? "PASS" : "FAIL");
    if (t5) ++pass;

    /* Test 6: use a known explicit mip chain. 64px texture repeated 16x
     * over a 128px quad -> LOD3 under nearest mipmapping. */
    glViewport(0,0,256,256);glMatrixMode(GL_PROJECTION);glLoadIdentity();glOrtho(-1,1,-1,1,-1,1);glMatrixMode(GL_MODELVIEW);glLoadIdentity();
    glDisable(GL_DEPTH_TEST);glDisable(GL_LIGHTING);glDisable(GL_BLEND);glDisable(GL_ALPHA_TEST);glDisable(GL_CULL_FACE);
    glGenTextures(1,&tid);glBindTexture(GL_TEXTURE_2D,tid);glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_REPEAT);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST_MIPMAP_NEAREST);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    BYTE mip[64*64*4];const BYTE colors[7][4]={{255,0,0,255},{0,255,0,255},{0,0,255,255},{255,255,0,255},{255,0,255,255},{0,255,255,255},{255,255,255,255}};
    for(int level=0;level<7;++level){int w=64>>level;for(int i=0;i<w*w;i++)memcpy(mip+i*4,colors[level],4);glTexImage2D(GL_TEXTURE_2D,level,GL_RGBA,w,w,0,GL_RGBA,GL_UNSIGNED_BYTE,mip);}
    glEnable(GL_TEXTURE_2D);glColor3f(1,1,1);glClearColor(0,0,0,1);glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_QUADS);glTexCoord2f(0,0);glVertex2f(-.5f,-.5f);glTexCoord2f(16,0);glVertex2f(.5f,-.5f);glTexCoord2f(16,16);glVertex2f(.5f,.5f);glTexCoord2f(0,16);glVertex2f(-.5f,.5f);glEnd();glReadPixels(128,128,1,1,GL_RGBA,GL_UNSIGNED_BYTE,px);
    bool t6=near_c(px[0],255,16)&&near_c(px[1],255,16)&&near_c(px[2],0,16);
    printf("Test6(GL-ExplicitMipLOD3): rgb=(%u,%u,%u) expected yellow %s\n",px[0],px[1],px[2],t6?"PASS":"FAIL");if(t6)++pass;
    /* Test 7: modify mip3; all other levels remain unchanged. */
    for(int i=0;i<8*8;i++)memcpy(mip+i*4,colors[5],4);glTexSubImage2D(GL_TEXTURE_2D,3,0,0,8,8,GL_RGBA,GL_UNSIGNED_BYTE,mip);
    glClear(GL_COLOR_BUFFER_BIT);glBegin(GL_QUADS);glTexCoord2f(0,0);glVertex2f(-.5f,-.5f);glTexCoord2f(16,0);glVertex2f(.5f,-.5f);glTexCoord2f(16,16);glVertex2f(.5f,.5f);glTexCoord2f(0,16);glVertex2f(-.5f,.5f);glEnd();glReadPixels(128,128,1,1,GL_RGBA,GL_UNSIGNED_BYTE,px);
    bool t7=near_c(px[0],0,16)&&near_c(px[1],255,16)&&near_c(px[2],255,16);
    printf("Test7(GL-MipSubImageLOD3): rgb=(%u,%u,%u) expected cyan %s\n",px[0],px[1],px[2],t7?"PASS":"FAIL");if(t7)++pass;
    /* A nonzero-offset 2x2 partial update must preserve the other 60
     * texels in a repeated 8x8 MIP tile. */
    for(int i=0;i<4;i++)memcpy(mip+i*4,colors[4],4);glTexSubImage2D(GL_TEXTURE_2D,3,2,3,2,2,GL_RGBA,GL_UNSIGNED_BYTE,mip);
    glClear(GL_COLOR_BUFFER_BIT);glBegin(GL_QUADS);glTexCoord2f(0,0);glVertex2f(-.5f,-.5f);glTexCoord2f(16,0);glVertex2f(.5f,-.5f);glTexCoord2f(16,16);glVertex2f(.5f,.5f);glTexCoord2f(0,16);glVertex2f(-.5f,.5f);glEnd();
    BYTE tile[8*8*4];memset(tile,0,sizeof(tile));glReadPixels(80,80,8,8,GL_RGBA,GL_UNSIGNED_BYTE,tile);
    int updated=0,retained=0;for(int i=0;i<64;i++){BYTE *p=tile+i*4;if(near_c(p[0],255,16)&&near_c(p[1],0,16)&&near_c(p[2],255,16))updated++;if(near_c(p[0],0,16)&&near_c(p[1],255,16)&&near_c(p[2],255,16))retained++;}
    bool partialOK=updated==4&&retained==60;printf("Test7b(GL-PartialMipSubImage): changed=%d retained=%d %s\n",updated,retained,partialOK?"PASS":"FAIL");if(partialOK)++pass;
    glDeleteTextures(1,&tid);glGenTextures(1,&tid);glBindTexture(GL_TEXTURE_2D,tid);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    /* Test 8: draws before texture update must sample old pixels, not
     * accidentally use the newer pixels when the triangle batch flushes. */
    for(int i=0;i<4;i++)memcpy(mip+i*4,colors[0],4);glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,mip);glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_QUADS);glTexCoord2f(.5f,.5f);glVertex2f(-.9f,-.6f);glVertex2f(-.1f,-.6f);glVertex2f(-.1f,.6f);glVertex2f(-.9f,.6f);glEnd();
    for(int i=0;i<4;i++)memcpy(mip+i*4,colors[1],4);glTexSubImage2D(GL_TEXTURE_2D,0,0,0,2,2,GL_RGBA,GL_UNSIGNED_BYTE,mip);
    glBegin(GL_QUADS);glTexCoord2f(.5f,.5f);glVertex2f(.1f,-.6f);glVertex2f(.9f,-.6f);glVertex2f(.9f,.6f);glVertex2f(.1f,.6f);glEnd();
    BYTE pleft[4],pright[4];glReadPixels(64,128,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pleft);glReadPixels(192,128,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pright);
    bool t8=near_c(pleft[0],255,16)&&near_c(pleft[1],0,16)&&near_c(pleft[2],0,16)&&near_c(pright[0],0,16)&&near_c(pright[1],255,16)&&near_c(pright[2],0,16);
    printf("Test8(GL-TextureMutationOrder): L=(%u,%u,%u) R=(%u,%u,%u) %s\n",pleft[0],pleft[1],pleft[2],pright[0],pright[1],pright[2],t8?"PASS":"FAIL");if(t8)++pass;
    /* Test 9: invalid subimage offset must report INVALID_VALUE, not
     * underflow a copy length or corrupt the valid texture. */
    (void)glGetError();glTexSubImage2D(GL_TEXTURE_2D,0,3,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,mip);
    GLenum bad=glGetError();glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_QUADS);glTexCoord2f(.5f,.5f);glVertex2f(-.5f,-.5f);glVertex2f(.5f,-.5f);glVertex2f(.5f,.5f);glVertex2f(-.5f,.5f);glEnd();glReadPixels(128,128,1,1,GL_RGBA,GL_UNSIGNED_BYTE,px);
    bool t9=bad==GL_INVALID_VALUE&&near_c(px[0],0,16)&&near_c(px[1],255,16)&&near_c(px[2],0,16);
    printf("Test9(GL-SubImageBounds): error=0x%x rgb=(%u,%u,%u) %s\n",bad,px[0],px[1],px[2],t9?"PASS":"FAIL");if(t9)++pass;
    glDisable(GL_TEXTURE_2D);glDeleteTextures(1,&tid);

    SwapBuffers(hdc);
    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(rc);
    ReleaseDC(hwnd, hdc);
    DestroyWindow(hwnd);
    printf("SUMMARYGL: %d/%d PASS\n", pass, total);
    return (pass == total) ? 0 : 1;
}
