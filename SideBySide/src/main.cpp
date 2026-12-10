#include <glad/glad.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <iostream>
#include <vector>
#include <chrono>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

const int W = 800, H = 600;
const char* vertexShaderSource = R"(
#version 430 core
layout (location = 0) in vec3 aPos;
layout (location = 1) in vec3 aColor;
out vec3 vColor;
uniform mat4 model;
uniform mat4 view;
uniform mat4 projection;
void main() {
    gl_Position = projection * view * model * vec4(aPos, 1.0);
    vColor = aColor;
}
)";

const char* fragmentShaderSource = R"(
#version 430 core
in vec3 vColor;
out vec4 FragColor;
void main() {
    FragColor = vec4(vColor, 1.0);
}
)";

const char* computeSrc = R"(
#version 430 core
layout (local_size_x = 8, local_size_y = 8) in;
layout (rgba8, binding = 0) uniform image2D img;
uniform float t;
uniform mat4 model;
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    vec2 uv = vec2(p) / vec2(400.0, 600.0);
    vec2 ndc = uv * 2.0 - 1.0;                       // 0..1  →  -1..1  (center = 0)
    ndc.x *= 400.0 / 600.0;                          // aspect ratio, like in perspective()
    // replaced the fragemnt shader to have the cubes in raytracing as well
    ndc *= tan(radians(22.5));                 // match the raster camera's 45° field of view
    vec3 rayOrigin = vec3(0.0, 0.0, 3.0);      // same camera position as lookAt(0,0,3)
    vec3 rayDir = normalize(vec3(ndc, -1.0));

    // Move the ray INTO the cube's own space (undo the cube's rotation)
    mat4 invModel = inverse(model);
    vec3 ro = (invModel * vec4(rayOrigin, 1.0)).xyz;   // a point: w = 1
    vec3 rd = (invModel * vec4(rayDir, 0.0)).xyz;      // a direction: w = 0

    // Slab test: where does the ray enter and leave the box from -0.5 to 0.5?
    vec3 t0 = (vec3(-0.5) - ro) / rd;
    vec3 t1 = (vec3( 0.5) - ro) / rd;
    vec3 tmin = min(t0, t1);
    vec3 tmax = max(t0, t1);
    float tNear = max(max(tmin.x, tmin.y), tmin.z);   // last wall the ray enters through
    float tFar  = min(min(tmax.x, tmax.y), tmax.z);   // first wall it leaves through

    vec4 color;
    if (tNear <= tFar && tFar > 0.0) {
        vec3 hitPoint = ro + rd * tNear;            // hit point in the cube's own space
        vec3 a = abs(hitPoint);

        // 1. Which face? Its normal points straight out of that face
        vec3 nLocal;
        if (a.x > a.y && a.x > a.z)  nLocal = vec3(sign(hitPoint.x), 0.0, 0.0);
        else if (a.y > a.z)          nLocal = vec3(0.0, sign(hitPoint.y), 0.0);
        else                         nLocal = vec3(0.0, 0.0, sign(hitPoint.z));

        // 2. Rotate the normal with the cube so it points the right way in the world
        vec3 normal = normalize(mat3(model) * nLocal);

        // 3. A point light circling the cube
        vec3 hitWorld = rayOrigin + rayDir * tNear;          // the same hit, in world space
        vec3 lightPos = vec3(2.0 * cos(t), 1.5, 2.0 * sin(t));
        vec3 lightDir = normalize(lightPos - hitWorld);      // from this pixel toward the light

        // 4. Same lighting as your sphere
        float diffuse = max(dot(normal, lightDir), 0.0);
        color = vec4(diffuse * vec3(1.0, 0.5, 0.2), 1.0);exit
    } else {
        color = vec4(0.2, 0.3, 0.3, 1.0);       // MISS: same teal as the left side
    }

    imageStore(img, p + ivec2(400,0), color);   // show the direction as a color
}
)";

