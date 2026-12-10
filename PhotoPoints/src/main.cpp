// PhotoPoints: turn a 2D photo into an editable 3D point cloud (inspired by PAPR, SFU APEX Lab)
// Every pixel becomes a 3D point. Brightness is used as a simple stand-in for depth.
// The points are then "edited" live in the vertex shader (twist / wave), like moving PAPR's control points.
//
// Run: ./build/photopoints photo.jpg
// Keys: 1 = original, 2 = twist edit, 3 = wave edit, UP/DOWN = more/less depth, ESC = quit

#include <glad/glad.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <iostream>
#include <vector>
#include <chrono>
#include <cmath>
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

const int W = 800, H = 600;

// ---------- Vertex shader: place each point in 3D, then apply the live "edit" ----------
const char* vertexShaderSource = R"(
#version 430 core
layout (location = 0) in vec2 aGrid;    // where the pixel was in the photo (-1..1)
layout (location = 1) in vec3 aColor;   // the pixel's color
uniform mat4 view;
uniform mat4 projection;
uniform float depthScale;               // how far bright pixels pop out
uniform int   mode;                     // 1 = original, 2 = twist, 3 = wave
uniform float t;
out vec3 vColor;

void main() {
    // 1. Photo pixel -> 3D point. Brightness acts as depth (a simple stand-in, not real geometry)
    float brightness = dot(aColor, vec3(0.299, 0.587, 0.114));
    vec3 pos = vec3(aGrid.x, aGrid.y, (brightness - 0.5) * depthScale);

    // 2. Edit the points (like dragging PAPR's control points)
    if (mode == 2) {                                   // twist: rotate each row by a different angle
        float angle = 1.2 * sin(t) * pos.y;
        float c = cos(angle), s = sin(angle);
        pos.xz = vec2(c * pos.x - s * pos.z, s * pos.x + c * pos.z);
    } else if (mode == 3) {                            // wave: push points in and out over time
        pos.z += 0.15 * sin(6.0 * pos.x + 3.0 * t);
    }

    gl_Position = projection * view * vec4(pos, 1.0);
    gl_PointSize = 3.0;
    vColor = aColor;
}
)";

const char* fragmentShaderSource = R"(
#version 430 core
in vec3 vColor;
out vec4 FragColor;
void main() { FragColor = vec4(vColor, 1.0); }
)";

unsigned int compileShader(GLenum type, const char* src, const char* name) {
    unsigned int s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL); glCompileShader(s);
    int ok; char log[512]; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { glGetShaderInfoLog(s, 512, NULL, log); std::cout << name << " ERROR:\n" << log << std::endl; }
    return s;
}

