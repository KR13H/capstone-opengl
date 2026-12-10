


#include <glad/glad.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <iostream>
#include <vector>
#include <filesystem>
#include <fstream>
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

const int PW = 300, PH = 400;          // one panel
const int W = PW * 3, H = PH;          // three panels side by side

// ---------- Compute shader: one thread per pixel ----------
const char* computeSrc = R"(
#version 430 core
layout (local_size_x = 8, local_size_y = 8) in;
layout (rgba8, binding = 0) uniform writeonly image2D outImg;   // the window's picture
layout (binding = 1) uniform sampler2D photo;                   // the original photo
layout (std430, binding = 2) readonly buffer Weights { float w[]; };   // the network's weights

const int FREQS  = 6;
const int IN     = 2 + 4 * FREQS;      // 26 inputs after the sin/cos encoding
const int HIDDEN = 64;
// where each layer's numbers start inside w[] (same order train.py saved them)
const int W1 = 0;
const int B1 = W1 + IN * HIDDEN;
const int W2 = B1 + HIDDEN;
const int B2 = W2 + HIDDEN * HIDDEN;
const int W3 = B2 + HIDDEN;
const int B3 = W3 + HIDDEN * 3;

// ---- Evaluate the network: (x, y) in, color out ----
vec3 network(vec2 uv) {
    // 1. Encode the position as sin/cos waves (same as train.py)
    float x[IN];
    x[0] = uv.x; x[1] = uv.y;
    for (int k = 0; k < FREQS; k++) {
        float f = exp2(float(k)) * 3.14159265;
        x[2 + 4 * k + 0] = sin(f * uv.x);
        x[2 + 4 * k + 1] = sin(f * uv.y);
        x[2 + 4 * k + 2] = cos(f * uv.x);
        x[2 + 4 * k + 3] = cos(f * uv.y);
    }
    // 2. Hidden layer 1: each neuron = ReLU(weights . inputs + bias)
    float h1[HIDDEN];
    for (int j = 0; j < HIDDEN; j++) {
        float s = w[B1 + j];
        for (int i = 0; i < IN; i++) s += x[i] * w[W1 + i * HIDDEN + j];
        h1[j] = max(s, 0.0);
    }
    // 3. Hidden layer 2
    float h2[HIDDEN];
    for (int j = 0; j < HIDDEN; j++) {
        float s = w[B2 + j];
        for (int i = 0; i < HIDDEN; i++) s += h1[i] * w[W2 + i * HIDDEN + j];
        h2[j] = max(s, 0.0);
    }
    // 4. Output layer: 3 numbers = red, green, blue (squashed to 0..1 with a sigmoid)
    vec3 rgb;
    for (int c = 0; c < 3; c++) {
        float s = w[B3 + c];
        for (int i = 0; i < HIDDEN; i++) s += h2[i] * w[W3 + i * 3 + c];
        rgb[c] = 1.0 / (1.0 + exp(-s));
    }
    return rgb;
}

void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (p.x >= 3 * 300 || p.y >= 400) return;
    int panel = p.x / 300;                                   // 0 = left, 1 = middle, 2 = right
    vec2 uv = (vec2(p.x % 300, p.y) + 0.5) / vec2(300.0, 400.0);   // 0..1 inside this panel

    vec3 truth = texture(photo, vec2(uv.x, 1.0 - uv.y)).rgb;  // the real photo's color here
    vec3 color;
    if (panel == 0) {
        color = truth;                                        // LEFT: original
    } else {
        vec3 guess = network(uv);                             // run the network for this pixel
        if (panel == 1) color = guess;                        // MIDDLE: network output
        else            color = vec3(length(guess - truth) * 3.0);   // RIGHT: difference, brightened
    }
    imageStore(outImg, p, vec4(color, 1.0));
}
)";

