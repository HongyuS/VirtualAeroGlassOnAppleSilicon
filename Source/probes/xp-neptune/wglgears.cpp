// SPDX-License-Identifier: MIT
// Classic rotating 3D gears (glxgears port to Win32/WGL) for XP Neptune OpenGL 1.1-1.5 verification.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <gl/gl.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef BOOL (WINAPI *PFN_wglSwapBuffers)(HDC);

static GLuint g_gear1 = 0, g_gear2 = 0, g_gear3 = 0;
static GLfloat g_angle = 0.0f;
static GLfloat g_viewRotX = 20.0f, g_viewRotY = 30.0f, g_viewRotZ = 0.0f;
static bool g_running = true;

static void build_gear(GLfloat inner_radius, GLfloat outer_radius, GLfloat width,
                       GLint teeth, GLfloat tooth_depth) {
    GLfloat r0 = inner_radius;
    GLfloat r1 = outer_radius - tooth_depth / 2.0f;
    GLfloat r2 = outer_radius + tooth_depth / 2.0f;
    GLfloat da = (GLfloat)(2.0 * M_PI / teeth / 4.0);
    GLint i;

    glShadeModel(GL_FLAT);
    glNormal3f(0.0f, 0.0f, 1.0f);

    /* front face */
    glBegin(GL_QUAD_STRIP);
    for (i = 0; i <= teeth; i++) {
        GLfloat a = (GLfloat)(i * 2.0 * M_PI / teeth);
        glVertex3f(r0 * (GLfloat)cos(a), r0 * (GLfloat)sin(a), width * 0.5f);
        glVertex3f(r1 * (GLfloat)cos(a), r1 * (GLfloat)sin(a), width * 0.5f);
        if (i < teeth) {
            glVertex3f(r0 * (GLfloat)cos(a), r0 * (GLfloat)sin(a), width * 0.5f);
            glVertex3f(r1 * (GLfloat)cos(a + 3 * da), r1 * (GLfloat)sin(a + 3 * da), width * 0.5f);
        }
    }
    glEnd();

    /* front sides of teeth */
    glBegin(GL_QUADS);
    for (i = 0; i < teeth; i++) {
        GLfloat a = (GLfloat)(i * 2.0 * M_PI / teeth);
        glVertex3f(r1 * (GLfloat)cos(a), r1 * (GLfloat)sin(a), width * 0.5f);
        glVertex3f(r2 * (GLfloat)cos(a + da), r2 * (GLfloat)sin(a + da), width * 0.5f);
        glVertex3f(r2 * (GLfloat)cos(a + 2 * da), r2 * (GLfloat)sin(a + 2 * da), width * 0.5f);
        glVertex3f(r1 * (GLfloat)cos(a + 3 * da), r1 * (GLfloat)sin(a + 3 * da), width * 0.5f);
    }
    glEnd();

    glNormal3f(0.0f, 0.0f, -1.0f);

    /* back face */
    glBegin(GL_QUAD_STRIP);
    for (i = 0; i <= teeth; i++) {
        GLfloat a = (GLfloat)(i * 2.0 * M_PI / teeth);
        glVertex3f(r1 * (GLfloat)cos(a), r1 * (GLfloat)sin(a), -width * 0.5f);
        glVertex3f(r0 * (GLfloat)cos(a), r0 * (GLfloat)sin(a), -width * 0.5f);
        if (i < teeth) {
            glVertex3f(r1 * (GLfloat)cos(a + 3 * da), r1 * (GLfloat)sin(a + 3 * da), -width * 0.5f);
            glVertex3f(r0 * (GLfloat)cos(a), r0 * (GLfloat)sin(a), -width * 0.5f);
        }
    }
    glEnd();

    /* back sides of teeth */
    glBegin(GL_QUADS);
    for (i = 0; i < teeth; i++) {
        GLfloat a = (GLfloat)(i * 2.0 * M_PI / teeth);
        glVertex3f(r1 * (GLfloat)cos(a + 3 * da), r1 * (GLfloat)sin(a + 3 * da), -width * 0.5f);
        glVertex3f(r2 * (GLfloat)cos(a + 2 * da), r2 * (GLfloat)sin(a + 2 * da), -width * 0.5f);
        glVertex3f(r2 * (GLfloat)cos(a + da), r2 * (GLfloat)sin(a + da), -width * 0.5f);
        glVertex3f(r1 * (GLfloat)cos(a), r1 * (GLfloat)sin(a), -width * 0.5f);
    }
    glEnd();

    /* outward faces of teeth */
    glBegin(GL_QUAD_STRIP);
    for (i = 0; i < teeth; i++) {
        GLfloat a = (GLfloat)(i * 2.0 * M_PI / teeth);
        glVertex3f(r1 * (GLfloat)cos(a), r1 * (GLfloat)sin(a), width * 0.5f);
        glVertex3f(r1 * (GLfloat)cos(a), r1 * (GLfloat)sin(a), -width * 0.5f);
        GLfloat u = r2 * (GLfloat)cos(a + da) - r1 * (GLfloat)cos(a);
        GLfloat v = r2 * (GLfloat)sin(a + da) - r1 * (GLfloat)sin(a);
        GLfloat len = (GLfloat)sqrt(u * u + v * v);
        if (len > 0.0f) { u /= len; v /= len; }
        glNormal3f(v, -u, 0.0f);
        glVertex3f(r2 * (GLfloat)cos(a + da), r2 * (GLfloat)sin(a + da), width * 0.5f);
        glVertex3f(r2 * (GLfloat)cos(a + da), r2 * (GLfloat)sin(a + da), -width * 0.5f);
        glNormal3f((GLfloat)cos(a), (GLfloat)sin(a), 0.0f);
        glVertex3f(r2 * (GLfloat)cos(a + 2 * da), r2 * (GLfloat)sin(a + 2 * da), width * 0.5f);
        glVertex3f(r2 * (GLfloat)cos(a + 2 * da), r2 * (GLfloat)sin(a + 2 * da), -width * 0.5f);
        u = r1 * (GLfloat)cos(a + 3 * da) - r2 * (GLfloat)cos(a + 2 * da);
        v = r1 * (GLfloat)sin(a + 3 * da) - r2 * (GLfloat)sin(a + 2 * da);
        glNormal3f(v, -u, 0.0f);
        glVertex3f(r1 * (GLfloat)cos(a + 3 * da), r1 * (GLfloat)sin(a + 3 * da), width * 0.5f);
        glVertex3f(r1 * (GLfloat)cos(a + 3 * da), r1 * (GLfloat)sin(a + 3 * da), -width * 0.5f);
        glNormal3f((GLfloat)cos(a), (GLfloat)sin(a), 0.0f);
    }
    glVertex3f(r1 * (GLfloat)cos(0.0f), r1 * (GLfloat)sin(0.0f), width * 0.5f);
    glVertex3f(r1 * (GLfloat)cos(0.0f), r1 * (GLfloat)sin(0.0f), -width * 0.5f);
    glEnd();

    glShadeModel(GL_SMOOTH);

    /* inside radius cylinder */
    glBegin(GL_QUAD_STRIP);
    for (i = 0; i <= teeth; i++) {
        GLfloat a = (GLfloat)(i * 2.0 * M_PI / teeth);
        glNormal3f(-(GLfloat)cos(a), -(GLfloat)sin(a), 0.0f);
        glVertex3f(r0 * (GLfloat)cos(a), r0 * (GLfloat)sin(a), -width * 0.5f);
        glVertex3f(r0 * (GLfloat)cos(a), r0 * (GLfloat)sin(a), width * 0.5f);
    }
    glEnd();
}

