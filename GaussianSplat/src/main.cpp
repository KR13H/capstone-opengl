#include <glad/glad.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <iostream>
#include <vector>
#include <fstream>
#include <filesystem>
#include <chrono>
#include <string>
#include <algorithm>
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

const int PW = 450, PH = 600;          // one panel (bigger window this time)
const int W = PW * 3, H = PH;          // three panels side by side

// ---------- 1. Splat vertex shader: runs 4 times per blob (the 4 corners of its square) ----------
const char* splatVS = R"(
#version 430 core
layout (std430, binding = 2) readonly buffer Splats { float s[]; };  // 8 numbers per blob
uniform float blobScale;           // Up/Down keys
out vec2 local;                    // where this corner is, measured in "blob sizes"
out vec3 color;

void main() {
    int b = gl_InstanceID * 8;                       // which blob am I?
    vec2  pos   = vec2(s[b + 0], s[b + 1]);          // centre (0..1, y goes down)
    vec2  size  = vec2(s[b + 2], s[b + 3]) * blobScale;
    float angle = s[b + 4];
    color       = vec3(s[b + 5], s[b + 6], s[b + 7]);

    // corner of a square that reaches 3 sizes out from the centre: (-3,-3) .. (3,3)
    vec2 corner = vec2(gl_VertexID & 1, gl_VertexID >> 1) * 6.0 - 3.0;
    local = corner;

    // stretch the corner by the blob's size, then rotate it by the blob's angle
    vec2 stretched = corner * size;
    float c = cos(angle), sn = sin(angle);
    vec2 offset = vec2(c * stretched.x - sn * stretched.y,
                       sn * stretched.x + c * stretched.y);
    vec2 p = pos + offset;

    gl_Position = vec4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);   // 0..1 -> screen (-1..1)
}
)";

// ---------- 2. Splat fragment shader: runs for every pixel inside a blob's square ----------
const char* splatFS = R"(
#version 430 core
in vec2 local;
in vec3 color;
uniform float brightness;
out vec4 FragColor;

void main() {
    float q = dot(local, local);          // squared distance from the blob centre
    if (q > 9.0) discard;                 // outside 3 sizes: skip (same cut-off as train.py)
    float coverage = exp(-0.5 * q);       // the Gaussian bell curve: 1 at centre, fades to 0
    FragColor = vec4(color * coverage * brightness, 1.0);   // blending ADDS this on top of the others
}
)";

// ---------- 3. Compose compute shader: builds the 3 panels, one thread per pixel ----------
const char* composeCS = R"(
#version 430 core
layout (local_size_x = 8, local_size_y = 8) in;
layout (rgba8, binding = 0) uniform writeonly image2D outImg;
layout (binding = 1) uniform sampler2D photo;      // original photo
layout (binding = 3) uniform sampler2D splatImg;   // what the blobs drew

void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (p.x >= 3 * 450 || p.y >= 600) return;
    int panel = p.x / 450;
    ivec2 inPanel = ivec2(p.x % 450, p.y);
    vec2 uv = (vec2(inPanel) + 0.5) / vec2(450.0, 600.0);

    vec3 truth = texture(photo, vec2(uv.x, 1.0 - uv.y)).rgb;
    vec3 splat = clamp(texelFetch(splatImg, inPanel, 0).rgb, 0.0, 1.0);

    vec3 color;
    if (panel == 0)      color = truth;                              // LEFT
    else if (panel == 1) color = splat;                              // MIDDLE
    else                 color = vec3(length(splat - truth) * 3.0);  // RIGHT
    imageStore(outImg, p, vec4(color, 1.0));
}
)";

unsigned int compile(GLenum type, const char* src, const char* name) {
    unsigned int sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, NULL); glCompileShader(sh);
    int ok; char log[1024]; glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) { glGetShaderInfoLog(sh, 1024, NULL, log); std::cout << name << " ERROR:\n" << log; exit(-1); }
    return sh;
}