int main(int argc, char** argv) {
    const char* photoPath = (argc > 1) ? argv[1] : "photo.jpg";

    // ---- 1. Load the photo and turn every pixel into a point ----
    int iw, ih, ch;
    unsigned char* img = stbi_load(photoPath, &iw, &ih, &ch, 3);
    if (!img) { std::cout << "Could not load " << photoPath << std::endl; return -1; }
    std::cout << "Loaded " << photoPath << " (" << iw << " x " << ih << ")" << std::endl;

    const int GRID = 220;                              // points across the longer side
    int gw = (iw >= ih) ? GRID : GRID * iw / ih;
    int gh = (iw >= ih) ? GRID * ih / iw : GRID;
    float aspect = (float)iw / ih;
    std::vector<float> points;                         // x, y, r, g, b per point
    for (int j = 0; j < gh; j++)
        for (int i = 0; i < gw; i++) {
            int px = i * iw / gw, py = j * ih / gh;
            unsigned char* c = &img[(py * iw + px) * 3];
            float x = ((float)i / (gw - 1) * 2.0f - 1.0f) * (aspect >= 1 ? 1.0f : aspect);
            float y = (1.0f - (float)j / (gh - 1) * 2.0f) * (aspect >= 1 ? 1.0f / aspect : 1.0f);
            points.insert(points.end(), { x, y, c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f });
        }
    stbi_image_free(img);
    int numPoints = (int)points.size() / 5;
    std::cout << "Point cloud: " << numPoints << " points" << std::endl;

    // ---- 2. OpenGL on the NVIDIA card with no window (EGL), same as LiveView ----
    auto queryDevices = (PFNEGLQUERYDEVICESEXTPROC)eglGetProcAddress("eglQueryDevicesEXT");
    auto getPlatformDisplay = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDeviceEXT devices[8]; EGLint numDevices = 0;
    queryDevices(8, devices, &numDevices);
    EGLDisplay dpy = getPlatformDisplay(EGL_PLATFORM_DEVICE_EXT, devices[0], NULL);
    if (!eglInitialize(dpy, NULL, NULL)) { std::cout << "EGL init failed\n"; return -1; }
    eglBindAPI(EGL_OPENGL_API);
    EGLint cfgAttr[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
    EGLConfig cfg; EGLint n; eglChooseConfig(dpy, cfgAttr, &cfg, 1, &n);
    EGLint ctxAttr[] = { EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 3,
                         EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE };
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctxAttr);
    if (ctx == EGL_NO_CONTEXT) { std::cout << "Context failed\n"; return -1; }
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx);
    if (!gladLoadGLLoader((GLADloadproc)eglGetProcAddress)) { std::cout << "GLAD failed\n"; return -1; }
    std::cout << "GPU: " << glGetString(GL_RENDERER) << std::endl;

    // ---- 3. Canvas: a texture + framebuffer (with depth) to draw the points into ----
    unsigned int tex; glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    unsigned int fbo; glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    unsigned int rbo; glGenRenderbuffers(1, &rbo); glBindRenderbuffer(GL_RENDERBUFFER, rbo);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, W, H);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rbo);

    // ---- 4. Shaders + the point cloud on the GPU ----
    unsigned int prog = glCreateProgram();
    glAttachShader(prog, compileShader(GL_VERTEX_SHADER, vertexShaderSource, "VERTEX"));
    glAttachShader(prog, compileShader(GL_FRAGMENT_SHADER, fragmentShaderSource, "FRAGMENT"));
    glLinkProgram(prog);

    unsigned int VAO, VBO;
    glGenVertexArrays(1, &VAO); glBindVertexArray(VAO);
    glGenBuffers(1, &VBO); glBindBuffer(GL_ARRAY_BUFFER, VBO);
    glBufferData(GL_ARRAY_BUFFER, points.size() * sizeof(float), points.data(), GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void*)0);                   // grid position
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void*)(2 * sizeof(float))); // color
    glEnableVertexAttribArray(1);
    glEnable(GL_PROGRAM_POINT_SIZE);
    glEnable(GL_DEPTH_TEST);

    int mode = 2;
    float depthScale = 0.6f;
    std::vector<unsigned char> rgba(W * H * 4), bgrx(W * H * 4);

    // Draws one frame into the texture and copies it to the CPU
    auto renderFrame = [&](float t) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, W, H);
        glClearColor(0.08f, 0.08f, 0.1f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glUseProgram(prog);
        // Orbit camera: circles the point cloud so you can see it is 3D
        glm::vec3 eye(2.6f * sin(0.4f * t), 0.4f, 2.6f * cos(0.4f * t));
        glm::mat4 view = glm::lookAt(eye, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        glm::mat4 projection = glm::perspective(glm::radians(45.0f), (float)W / H, 0.1f, 100.0f);
        glUniformMatrix4fv(glGetUniformLocation(prog, "view"), 1, GL_FALSE, glm::value_ptr(view));
        glUniformMatrix4fv(glGetUniformLocation(prog, "projection"), 1, GL_FALSE, glm::value_ptr(projection));
        glUniform1f(glGetUniformLocation(prog, "depthScale"), depthScale);
        glUniform1i(glGetUniformLocation(prog, "mode"), mode);
        glUniform1f(glGetUniformLocation(prog, "t"), t);
        glBindVertexArray(VAO);
        glDrawArrays(GL_POINTS, 0, numPoints);
        glBindTexture(GL_TEXTURE_2D, tex);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    };

    // ---- 5. Show it: live X11 window (ssh -Y), or save a PNG if there is no display ----
    Display* x = XOpenDisplay(NULL);
    if (!x) {
        renderFrame(1.5f);
        stbi_flip_vertically_on_write(1);
        stbi_write_png("photopoints.png", W, H, 4, rgba.data(), W * 4);
        std::cout << "No display: saved photopoints.png" << std::endl;
        return 0;
    }
    Window win = XCreateSimpleWindow(x, DefaultRootWindow(x), 0, 0, W, H, 0, 0, 0);
    XStoreName(x, win, "PhotoPoints: 2D photo -> editable 3D points  (1/2/3 = edit, UP/DOWN = depth)");
    XSelectInput(x, win, KeyPressMask);
    Atom closeMsg = XInternAtom(x, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(x, win, &closeMsg, 1);
    XMapWindow(x, win);
    GC gc = DefaultGC(x, DefaultScreen(x));
    XImage* image = XCreateImage(x, DefaultVisual(x, DefaultScreen(x)), 24, ZPixmap, 0,
                                 (char*)bgrx.data(), W, H, 32, 0);

    auto start = std::chrono::steady_clock::now();
    bool running = true;
    while (running) {
        while (XPending(x)) {
            XEvent e; XNextEvent(x, &e);
            if (e.type == KeyPress) {
                KeySym k = XLookupKeysym(&e.xkey, 0);
                if (k == XK_Escape) running = false;
                if (k == XK_1) mode = 1;
                if (k == XK_2) mode = 2;
                if (k == XK_3) mode = 3;
                if (k == XK_Up)   depthScale += 0.1f;
                if (k == XK_Down) depthScale = std::max(0.0f, depthScale - 0.1f);
            }
            if (e.type == ClientMessage && (Atom)e.xclient.data.l[0] == closeMsg) running = false;
        }
        float t = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
        renderFrame(t);
        for (int y = 0; y < H; y++)                    // flip rows + RGBA -> BGRX for X11
            for (int i = 0; i < W; i++) {
                unsigned char* s = &rgba[((H - 1 - y) * W + i) * 4];
                unsigned char* d = &bgrx[(y * W + i) * 4];
                d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = 0;
            }
        XPutImage(x, win, gc, image, 0, 0, 0, 0, W, H);
        XFlush(x);
    }
    image->data = NULL; XDestroyImage(image);
    XCloseDisplay(x);
}