static void init_gears() {
    static const GLfloat pos[4]   = { 5.0f, 5.0f, 10.0f, 0.0f };
    static const GLfloat red[4]   = { 0.8f, 0.1f, 0.0f, 1.0f };
    static const GLfloat green[4] = { 0.0f, 0.8f, 0.2f, 1.0f };
    static const GLfloat blue[4]  = { 0.2f, 0.2f, 1.0f, 1.0f };

    glLightfv(GL_LIGHT0, GL_POSITION, pos);
    glEnable(GL_CULL_FACE);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_NORMALIZE);

    g_gear1 = glGenLists(1);
    glNewList(g_gear1, GL_COMPILE);
    glMaterialfv(GL_FRONT, GL_AMBIENT_AND_DIFFUSE, red);
    build_gear(1.0f, 4.0f, 1.0f, 20, 0.7f);
    glEndList();

    g_gear2 = glGenLists(1);
    glNewList(g_gear2, GL_COMPILE);
    glMaterialfv(GL_FRONT, GL_AMBIENT_AND_DIFFUSE, green);
    build_gear(0.5f, 2.0f, 2.0f, 10, 0.7f);
    glEndList();

    g_gear3 = glGenLists(1);
    glNewList(g_gear3, GL_COMPILE);
    glMaterialfv(GL_FRONT, GL_AMBIENT_AND_DIFFUSE, blue);
    build_gear(1.3f, 2.0f, 0.5f, 10, 0.7f);
    glEndList();
}

static void reshape(int width, int height) {
    GLfloat h = (height > 0) ? ((GLfloat)height / (GLfloat)width) : 1.0f;
    glViewport(0, 0, width, height);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-1.0, 1.0, -h, h, 5.0, 60.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0.0f, 0.0f, -40.0f);
}