int main() {
    // ---- 1. GPU side: OpenGL on the NVIDIA card, no window (EGL) ----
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
    std::cout << "GPU: " << glGetString(GL_RENDERER) << " | " << glGetString(GL_VERSION) << std::endl;

    // canvas + compute shader (same as your ComputeShaders project)
    unsigned int tex; glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glBindImageTexture(0, tex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
    // Framebuffer: lets vertex/fragment shaders draw INTO our texture (not the screen)
    unsigned int fbo; glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    // Depth buffer, so the cube's back faces get hidden (same idea as GL_DEPTH_TEST before)
    unsigned int rbo; glGenRenderbuffers(1, &rbo);
    glBindRenderbuffer(GL_RENDERBUFFER, rbo);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, W, H);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rbo);
    
    unsigned int cs = glCreateShader(GL_COMPUTE_SHADER);
    glShaderSource(cs, 1, &computeSrc, NULL); glCompileShader(cs);
    int ok; char log[512]; glGetShaderiv(cs, GL_COMPILE_STATUS, &ok);
    if (!ok) { glGetShaderInfoLog(cs, 512, NULL, log); std::cout << "COMPUTE SHADER ERROR:\n" << log; }
    unsigned int prog = glCreateProgram(); glAttachShader(prog, cs); glLinkProgram(prog);
    int tLoc = glGetUniformLocation(prog, "t");

    // the program is computed now
    //compile them into a program
    unsigned int vs = glCreateShader(GL_VERTEX_SHADER);
    glShaderSource(vs, 1, &vertexShaderSource, NULL); glCompileShader(vs);
    unsigned int fs = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(fs, 1, &fragmentShaderSource, NULL); glCompileShader(fs);
    unsigned int rasterProg = glCreateProgram();
    glAttachShader(rasterProg, vs); glAttachShader(rasterProg, fs); glLinkProgram(rasterProg);
     
    // need VAOand cube's data before the loop
    float vertices[] = {
    // x     y     z      r  g  b
    -0.5f,-0.5f, 0.5f,  1,0,0,   0.5f,-0.5f, 0.5f,  1,0,0,   0.5f, 0.5f, 0.5f,  1,0,0,   // front (red)
     0.5f, 0.5f, 0.5f,  1,0,0,  -0.5f, 0.5f, 0.5f,  1,0,0,  -0.5f,-0.5f, 0.5f,  1,0,0,
    -0.5f,-0.5f,-0.5f,  0,1,0,   0.5f,-0.5f,-0.5f,  0,1,0,   0.5f, 0.5f,-0.5f,  0,1,0,   // back (green)
     0.5f, 0.5f,-0.5f,  0,1,0,  -0.5f, 0.5f,-0.5f,  0,1,0,  -0.5f,-0.5f,-0.5f,  0,1,0,
    -0.5f, 0.5f, 0.5f,  0,0,1,  -0.5f, 0.5f,-0.5f,  0,0,1,  -0.5f,-0.5f,-0.5f,  0,0,1,   // left (blue)
    -0.5f,-0.5f,-0.5f,  0,0,1,  -0.5f,-0.5f, 0.5f,  0,0,1,  -0.5f, 0.5f, 0.5f,  0,0,1,
     0.5f, 0.5f, 0.5f,  1,1,0,   0.5f, 0.5f,-0.5f,  1,1,0,   0.5f,-0.5f,-0.5f,  1,1,0,   // right (yellow)
     0.5f,-0.5f,-0.5f,  1,1,0,   0.5f,-0.5f, 0.5f,  1,1,0,   0.5f, 0.5f, 0.5f,  1,1,0,
    -0.5f,-0.5f,-0.5f,  1,0,1,   0.5f,-0.5f,-0.5f,  1,0,1,   0.5f,-0.5f, 0.5f,  1,0,1,   // bottom (pink)
     0.5f,-0.5f, 0.5f,  1,0,1,  -0.5f,-0.5f, 0.5f,  1,0,1,  -0.5f,-0.5f,-0.5f,  1,0,1,
    -0.5f, 0.5f,-0.5f,  0,1,1,   0.5f, 0.5f,-0.5f,  0,1,1,   0.5f, 0.5f, 0.5f,  0,1,1,   // top (cyan)
     0.5f, 0.5f, 0.5f,  0,1,1,  -0.5f, 0.5f, 0.5f,  0,1,1,  -0.5f, 0.5f,-0.5f,  0,1,1,
    };
    // VAO/VBO same way we wrote in camera 
    unsigned int VAO; glGenVertexArrays(1, &VAO); glBindVertexArray(VAO);
    unsigned int VBO; glGenBuffers(1, &VBO); glBindBuffer(GL_ARRAY_BUFFER, VBO);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)0);                    // slot 0: position
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)(3 * sizeof(float)));  // slot 1: color
    glEnableVertexAttribArray(1);

    //2. Screen side ->  a plain X11 window (travels over ssh -Y to XQuartz)
    Display* x = XOpenDisplay(NULL);
    if (!x) { std::cout << "No X display. Connect with: ssh -Y csil-gpu\n"; return -1; }
    Window win = XCreateSimpleWindow(x, DefaultRootWindow(x), 0, 0, W, H, 0, 0, 0);
    XStoreName(x, win, "Left: raster (vertex+fragment) | Right: ray tracing (compute)");
    XSelectInput(x, win, KeyPressMask);
    Atom closeMsg = XInternAtom(x, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(x, win, &closeMsg, 1);
    XMapWindow(x, win);
    GC gc = DefaultGC(x, DefaultScreen(x));
    std::vector<unsigned char> rgba(W * H * 4), bgrx(W * H * 4);
    XImage* image = XCreateImage(x, DefaultVisual(x, DefaultScreen(x)), 24, ZPixmap, 0,
                                 (char*)bgrx.data(), W, H, 32, 0);

    auto start = std::chrono::steady_clock::now();
    bool running = true;
    while (running) {
        while (XPending(x)) {                        // ESC or the close button quits
            XEvent e; XNextEvent(x, &e);
            if (e.type == KeyPress && XLookupKeysym(&e.xkey, 0) == XK_Escape) running = false;
            if (e.type == ClientMessage && (Atom)e.xclient.data.l[0] == closeMsg) running = false;
        }
        float t = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();

        // ---- LEFT HALF: vertex + fragment shaders draw the cube ----
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, 400, H);                       // only draw in the left 400 pixels
        glEnable(GL_DEPTH_TEST);
        glClearColor(0.2f, 0.3f, 0.3f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        glUseProgram(rasterProg);
        glm::mat4 model = glm::rotate(glm::mat4(1.0f), t, glm::vec3(1.0f, 0.5f, 0.0f));
        glm::mat4 view  = glm::lookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        glm::mat4 projection = glm::perspective(glm::radians(45.0f), 400.0f / 600.0f, 0.1f, 100.0f);
        glUniformMatrix4fv(glGetUniformLocation(rasterProg, "model"), 1, GL_FALSE, glm::value_ptr(model));
        glUniformMatrix4fv(glGetUniformLocation(rasterProg, "view"), 1, GL_FALSE, glm::value_ptr(view));
        glUniformMatrix4fv(glGetUniformLocation(rasterProg, "projection"), 1, GL_FALSE, glm::value_ptr(projection));
        glBindVertexArray(VAO);
        glDrawArrays(GL_TRIANGLES, 0, 36);
        glMemoryBarrier(GL_ALL_BARRIER_BITS);           // cube finished before the compute shader starts

        // ---- RIGHT HALF: compute shader ray-traces the sphere (your existing code below) ----

        glUseProgram(prog);                          // GPU paints the frame
        glUniform1f(tLoc, t);
        glUniformMatrix4fv(glGetUniformLocation(prog, "model"), 1, GL_FALSE, glm::value_ptr(model)); // added to have cube in raytracing
        glDispatchCompute(400 / 8, H / 8, 1); 
        glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
        

        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());   // GPU -> CPU
        for (int y = 0; y < H; y++)                  // flip rows + RGBA -> BGRX for X11
            for (int i = 0; i < W; i++) {
                unsigned char* s = &rgba[((H - 1 - y) * W + i) * 4];
                unsigned char* d = &bgrx[(y * W + i) * 4];
                d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = 0;
            }
        XPutImage(x, win, gc, image, 0, 0, 0, 0, W, H);   // send the picture to your Mac
        XFlush(x);
    }
    image->data = NULL; XDestroyImage(image);
    XCloseDisplay(x);
}
