// SPDX-License-Identifier: MIT
// Exercise the installed system ICD in two processes while native D3D9 runs.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <gl/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void EventName(char *out, size_t count, unsigned long owner, int worker, const char *part)
{
    sprintf_s(out, count, "VagGlCoexist.%lu.%d.%s", owner, worker, part);
}

static HANDLE WorkerEvent(unsigned long owner, int worker, const char *part, bool create)
{
    char name[96];
    EventName(name, sizeof(name), owner, worker, part);
    return create ? CreateEventA(NULL, TRUE, FALSE, name) :
        OpenEventA(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, name);
}

static bool HasInstalledIcd()
{
    char loaded[MAX_PATH], installed[MAX_PATH];
    HMODULE dll = GetModuleHandleA("vaggl.dll");
    UINT n = GetSystemDirectoryA(installed, MAX_PATH);
    DWORD m = dll ? GetModuleFileNameA(dll, loaded, MAX_PATH) : 0;
    if (!n || n >= MAX_PATH - sizeof("\\vaggl.dll") || !m || m >= MAX_PATH)
        return false;
    memcpy(installed + n, "\\vaggl.dll", sizeof("\\vaggl.dll"));
    return _stricmp(installed, loaded) == 0;
}

static bool Render(int worker, unsigned frame)
{
    float color[3] = {0.0f, 0.0f, 0.0f};
    unsigned channel = (unsigned)worker;
    unsigned other = (channel + 1) % 3;
    unsigned char px[4] = {0, 0, 0, 0};
    color[channel] = 1;
    color[other] = (frame & 1) ? 1.0f : 0.0f;
    glClearColor(color[0], color[1], color[2], 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glReadPixels(64, 64, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    return glGetError() == GL_NO_ERROR &&
           px[0] == (color[0] ? 255 : 0) &&
           px[1] == (color[1] ? 255 : 0) &&
           px[2] == (color[2] ? 255 : 0);
}

static int RunWorker(unsigned long owner, int worker)
{
    HANDLE ready = WorkerEvent(owner, worker, "ready", false);
    HANDLE stop = WorkerEvent(owner, worker, "stop", false);
    HWND window = NULL;
    HDC dc = NULL;
    HGLRC ctx = NULL;
    WNDCLASSA wc;
    PIXELFORMATDESCRIPTOR pfd;
    unsigned frame = 0;
    int result = 1;
    const char *renderer;
    int format;

    if (worker < 0 || worker > 1 || !ready || !stop) goto done;
    memset(&wc, 0, sizeof(wc));
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "VagGlCoexistWindow";
    if (!RegisterClassA(&wc)) goto done;
    window = CreateWindowA(wc.lpszClassName, "XP Neptune ICD", WS_POPUP | WS_VISIBLE,
                           80 + 180 * worker, 120, 128, 128, NULL, NULL, wc.hInstance, NULL);
    if (!window || !(dc = GetDC(window))) goto done;

    memset(&pfd, 0, sizeof(pfd));
    pfd.nSize = sizeof(pfd); pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA; pfd.cColorBits = 32; pfd.cDepthBits = 24;
    format = ChoosePixelFormat(dc, &pfd);
    if (!format || !SetPixelFormat(dc, format, &pfd)) goto done;
    ctx = wglCreateContext(dc);
    if (!ctx || !wglMakeCurrent(dc, ctx) || !HasInstalledIcd()) goto done;
    renderer = (const char *)glGetString(GL_RENDERER);
    if (!renderer || !strstr(renderer, "Neptune")) goto done;
    glViewport(0, 0, 128, 128);
    if (!Render(worker, frame++) || !SwapBuffers(dc)) goto done;
    SetEvent(ready);

    /* Read/flip distinct patterns throughout the other client's lifecycle. */
    for (;;) {
        DWORD wait = WaitForSingleObject(stop, 50);
        if (wait == WAIT_OBJECT_0) break;
        if (wait != WAIT_TIMEOUT || !Render(worker, frame++) || !SwapBuffers(dc)) goto done;
        MSG m;
        while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&m);
    }
    if (frame >= 2 && Render(worker, frame) && SwapBuffers(dc)) result = 0;
done:
    printf("ICD worker %d: %u exact render(s), %s\n", worker, frame, result ? "FAIL" : "PASS");
    if (ctx) {
        wglMakeCurrent(NULL, NULL);
        wglDeleteContext(ctx);
    }
    if (dc) ReleaseDC(window, dc);
    if (window) DestroyWindow(window);
    if (ready) CloseHandle(ready);
    if (stop) CloseHandle(stop);
    return result;
}

static bool Start(const char *path, char *command, PROCESS_INFORMATION *pi)
{
    STARTUPINFOA si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    return CreateProcessA(path, command, NULL, NULL, FALSE, 0, NULL, NULL, &si, pi) != FALSE;
}

static bool Finish(PROCESS_INFORMATION *pi, DWORD timeout)
{
    DWORD exitCode = 1;
    if (!pi->hProcess) return false;
    if (WaitForSingleObject(pi->hProcess, timeout) != WAIT_OBJECT_0) {
        TerminateProcess(pi->hProcess, 1);
        WaitForSingleObject(pi->hProcess, 5000);
    }
    GetExitCodeProcess(pi->hProcess, &exitCode);
    CloseHandle(pi->hThread);
    CloseHandle(pi->hProcess);
    memset(pi, 0, sizeof(*pi));
    return exitCode == 0;
}

int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "--worker"))
        return RunWorker(strtoul(argv[2], NULL, 10), atoi(argv[3]));
    if (argc != 2) {
        fprintf(stderr, "usage: glcoexist.exe C:\\path\\to\\native-d3d9-probe.exe\n");
        return 2;
    }

    PROCESS_INFORMATION gl[2] = {}, dx = {};
    HANDLE ready[2] = {NULL, NULL}, stop[2] = {NULL, NULL};
    char image[MAX_PATH], command[MAX_PATH + 96];
    DWORD n = GetModuleFileNameA(NULL, image, MAX_PATH);
    unsigned long owner = GetCurrentProcessId();
    int i, result = 1;
    if (!n || n >= MAX_PATH) goto done;
    for (i = 0; i < 2; ++i) {
        ready[i] = WorkerEvent(owner, i, "ready", true);
        stop[i] = WorkerEvent(owner, i, "stop", true);
        if (!ready[i] || !stop[i]) goto done;
        if (sprintf_s(command, sizeof(command), "\"%s\" --worker %lu %d", image, owner, i) < 0 ||
            !Start(image, command, &gl[i])) goto done;
    }
    if (WaitForMultipleObjects(2, ready, TRUE, 20000) != WAIT_OBJECT_0) goto done;
    /* Both hardware contexts are alive before launching native system D3D9. */
    if (strlen(argv[1]) >= MAX_PATH ||
        sprintf_s(command, sizeof(command), "\"%s\"", argv[1]) < 0 ||
        !Start(argv[1], command, &dx) || !Finish(&dx, 120000)) goto done;
    SetEvent(stop[0]);
    if (!Finish(&gl[0], 10000)) goto done;
    /* The other client's context must survive teardown of the first. */
    Sleep(300);
    SetEvent(stop[1]);
    if (!Finish(&gl[1], 10000)) goto done;
    result = 0;

done:
    if (dx.hProcess) Finish(&dx, 1000);
    for (i = 0; i < 2; ++i) {
        if (stop[i]) SetEvent(stop[i]);
        if (gl[i].hProcess) Finish(&gl[i], 5000);
        if (ready[i]) CloseHandle(ready[i]);
        if (stop[i]) CloseHandle(stop[i]);
    }
    printf("Two installed ICD processes + native D3D9 and independent cleanup: %s\n",
           result ? "FAIL" : "PASS");
    return result;
}
