// GaussianViewer: fly around a trained 3D Gaussian Splatting model (INRIA format) on the GPU.
//
//   LEFT  = the render: every Gaussian is a soft 3D blob, sorted far -> near and blended
//   RIGHT = the Gaussians themselves: same camera, every blob drawn as a solid ellipse
//
// Keys:  Left/Right = orbit around      Up/Down = move camera over / under the object
//        W/S = zoom in/out   C = show cube next to the bonsai   R = spin cube
//        [ / ] = smaller / bigger ellipses (right panel)    Esc = quit
// Run:   ./build/gsview bonsai/point_cloud/iteration_30000/point_cloud.ply bonsai/cameras.json

#include <glad/glad.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <iostream>
#include <fstream>
#include <sstream>
#include <vector>
#include <string>
#include <cmath>
#include <cstring>
#include <chrono>
#include <algorithm>
#include <unistd.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

const int PW = 900, PH = 600;          // one panel
const int W = PW * 2, H = PH;          // render | gaussians

// ---------------- small 3D math ----------------
struct V3 { float x, y, z; };
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
V3 normalize(V3 a) { return a * (1.0f / std::sqrt(dot(a, a))); }

// ---------------- 1. Shaders ----------------
// Each Gaussian on the GPU = 16 floats: pos(3) opacity(1) colour(3) pad(1) covariance(6) pad(2)
const char* splatVS = R"(
#version 430 core
layout (std430, binding = 2) readonly buffer Gaussians { float g[]; };
layout (std430, binding = 3) readonly buffer Order { uint order[]; };   // far -> near
uniform mat3  viewRot;     // world -> camera rotation (rows = camera x, y, z)
uniform vec3  eye;         // camera position
uniform vec2  focal;       // fx, fy in pixels
uniform vec2  panel;       // panel size in pixels
uniform float blobScale;   // only for the right panel
out vec2  offset;          // pixel offset from the blob centre
out vec3  conic;           // inverse of the 2D covariance (how the ellipse is shaped)
out vec3  color;
out float opacity;

void main() {
    int b = int(order[gl_InstanceID]) * 16;
    vec3 pos = vec3(g[b], g[b + 1], g[b + 2]);
    opacity  = g[b + 3];
    color    = vec3(g[b + 4], g[b + 5], g[b + 6]);
    mat3 S3  = mat3(g[b + 8],  g[b + 9],  g[b + 10],      // 3D covariance (symmetric)
                    g[b + 9],  g[b + 11], g[b + 12],
                    g[b + 10], g[b + 12], g[b + 13]) * (blobScale * blobScale);

    // a) where is the blob relative to the camera?
    vec3 t = viewRot * (pos - eye);
    if (t.z < 0.2) { gl_Position = vec4(0, 0, 2, 1); return; }   // behind the camera: skip

    // b) squash the 3D blob into a 2D ellipse on the screen (EWA splatting, like the paper)
    float limx = 1.3 * 0.5 * panel.x / focal.x, limy = 1.3 * 0.5 * panel.y / focal.y;
    float tx = clamp(t.x / t.z, -limx, limx) * t.z, ty = clamp(t.y / t.z, -limy, limy) * t.z;
    mat3 J = mat3(focal.x / t.z, 0.0, 0.0,
                  0.0, focal.y / t.z, 0.0,
                  -focal.x * tx / (t.z * t.z), -focal.y * ty / (t.z * t.z), 0.0);
    mat3 T = J * viewRot;
    mat3 cov = T * S3 * transpose(T);
    float a = cov[0][0] + 0.3, bb = cov[0][1], c = cov[1][1] + 0.3;   // + 0.3 = at least ~1 pixel
    float det = a * c - bb * bb;
    if (det <= 0.0) { gl_Position = vec4(0, 0, 2, 1); return; }
    conic = vec3(c, -bb, a) / det;

    // c) how big a square do we need? 3 x the longest side of the ellipse
    float mid = 0.5 * (a + c);
    float lambda = mid + sqrt(max(0.1, mid * mid - det));
    float radius = min(ceil(3.0 * sqrt(lambda)), 1024.0);

    // d) the 4 corners of that square, in pixels, then to screen coordinates
    vec2 centre = vec2(focal.x * t.x / t.z + 0.5 * panel.x, focal.y * t.y / t.z + 0.5 * panel.y);
    vec2 corner = vec2(gl_VertexID & 1, gl_VertexID >> 1) * 2.0 - 1.0;
    offset = corner * radius;
    vec2 p = centre + offset;
    float zndc = (100.0 + 0.1) / (100.0 - 0.1) - 2.0 * 100.0 * 0.1 / ((100.0 - 0.1) * t.z);   // same depth rule as the cube
    gl_Position = vec4(p.x / panel.x * 2.0 - 1.0, 1.0 - p.y / panel.y * 2.0, zndc, 1.0);
}
)";