int main(int argc, char** argv) {
    const char* photoPath  = (argc > 1) ? argv[1] : "photo.jpg";
    const char* splatsPath = (argc > 2) ? argv[2] : "splats.bin";

    // ---- Load the photo and the blobs ----
    int iw, ih, ch;
    unsigned char* img = stbi_load(photoPath, &iw, &ih, &ch, 3);
    if (!img) { std::cout << "Could not load " << photoPath << std::endl; return -1; }
    std::ifstream f(splatsPath, std::ios::binary | std::ios::ate);
    if (!f) { std::cout << "Could not load " << splatsPath << " (run train.py first)" << std::endl; return -1; }
    size_t bytes = f.tellg(); f.seekg(0);
    std::vector<float> splats(bytes / sizeof(float));
    f.read((char*)splats.data(), bytes);
    int numBlobs = splats.size() / 8;
    std::cout << "Loaded " << photoPath << " and " << numBlobs << " blobs" << std::endl;

    // ---- OpenGL on the NVIDIA card with no window (EGL), same as NeuralImage ----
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

    // ---- Textures and buffers ----
    // the final 3-panel picture
    unsigned int outTex; glGenTextures(1, &outTex); glBindTexture(GL_TEXTURE_2D, outTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glBindImageTexture(0, outTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
    // the original photo (texture unit 1)
    unsigned int photoTex; glGenTextures(1, &photoTex);
    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, photoTex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, iw, ih, 0, GL_RGB, GL_UNSIGNED_BYTE, img);
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    stbi_image_free(img);
    // the blobs (SSBO slot 2)
    unsigned int ssbo; glGenBuffers(1, &ssbo);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo);
    glBufferData(GL_SHADER_STORAGE_BUFFER, splats.size() * sizeof(float), splats.data(), GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, ssbo);

    // framebuffer the blobs are drawn into (float colours, so many small blobs can add up exactly)
    unsigned int splatTex; glGenTextures(1, &splatTex);
    glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_2D, splatTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, PW, PH, 0, GL_RGBA, GL_FLOAT, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    unsigned int fbo; glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, splatTex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { std::cout << "FBO failed\n"; return -1; }

    // shader programs
    unsigned int splatProg = glCreateProgram();
    glAttachShader(splatProg, compile(GL_VERTEX_SHADER, splatVS, "SPLAT VERTEX SHADER"));
    glAttachShader(splatProg, compile(GL_FRAGMENT_SHADER, splatFS, "SPLAT FRAGMENT SHADER"));
    glLinkProgram(splatProg);
    unsigned int composeProg = glCreateProgram();
    glAttachShader(composeProg, compile(GL_COMPUTE_SHADER, composeCS, "COMPOSE SHADER"));
    glLinkProgram(composeProg);

    unsigned int vao; glGenVertexArrays(1, &vao);   // empty: corners come from gl_VertexID
    glBindVertexArray(vao);

    float blobScale = 1.0f;
    double gpuMs = 0.0;
    std::vector<unsigned char> rgba(W * H * 4), bgrx(W * H * 4);

    auto renderFrame = [&]() {
        auto t0 = std::chrono::high_resolution_clock::now();
        // a) SPLAT: draw every blob as a square; blending adds them all together
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, PW, PH);
        glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
        glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE);      // new colour + old colour
        glUseProgram(splatProg);
        glUniform1f(glGetUniformLocation(splatProg, "blobScale"), blobScale);
        // when blobs shrink they stop overlapping, so brighten them to keep the true colours
        glUniform1f(glGetUniformLocation(splatProg, "brightness"), std::min(1.0f / (blobScale * blobScale), 3.0f));
        glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, numBlobs);   // 4 corners x every blob
        glDisable(GL_BLEND);
        // b) COMPOSE the 3 panels
        glUseProgram(composeProg);
        glDispatchCompute((W + 7) / 8, (H + 7) / 8, 1);
        glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
        glFinish();
        gpuMs = std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - t0).count();
        glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, outTex);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    };

    // ---- Show it: X11 window over ssh -Y, or save a PNG if there is no display ----
    Display* x = XOpenDisplay(NULL);
    if (!x) {
        renderFrame();
        stbi_flip_vertically_on_write(1);
        stbi_write_png("splat.png", W, H, 4, rgba.data(), W * 4);
        std::cout << "No display: saved splat.png  (GPU time " << gpuMs << " ms)" << std::endl;
        return 0;
    }
    Window win = XCreateSimpleWindow(x, DefaultRootWindow(x), 0, 0, W, H, 0, 0, 0);
    XSelectInput(x, win, KeyPressMask);
    Atom closeMsg = XInternAtom(x, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(x, win, &closeMsg, 1);
    XMapWindow(x, win);
    GC gc = DefaultGC(x, DefaultScreen(x));
    XImage* image = XCreateImage(x, DefaultVisual(x, DefaultScreen(x)), 24, ZPixmap, 0,
                                 (char*)bgrx.data(), W, H, 32, 0);
    auto lastWrite = std::filesystem::last_write_time(splatsPath);
    auto lastTitle = std::chrono::steady_clock::now();
    bool running = true;
    while (running) {
        // live: if train.py saved new blobs, send them to the GPU
        auto nowWrite = std::filesystem::last_write_time(splatsPath);
        if (nowWrite != lastWrite) {
            lastWrite = nowWrite;
            std::ifstream sf(splatsPath, std::ios::binary);
            sf.read((char*)splats.data(), splats.size() * sizeof(float));
            if (sf) {
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo);
                glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, splats.size() * sizeof(float), splats.data());
            }
        }
        while (XPending(x)) {
            XEvent e; XNextEvent(x, &e);
            if (e.type == KeyPress) {
                KeySym k = XLookupKeysym(&e.xkey, 0);
                if (k == XK_Escape) running = false;
                if (k == XK_Up)   blobScale = std::min(blobScale * 1.15f, 3.0f);
                if (k == XK_Down) blobScale = std::max(blobScale / 1.15f, 0.05f);
                if (k == XK_0)    blobScale = 1.0f;
            }
            if (e.type == ClientMessage && (Atom)e.xclient.data.l[0] == closeMsg) running = false;
        }
        renderFrame();
        // title shows how fast the GPU is (the window itself is slower: it travels over ssh)
        if (std::chrono::steady_clock::now() - lastTitle > std::chrono::milliseconds(500)) {
            lastTitle = std::chrono::steady_clock::now();
            std::string title = "Original  |  " + std::to_string(numBlobs) + " Gaussian splats  |  Difference"
                              + "      GPU: " + std::to_string(gpuMs).substr(0, 4) + " ms/frame"
                              + "   blob size x" + std::to_string(blobScale).substr(0, 4);
            XStoreName(x, win, title.c_str());
        }
        for (int y = 0; y < H; y++)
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