# Run:  python3 train.py photo.jpg
import sys, os
import numpy as np
from PIL import Image

PHOTO = sys.argv[1] if len(sys.argv) > 1 else "photo.jpg"
W, H  = 150, 200     # train on a small copy of the photo
N     = 4000         # how many blobs
STEPS = int(os.environ.get("STEPS", 2000))        # training rounds
BATCH = 4096         # pixels checked per round (random ones, to go faster)

# ---- 1. The photo: every pixel's position (0..1) and its true colour ----
img = np.asarray(Image.open(PHOTO).convert("RGB").resize((W, H)), np.float32) / 255.0
ys, xs = np.mgrid[0:H, 0:W]
px = ((xs + 0.5) / W).ravel().astype(np.float32)     # x: 0 = left, 1 = right
py = ((ys + 0.5) / H).ravel().astype(np.float32)     # y: 0 = top,  1 = bottom
target = img.reshape(-1, 3)

# ---- 2. Start: blobs at random spots, small and round, coloured like the photo there ----
rng = np.random.default_rng(0)
pos   = rng.random((N, 2)).astype(np.float32)                        # x, y
size  = np.full((N, 2), np.log(0.7 / np.sqrt(N)), np.float32)        # log of sx, sy (log keeps size > 0)
angle = rng.uniform(0, np.pi, N).astype(np.float32)                  # rotation
ix = (pos[:, 0] * W).astype(int).clip(0, W - 1); iy = (pos[:, 1] * H).astype(int).clip(0, H - 1)
color = img[iy, ix] / 3.0                                            # about 3 blobs overlap each pixel

params = {"pos": pos, "size": size, "angle": angle, "color": color}
LR = {"pos": 0.002, "size": 0.01, "angle": 0.01, "color": 0.005}
m = {k: np.zeros_like(v) for k, v in params.items()}                 # Adam memory
v = {k: np.zeros_like(v) for k, v in params.items()}

def save():
    # order per blob: x, y, sx, sy, angle, r, g, b   (8 floats) - main.cpp reads the same order
    p = params
    out = np.concatenate([p["pos"], np.exp(p["size"]), p["angle"][:, None], p["color"]], 1)
    out.astype(np.float32).tofile("splats.tmp")
    os.replace("splats.tmp", "splats.bin")           # swap in one go, so the viewer never reads half a file

# ---- 3. Training: draw blobs -> compare with photo -> nudge every blob ----
for step in range(1, STEPS + 1):
    pick = rng.integers(0, W * H, BATCH)
    X, Y, T = px[pick], py[pick], target[pick]                         # this round's pixels

    # draw: how much does each blob cover each pixel?
    c, s = np.cos(params["angle"])[:, None], np.sin(params["angle"])[:, None]
    sx, sy = np.exp(params["size"][:, 0])[:, None], np.exp(params["size"][:, 1])[:, None]
    dx, dy = X[None, :] - params["pos"][:, 0:1], Y[None, :] - params["pos"][:, 1:2]
    u = ( c * dx + s * dy) / sx                       # pixel position in the blob's own (rotated, scaled) frame
    w = (-s * dx + c * dy) / sy
    q = u * u + w * w                                 # squared distance from blob centre
    G = np.exp(-0.5 * q) * (q < 9)                    # bell curve, cut off at 3 sizes away
    guess = G.T @ params["color"]                     # pixel colour = sum of blob colours x coverage
    err = guess - T
    loss = np.mean(err ** 2)

    # blame: how should each number change to lower the error?
    dguess = 2 * err / err.size
    g = {"color": G @ dguess}
    dq = (params["color"] @ dguess.T) * G * -0.5       # blame on each blob's distance
    du, dw = dq * 2 * u, dq * 2 * w
    g["pos"]   = np.stack([(-du * c / sx + dw * s / sy).sum(1), (-du * s / sx - dw * c / sy).sum(1)], 1)
    g["size"]  = np.stack([(-du * u).sum(1), (-dw * w).sum(1)], 1)
    g["angle"] = (du * w * sy / sx - dw * u * sx / sy).sum(1)

    for k in params:                                   # Adam update (same as NeuralImage)
        m[k] = 0.9 * m[k] + 0.1 * g[k]
        v[k] = 0.999 * v[k] + 0.001 * g[k] ** 2
        mh = m[k] / (1 - 0.9 ** step); vh = v[k] / (1 - 0.999 ** step)
        params[k] -= LR[k] * mh / (np.sqrt(vh) + 1e-8)

    if step == 1 or step % 2 == 0: save()            # viewer picks this up live
    if step == 1 or step % 200 == 0: print(f"step {step:5d}   error (MSE) = {loss:.5f}")

save()
print(f"Saved splats.bin  ({N} blobs x 8 numbers)")