// The cube: an ordinary triangle mesh, projected with the SAME camera as the Gaussians
const char* cubeVS = R"(
#version 430 core
layout (location = 0) in vec3 aPos;     // corner of a unit cube (-1..1)
layout (location = 1) in vec3 aColor;
uniform mat3  viewRot;
uniform vec3  eye;
uniform vec2  focal;
uniform vec2  panel;
uniform vec3  cubeCentre;
uniform float cubeSize;
uniform float spin;
out vec3 color;
void main() {
    float c = cos(spin), s = sin(spin);
    vec3 p = vec3(c * aPos.x + s * aPos.z, aPos.y, -s * aPos.x + c * aPos.z);   // spin around its own axis
    vec3 world = cubeCentre + p * cubeSize;
    vec3 t = viewRot * (world - eye);                                            // camera space
    float n = 0.1, f = 100.0;
    gl_Position = vec4(2.0 * focal.x * t.x / panel.x,                            // same pinhole camera
                       -2.0 * focal.y * t.y / panel.y,
                       (f + n) / (f - n) * t.z - 2.0 * f * n / (f - n),
                       t.z);
    color = aColor;
}
)";
const char* cubeFS = R"(
#version 430 core
in vec3 color;
out vec4 FragColor;
void main() { FragColor = vec4(color, 1.0); }
)";

const char* splatFS = R"(
#version 430 core
in vec2  offset;
in vec3  conic;
in vec3  color;
in float opacity;
uniform int mode;          // 0 = render, 1 = show the Gaussians as solid ellipses
out vec4 FragColor;

void main() {
    // how far is this pixel from the blob centre, measured in "blob sizes"
    float power = -0.5 * (conic.x * offset.x * offset.x + conic.z * offset.y * offset.y)
                  - conic.y * offset.x * offset.y;
    if (power > 0.0) discard;
    if (mode == 0) {
        float alpha = min(0.99, opacity * exp(power));      // Gaussian bell curve x opacity
        if (alpha < 1.0 / 255.0) discard;
        FragColor = vec4(color * alpha, alpha);              // blended on top of the farther blobs
    } else {
        if (power < -0.5 || opacity < 0.3) discard;          // solid ellipse out to 1 blob size
        float shade = 0.55 + 0.45 * exp(4.0 * power);        // a bit darker at the edge, so each one shows
        FragColor = vec4(color * shade, 1.0);
    }
}
)";

unsigned int compile(GLenum type, const char* src, const char* name) {
    unsigned int sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, NULL); glCompileShader(sh);
    int ok; char log[2048]; glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) { glGetShaderInfoLog(sh, 2048, NULL, log); std::cout << name << " ERROR:\n" << log; exit(-1); }
    return sh;
}