static void draw_frame() {
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    glPushMatrix();
    glRotatef(g_viewRotX, 1.0f, 0.0f, 0.0f);
    glRotatef(g_viewRotY, 0.0f, 1.0f, 0.0f);
    glRotatef(g_viewRotZ, 0.0f, 0.0f, 1.0f);

    glPushMatrix();
    glTranslatef(-3.0f, -2.0f, 0.0f);
    glRotatef(g_angle, 0.0f, 0.0f, 1.0f);
    glCallList(g_gear1);
    glPopMatrix();

    glPushMatrix();
    glTranslatef(3.1f, -2.0f, 0.0f);
    glRotatef(-2.0f * g_angle - 9.0f, 0.0f, 0.0f, 1.0f);
    glCallList(g_gear2);
    glPopMatrix();

    glPushMatrix();
    glTranslatef(-3.1f, 4.2f, 0.0f);
    glRotatef(-2.0f * g_angle - 25.0f, 0.0f, 0.0f, 1.0f);
    glCallList(g_gear3);
    glPopMatrix();

    glPopMatrix();
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CLOSE:
    case WM_DESTROY:
        g_running = false;
        PostQuitMessage(0);
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { g_running = false; PostQuitMessage(0); return 0; }
        if (wp == VK_LEFT)  g_viewRotY += 5.0f;
        if (wp == VK_RIGHT) g_viewRotY -= 5.0f;
        if (wp == VK_UP)    g_viewRotX += 5.0f;
        if (wp == VK_DOWN)  g_viewRotX -= 5.0f;
        return 0;
    default:
        return DefWindowProcA(hwnd, msg, wp, lp);
    }
}

int main() {
    HMODULE hGL = LoadLibraryA("opengl32.dll");
    if (!hGL) { printf("FAIL: LoadLibrary(opengl32.dll)\n"); return 1; }
    PFN_wglSwapBuffers pSwap = (PFN_wglSwapBuffers)GetProcAddress(hGL, "wglSwapBuffers");
    char modPath[MAX_PATH] = { 0 };
    GetModuleFileNameA(hGL, modPath, MAX_PATH);
    printf("wglgears using: %s\n", modPath);

    const int W = 640, H = 480;
    WNDCLASSA wc; memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.lpszClassName = "XpWglGearsWnd";
    RegisterClassA(&wc);

    RECT wr = { 0, 0, W, H };
    AdjustWindowRect(&wr, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowA("XpWglGearsWnd", "wglgears (XP Neptune OpenGL 1.5)",
                              WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                              CW_USEDEFAULT, CW_USEDEFAULT,
                              wr.right - wr.left, wr.bottom - wr.top,
                              NULL, NULL, wc.hInstance, NULL);
    HDC hdc = GetDC(hwnd);

    PIXELFORMATDESCRIPTOR pfd; memset(&pfd, 0, sizeof(pfd));
    pfd.nSize = sizeof(pfd); pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA; pfd.cColorBits = 32; pfd.cDepthBits = 24;
    int pf = ChoosePixelFormat(hdc, &pfd);
    SetPixelFormat(hdc, pf, &pfd);
    HGLRC rc = wglCreateContext(hdc);
    if (!rc || !wglMakeCurrent(hdc, rc)) { printf("FAIL: wglCreateContext/MakeCurrent\n"); return 1; }

    printf("GL_VENDOR:   %s\nGL_RENDERER: %s\nGL_VERSION:  %s\n",
           glGetString(GL_VENDOR), glGetString(GL_RENDERER), glGetString(GL_VERSION));
    printf("Arrow keys rotate, ESC or close window to exit.\n");

    init_gears();
    reshape(W, H);

    LARGE_INTEGER qpcFreq, qpc0, qpc1, qpc2;
    QueryPerformanceFrequency(&qpcFreq);
    double drawAccumMs = 0.0, swapAccumMs = 0.0;
    DWORD t0 = GetTickCount();
    DWORD tLast = t0;
    int frames = 0;
    MSG msg;
    while (g_running) {
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { g_running = false; break; }
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        if (!g_running) break;

        DWORD now = GetTickCount();
        float dt = (float)(now - tLast) * 0.001f;
        tLast = now;
        g_angle += 70.0f * dt;

        QueryPerformanceCounter(&qpc0);
        draw_frame();
        QueryPerformanceCounter(&qpc1);
        if (pSwap) pSwap(hdc);
        else SwapBuffers(hdc);
        QueryPerformanceCounter(&qpc2);
        drawAccumMs += (double)(qpc1.QuadPart - qpc0.QuadPart) * 1000.0 / (double)qpcFreq.QuadPart;
        swapAccumMs += (double)(qpc2.QuadPart - qpc1.QuadPart) * 1000.0 / (double)qpcFreq.QuadPart;
        ++frames;

        if (now - t0 >= 5000) {
            double secs = (double)(now - t0) / 1000.0;
            double fps = (double)frames / secs;
            double avgDraw = frames ? (drawAccumMs / frames) : 0.0;
            double avgSwap = frames ? (swapAccumMs / frames) : 0.0;
            char title[128];
            sprintf(title, "wglgears (XP Neptune OpenGL 1.5) - %.1f FPS", fps);
            SetWindowTextA(hwnd, title);
            printf("%d frames in %.2f s = %.2f FPS (draw=%.2f ms, swap=%.2f ms)\n",
                   frames, secs, fps, avgDraw, avgSwap);
            fflush(stdout);
            t0 = now;
            frames = 0;
            drawAccumMs = 0.0;
            swapAccumMs = 0.0;
        }
    }

    glDeleteLists(g_gear1, 1);
    glDeleteLists(g_gear2, 1);
    glDeleteLists(g_gear3, 1);
    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(rc);
    ReleaseDC(hwnd, hdc);
    DestroyWindow(hwnd);
    return 0;
}