int main(int argc, char** argv) {
    const char* photoPath   = (argc > 1) ? argv[1] : "photo.jpg";
    const char* weightsPath = (argc > 2) ? argv[2] : "weights.bin";

    // ---- 1. Load the photo and the trained weights ----
    int iw, ih, ch;
    unsigned char* img = stbi_load(photoPath, &iw, &ih, &ch, 3);
    if (!img) { std::cout << "Could not load " << photoPath << std::endl; return -1; }
    std::ifstream f(weightsPath, std::ios::binary | std::ios::ate);
    if (!f) { std::cout << "Could not load " << weightsPath << " (run train.py first)" << std::endl; return -1; }
    size_t bytes = f.tellg(); f.seekg(0);
    std::vector<float> weights(bytes / sizeof(float));
    f.read((char*)weights.data(), bytes);
    std::cout << "Loaded " << photoPath << " and " << weights.size() << " weights" << std::endl;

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

    // ---- 3. Send everything to the GPU ----
    // the output picture (what we show)
    unsigned int outTex; glGenTextures(1, &outTex); glBindTexture(GL_TEXTURE_2D, outTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glBindImageTexture(0, outTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
    // the original photo, as a texture the shader can read
    unsigned int photoTex; glGenTextures(1, &photoTex);
    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, photoTex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, iw, ih, 0, GL_RGB, GL_UNSIGNED_BYTE, img);
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    stbi_image_free(img);
    // the weights, as a buffer the shader can read (slot 2)
    unsigned int ssbo; glGenBuffers(1, &ssbo);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo);
    glBufferData(GL_SHADER_STORAGE_BUFFER, weights.size() * sizeof(float), weights.data(), GL_STATIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, ssbo);

    // the compute shader
    unsigned int cs = glCreateShader(GL_COMPUTE_SHADER);
    glShaderSource(cs, 1, &computeSrc, NULL); glCompileShader(cs);
    int ok; char log[1024]; glGetShaderiv(cs, GL_COMPILE_STATUS, &ok);
    if (!ok) { glGetShaderInfoLog(cs, 1024, NULL, log); std::cout << "COMPUTE SHADER ERROR:\n" << log; return -1; }
    unsigned int prog = glCreateProgram(); glAttachShader(prog, cs); glLinkProgram(prog);
    glUseProgram(prog);
    glUniform1i(glGetUniformLocation(prog, "photo"), 1);     // photo is on texture unit 1

    std::vector<unsigned char> rgba(W * H * 4), bgrx(W * H * 4);
    auto renderFrame = [&]() {
        glUseProgram(prog);
        glDispatchCompute((W + 7) / 8, (H + 7) / 8, 1);       // one thread per pixel, all 3 panels
        glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
        glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, outTex);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    };

    // ---- 4. Show it: live X11 window (ssh -Y), or save a PNG if there is no display ----
    Display* x = XOpenDisplay(NULL);
    if (!x) {
        renderFrame();
        stbi_flip_vertically_on_write(1);
        stbi_write_png("neuralimage.png", W, H, 4, rgba.data(), W * 4);
        std::cout << "No display: saved neuralimage.png" << std::endl;
        return 0;
    }
    Window win = XCreateSimpleWindow(x, DefaultRootWindow(x), 0, 0, W, H, 0, 0, 0);
    XStoreName(x, win, "Original  |  Network output (evaluation)  |  Difference");
    XSelectInput(x, win, KeyPressMask);
    Atom closeMsg = XInternAtom(x, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(x, win, &closeMsg, 1);
    XMapWindow(x, win);
    GC gc = DefaultGC(x, DefaultScreen(x));
    XImage* image = XCreateImage(x, DefaultVisual(x, DefaultScreen(x)), 24, ZPixmap, 0,
                                 (char*)bgrx.data(), W, H, 32, 0);
    auto lastWrite = std::filesystem::last_write_time(weightsPath);
    bool running = true;
    while (running) {
        // If train.py saved new weights, load them and send them to the GPU (live learning)
        auto nowWrite = std::filesystem::last_write_time(weightsPath);
        if (nowWrite != lastWrite) {
            lastWrite = nowWrite;
            std::ifstream wf(weightsPath, std::ios::binary);
            wf.read((char*)weights.data(), weights.size() * sizeof(float));
            if (wf) glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, weights.size() * sizeof(float), weights.data());
        }
        while (XPending(x)) {
            XEvent e; XNextEvent(x, &e);
            if (e.type == KeyPress && XLookupKeysym(&e.xkey, 0) == XK_Escape) running = false;
            if (e.type == ClientMessage && (Atom)e.xclient.data.l[0] == closeMsg) running = false;
        }
        renderFrame();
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