// ---------------- 2. Load the .ply (62 numbers per Gaussian) ----------------
std::vector<float> loadPly(const char* path, int& count) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { std::cout << "Could not open " << path << std::endl; exit(-1); }
    std::vector<std::string> names; std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("element vertex", 0) == 0) count = std::stoi(line.substr(15));
        if (line.rfind("property", 0) == 0) names.push_back(line.substr(line.rfind(' ') + 1));
        if (line == "end_header") break;
    }
    int n = names.size();
    auto col = [&](const std::string& s) { return int(std::find(names.begin(), names.end(), s) - names.begin()); };
    std::vector<float> raw((size_t)count * n);
    f.read((char*)raw.data(), raw.size() * sizeof(float));

    int X = col("x"), DC = col("f_dc_0"), OP = col("opacity"), SC = col("scale_0"), RO = col("rot_0");
    std::vector<float> out((size_t)count * 16, 0.0f);
    for (int i = 0; i < count; i++) {
        const float* r = &raw[(size_t)i * n];
        float* o = &out[(size_t)i * 16];
        o[0] = r[X]; o[1] = r[X + 1]; o[2] = r[X + 2];
        o[3] = 1.0f / (1.0f + std::exp(-r[OP]));                         // opacity: sigmoid
        for (int c = 0; c < 3; c++)                                       // colour: base colour only
            o[4 + c] = std::max(0.0f, 0.5f + 0.28209479f * r[DC + c]);  //   (degree-0 spherical harmonic)
        float sx = std::exp(r[SC]), sy = std::exp(r[SC + 1]), sz = std::exp(r[SC + 2]);   // sizes: exp
        float qw = r[RO], qx = r[RO + 1], qy = r[RO + 2], qz = r[RO + 3];                 // rotation: quaternion
        float ql = std::sqrt(qw * qw + qx * qx + qy * qy + qz * qz); qw /= ql; qx /= ql; qy /= ql; qz /= ql;
        float R[3][3] = {{1 - 2 * (qy * qy + qz * qz), 2 * (qx * qy - qw * qz), 2 * (qx * qz + qw * qy)},
                         {2 * (qx * qy + qw * qz), 1 - 2 * (qx * qx + qz * qz), 2 * (qy * qz - qw * qx)},
                         {2 * (qx * qz - qw * qy), 2 * (qy * qz + qw * qx), 1 - 2 * (qx * qx + qy * qy)}};
        float s[3] = {sx, sy, sz}, M[3][3];                               // M = R * S
        for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) M[a][b] = R[a][b] * s[b];
        float C[3][3];                                                    // covariance = M * M^T
        for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++)
            C[a][b] = M[a][0] * M[b][0] + M[a][1] * M[b][1] + M[a][2] * M[b][2];
        o[8] = C[0][0]; o[9] = C[0][1]; o[10] = C[0][2]; o[11] = C[1][1]; o[12] = C[1][2]; o[13] = C[2][2];
    }
    return out;
}

// ---------------- 3. Read the training cameras: find the object's centre and "up" ----------------
std::vector<float> numbersAfter(const std::string& s, size_t& p, const std::string& key, int k) {
    p = s.find("\"" + key + "\"", p);
    std::vector<float> v;
    if (p == std::string::npos) return v;
    size_t q = p + key.size() + 2;
    while ((int)v.size() < k) {
        while (q < s.size() && !(isdigit(s[q]) || s[q] == '-' || s[q] == '.')) q++;
        size_t e = q; while (e < s.size() && (isdigit(s[e]) || strchr("-.eE+", s[e]))) e++;
        v.push_back(std::stof(s.substr(q, e - q))); q = e;
    }
    return v;
}

int main(int argc, char** argv) {
    const char* plyPath = argc > 1 ? argv[1] : "bonsai/point_cloud/iteration_30000/point_cloud.ply";
    const char* camPath = argc > 2 ? argv[2] : "bonsai/cameras.json";

    int count = 0;
    auto t0 = std::chrono::steady_clock::now();
    std::vector<float> gauss = loadPly(plyPath, count);
    std::cout << "Loaded " << count << " Gaussians in "
              << std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() << " s" << std::endl;

    // cameras: each looks at the object. The point closest to all their viewing lines = the centre.
    std::ifstream cf(camPath); std::stringstream ss; ss << cf.rdbuf(); std::string js = ss.str();
    double A[3][3] = {}, bvec[3] = {}; V3 upSum = {0, 0, 0}; float fx = 0, imgW = 0; int nCams = 0;
    std::vector<V3> camPos;
    for (size_t p = 0;;) {
        auto wv = numbersAfter(js, p, "width", 1); if (wv.empty()) break;
        auto pos = numbersAfter(js, p, "position", 3);
        auto rot = numbersAfter(js, p, "rotation", 9);
        auto fxv = numbersAfter(js, p, "fx", 1);
        imgW = wv[0]; fx = fxv[0]; nCams++;
        V3 c = {pos[0], pos[1], pos[2]};
        V3 d = normalize({rot[2], rot[5], rot[8]});           // camera's forward axis (column 2)
        upSum = upSum - V3{rot[1], rot[4], rot[7]};           // camera's "down" is column 1, so up = minus it
        camPos.push_back(c);
        double dd[3] = {d.x, d.y, d.z}, cc[3] = {c.x, c.y, c.z};
        for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) {
            double m = (i == j) - dd[i] * dd[j];
            A[i][j] += m; bvec[i] += m * cc[j];
        }
    }
    // solve A * centre = b (3x3, Cramer's rule)
    auto det3 = [](double M[3][3]) { return M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1])
                                          - M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0])
                                          + M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0]); };
    double D = det3(A), centreArr[3];
    for (int k = 0; k < 3; k++) { double M[3][3]; memcpy(M, A, sizeof(M)); for (int i = 0; i < 3; i++) M[i][k] = bvec[i]; centreArr[k] = det3(M) / D; }
    V3 centre = {(float)centreArr[0], (float)centreArr[1], (float)centreArr[2]};
    V3 up = normalize(upSum);
    float radius = 0; for (auto& c : camPos) { V3 d = c - centre; radius += std::sqrt(dot(d, d)); } radius /= nCams;
    float focalPx = fx * PW / imgW;
    // two directions flat on the "floor", to orbit around
    V3 e1 = normalize(cross(up, std::fabs(up.x) < 0.9f ? V3{1, 0, 0} : V3{0, 1, 0}));
    V3 e2 = cross(up, e1);
    // start where the first training photo was taken
    V3 d0 = camPos[0] - centre;
    float azim = std::atan2(dot(d0, e2), dot(d0, e1));
    float elev = std::asin(std::clamp(dot(normalize(d0), up), -1.0f, 1.0f));
    std::cout << nCams << " cameras, centre (" << centre.x << ", " << centre.y << ", " << centre.z
              << "), orbit radius " << radius << std::endl;

    // ---------------- 4. OpenGL on the NVIDIA card (EGL), same as before ----------------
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

    // Gaussians -> GPU (slot 2), draw order -> GPU (slot 3)
    unsigned int gbuf, obuf; glGenBuffers(1, &gbuf); glGenBuffers(1, &obuf);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, gbuf);
    glBufferData(GL_SHADER_STORAGE_BUFFER, gauss.size() * sizeof(float), gauss.data(), GL_STATIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, gbuf);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, obuf);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (size_t)count * 4, NULL, GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, obuf);

    // one picture (both panels side by side) to draw into
    unsigned int tex, fbo; glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    unsigned int rbo; glGenRenderbuffers(1, &rbo); glBindRenderbuffer(GL_RENDERBUFFER, rbo);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, W, H);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rbo);

    unsigned int prog = glCreateProgram();
    glAttachShader(prog, compile(GL_VERTEX_SHADER, splatVS, "VERTEX SHADER"));
    glAttachShader(prog, compile(GL_FRAGMENT_SHADER, splatFS, "FRAGMENT SHADER"));
    glLinkProgram(prog);
    int linked; glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) { char log[2048]; glGetProgramInfoLog(prog, 2048, NULL, log); std::cout << "LINK ERROR:\n" << log; return -1; }
    unsigned int vao; glGenVertexArrays(1, &vao); glBindVertexArray(vao);

    // ---- the cube (Target 2): 6 faces x 2 triangles, one colour per face ----
    unsigned int cubeProg = glCreateProgram();
    glAttachShader(cubeProg, compile(GL_VERTEX_SHADER, cubeVS, "CUBE VERTEX SHADER"));
    glAttachShader(cubeProg, compile(GL_FRAGMENT_SHADER, cubeFS, "CUBE FRAGMENT SHADER"));
    glLinkProgram(cubeProg);
    std::vector<float> cubeVerts;
    float faceCol[6][3] = {{1, .45f, .1f}, {.2f, .6f, 1}, {.3f, .9f, .4f}, {1, .85f, .2f}, {.9f, .3f, .8f}, {.9f, .9f, .9f}};
    for (int axis = 0; axis < 3; axis++)
        for (int side = -1; side <= 1; side += 2) {
            int face = axis * 2 + (side > 0);
            float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
            int tri[6] = {0, 1, 2, 0, 2, 3};
            for (int k : tri) {
                float v[3]; v[axis] = (float)side;
                v[(axis + 1) % 3] = corners[k][0]; v[(axis + 2) % 3] = corners[k][1];
                cubeVerts.insert(cubeVerts.end(), {v[0], v[1], v[2], faceCol[face][0], faceCol[face][1], faceCol[face][2]});
            }
        }
    unsigned int cubeVao, cubeVbo; glGenVertexArrays(1, &cubeVao); glGenBuffers(1, &cubeVbo);
    glBindVertexArray(cubeVao); glBindBuffer(GL_ARRAY_BUFFER, cubeVbo);
    glBufferData(GL_ARRAY_BUFFER, cubeVerts.size() * sizeof(float), cubeVerts.data(), GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)0); glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)(3 * sizeof(float))); glEnableVertexAttribArray(1);
    glBindVertexArray(vao);
    bool showCube = false;
    float spin = 0.0f;
    // put the cube just to the RIGHT of the bonsai, as seen from the first photo
    V3 startEye = centre + (e1 * (std::cos(elev) * std::cos(azim)) + e2 * (std::cos(elev) * std::sin(azim)) + up * std::sin(elev)) * radius;
    V3 startRight = normalize(cross(normalize(centre - startEye), up));
    float cubeSize = 0.25f;
    V3 cubeCentre = centre + startRight * 1.3f;   // to the right, down at table height

    // ---------------- 5. Sort far -> near (radix sort on the CPU) ----------------
    std::vector<uint32_t> keys(count), keys2(count), idx(count), idx2(count);
    auto sortBlobs = [&](V3 eye, V3 fwd) {
        for (int i = 0; i < count; i++) {
            const float* p = &gauss[(size_t)i * 16];
            float depth = (p[0] - eye.x) * fwd.x + (p[1] - eye.y) * fwd.y + (p[2] - eye.z) * fwd.z;
            uint32_t u; memcpy(&u, &depth, 4);
            u = (u & 0x80000000u) ? ~u : (u | 0x80000000u);   // float -> sortable number
            keys[i] = ~u;                                       // flip: far first
            idx[i] = i;
        }
        for (int shift = 0; shift < 32; shift += 8) {          // 4 passes of 8 bits
            uint32_t cnt[257] = {0};
            for (int i = 0; i < count; i++) cnt[((keys[i] >> shift) & 255) + 1]++;
            for (int i = 0; i < 256; i++) cnt[i + 1] += cnt[i];
            for (int i = 0; i < count; i++) {
                uint32_t d = cnt[(keys[i] >> shift) & 255]++;
                keys2[d] = keys[i]; idx2[d] = idx[i];
            }
            keys.swap(keys2); idx.swap(idx2);
        }
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, obuf);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, (size_t)count * 4, idx.data());
    };

    float blobScale = 1.0f;
    double sortMs = 0, drawMs = 0;
    std::vector<unsigned char> rgba(W * H * 4), bgrx(W * H * 4);

    auto renderFrame = [&]() {
        // camera on a sphere around the centre
        V3 eye = centre + (e1 * (std::cos(elev) * std::cos(azim)) + e2 * (std::cos(elev) * std::sin(azim)) + up * std::sin(elev)) * radius;
        V3 z = normalize(centre - eye);                 // forward
        V3 x = normalize(cross(z, up));                 // right   (camera x)
        V3 y = cross(z, x);                             // down    (camera y, like COLMAP)
        float R[9] = {x.x, y.x, z.x, x.y, y.y, z.y, x.z, y.z, z.z};   // column-major: rows = x, y, z

        auto a = std::chrono::steady_clock::now();
        sortBlobs(eye, z);
        auto b = std::chrono::steady_clock::now();

        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        // the cube first, with a depth test, in both panels (so Gaussians behind it are hidden)
        glEnable(GL_DEPTH_TEST); glDepthMask(GL_TRUE); glDisable(GL_BLEND);
        if (showCube) {
            glUseProgram(cubeProg);
            glUniformMatrix3fv(glGetUniformLocation(cubeProg, "viewRot"), 1, GL_FALSE, R);
            glUniform3f(glGetUniformLocation(cubeProg, "eye"), eye.x, eye.y, eye.z);
            glUniform2f(glGetUniformLocation(cubeProg, "focal"), focalPx, focalPx);
            glUniform2f(glGetUniformLocation(cubeProg, "panel"), PW, PH);
            glUniform3f(glGetUniformLocation(cubeProg, "cubeCentre"), cubeCentre.x, cubeCentre.y, cubeCentre.z);
            glUniform1f(glGetUniformLocation(cubeProg, "cubeSize"), cubeSize);
            glUniform1f(glGetUniformLocation(cubeProg, "spin"), spin);
            glBindVertexArray(cubeVao);
            for (int panelI = 0; panelI < 2; panelI++) {
                glViewport(panelI * PW, 0, PW, PH);
                glDrawArrays(GL_TRIANGLES, 0, 36);
            }
            glBindVertexArray(vao);
        }
        glDepthMask(GL_FALSE);   // Gaussians are tested against the cube, but don't write depth

        glUseProgram(prog);
        glUniformMatrix3fv(glGetUniformLocation(prog, "viewRot"), 1, GL_FALSE, R);
        glUniform3f(glGetUniformLocation(prog, "eye"), eye.x, eye.y, eye.z);
        glUniform2f(glGetUniformLocation(prog, "focal"), focalPx, focalPx);
        glUniform2f(glGetUniformLocation(prog, "panel"), PW, PH);
        glEnable(GL_BLEND);

        // LEFT: the render (soft blobs, blended far -> near)
        glViewport(0, 0, PW, PH);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glUniform1i(glGetUniformLocation(prog, "mode"), 0);
        glUniform1f(glGetUniformLocation(prog, "blobScale"), 1.0f);
        glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, count);

        // RIGHT: the Gaussians as solid ellipses (nearer ones simply cover farther ones)
        glViewport(PW, 0, PW, PH);
        glDisable(GL_BLEND);
        glUniform1i(glGetUniformLocation(prog, "mode"), 1);
        glUniform1f(glGetUniformLocation(prog, "blobScale"), blobScale);
        glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, count);

        glDisable(GL_DEPTH_TEST); glDepthMask(GL_TRUE);
        glFinish();
        auto c = std::chrono::steady_clock::now();
        sortMs = std::chrono::duration<double, std::milli>(b - a).count();
        drawMs = std::chrono::duration<double, std::milli>(c - b).count();
        glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    };

    // ---------------- 6. Window (or a PNG if there is no display) ----------------
    Display* xd = XOpenDisplay(NULL);
    if (!xd) {
        if (getenv("CUBE")) showCube = true;
        renderFrame();
        stbi_flip_vertically_on_write(1);
        stbi_write_png("gsview.png", W, H, 4, rgba.data(), W * 4);
        std::cout << "No display: saved gsview.png  (sort " << sortMs << " ms, draw " << drawMs << " ms)" << std::endl;
        return 0;
    }
    Window win = XCreateSimpleWindow(xd, DefaultRootWindow(xd), 0, 0, W, H, 0, 0, 0);
    XSelectInput(xd, win, KeyPressMask);
    Atom closeMsg = XInternAtom(xd, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(xd, win, &closeMsg, 1);
    XMapWindow(xd, win);
    GC gc = DefaultGC(xd, DefaultScreen(xd));
    XImage* image = XCreateImage(xd, DefaultVisual(xd, DefaultScreen(xd)), 24, ZPixmap, 0, (char*)bgrx.data(), W, H, 32, 0);
    bool running = true, dirty = true;
    auto lastTitle = std::chrono::steady_clock::now();
    while (running) {
        while (XPending(xd)) {
            XEvent e; XNextEvent(xd, &e);
            if (e.type == KeyPress) {
                KeySym k = XLookupKeysym(&e.xkey, 0);
                if (k == XK_Escape) running = false;
                if (k == XK_Left)  azim -= 0.08f;
                if (k == XK_Right) azim += 0.08f;
                if (k == XK_Up)    elev = std::min(elev + 0.06f, 1.5f);
                if (k == XK_Down)  elev = std::max(elev - 0.06f, -1.5f);
                if (k == XK_w)     radius *= 0.93f;
                if (k == XK_s)     radius /= 0.93f;
                if (k == XK_c)     showCube = !showCube;                 // Target 2: cube next to the bonsai
                if (k == XK_r)     spin += 0.15f;                         // spin the cube
                if (k == XK_bracketleft)  blobScale = std::max(blobScale / 1.25f, 0.05f);
                if (k == XK_bracketright) blobScale = std::min(blobScale * 1.25f, 3.0f);
                dirty = true;
            }
            if (e.type == ClientMessage && (Atom)e.xclient.data.l[0] == closeMsg) running = false;
        }
        if (dirty) {                       // only redraw when the camera moved
            dirty = false;
            renderFrame();
            for (int y = 0; y < H; y++)
                for (int i = 0; i < W; i++) {
                    unsigned char* s = &rgba[((H - 1 - y) * W + i) * 4];
                    unsigned char* d = &bgrx[(y * W + i) * 4];
                    d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = 0;
                }
            XPutImage(xd, win, gc, image, 0, 0, 0, 0, W, H);
            XFlush(xd);
        } else {
            usleep(5000);
        }
        if (std::chrono::steady_clock::now() - lastTitle > std::chrono::milliseconds(300)) {
            lastTitle = std::chrono::steady_clock::now();
            std::string t = "Render  |  " + std::to_string(count) + " Gaussians      sort " + std::to_string((int)sortMs)
                          + " ms, GPU draw " + std::to_string((int)drawMs) + " ms      arrows = orbit, W/S = zoom, C = cube, R = spin cube, [ ] = ellipse size";
            XStoreName(xd, win, t.c_str());
        }
    }
    image->data = NULL; XDestroyImage(image);
    XCloseDisplay(xd);
}
