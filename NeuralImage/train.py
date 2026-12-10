# train.py - teach a small neural network to remember a photo
#
# The network is a function:   (x, y) of a pixel  ->  (r, g, b) color
# We train it by showing it the real photo and nudging its weights until its colors match.
# Then we save the weights to weights.bin, and the GPU program (main.cpp) evaluates the network.
#
# Run:  python3 train.py photo.jpg
import sys
import os
import numpy as np
from PIL import Image

PHOTO = sys.argv[1] if len(sys.argv) > 1 else "photo.jpg"
W, H = 96, 128 #train on a small copy of the photo (faster)
FREQS = 6 #how many sin/cos waves per coordinate (more = finer deatils)
HIDDEN = 64 #nuerons per hidden layer
STEPS = 3000  # training rounds
LR = 0.005 # learning rate (step size)

# 1. training data: pixel position and its true color

img = Image.open(PHOTO).convert("RGB").resize((W,H))
target = np.asarray(img, dtype=np.float32).reshape(-1,3) / 255.0 #(pixels,3)
ys, xs = np.mgrid[0:H, 0:W]
uv = np.stack([(xs + 0.5) / W, 1.0 - (ys + 0.5) / H] , axis =- 1).reshape(-1,2).astype(np.float32)

# 2. turn x,y into sin/cos wave, like NeRF does (helps the network learn detail)

def encode(uv):
    feats = [uv]
    for k in range(FREQS):
        f = (2.0 ** k) * np.pi
        feats += [np.sin(f * uv), np.cos(f*uv)]
    return np.concatenate (feats, axis=-1)

    # (pixels, 2 + 4*FREQS)

X = encode(uv)
IN = X.shape[1]

#3. the network: 2 hidden layes of 64 nuerons, then 3 outputs (r, g, b)
rng = np.random.default_rng(0)
params = {
    "W1": rng.normal(0, np.sqrt(2 / IN), (IN, HIDDEN)).astype(np.float32),     "b1": np.zeros(HIDDEN, np.float32),
    "W2": rng.normal(0, np.sqrt(2 / HIDDEN), (HIDDEN, HIDDEN)).astype(np.float32), "b2": np.zeros(HIDDEN, np.float32),
    "W3": rng.normal(0, np.sqrt(1 / HIDDEN), (HIDDEN, 3)).astype(np.float32),  "b3": np.zeros(3, np.float32),
}
order = ["W1", "b1", "W2", "b2", "W3", "b3"]

m = {k: np.zeros_like(v) for k, v in params.items()}     # Adam memory
v = {k: np.zeros_like(v) for k, v in params.items()}

def forward(X, p):
    z1 = X @ p["W1"] + p["b1"];  h1 = np.maximum(z1, 0)     # layer 1 + ReLU
    z2 = h1 @ p["W2"] + p["b2"]; h2 = np.maximum(z2, 0)     # layer 2 + ReLU
    z3 = h2 @ p["W3"] + p["b3"]; out = 1 / (1 + np.exp(-z3))  # output, squashed to 0..1 (sigmoid)
    return z1, h1, z2, h2, out

# 3.5 to make everything live
def save_weights():
    with open("weights.tmp", "wb") as f:
        for k in order:
            params[k].astype(np.float32).tofile(f)
    os.replace("weights.tmp", "weights.bin")   # swap in the new file all at once

#4 Training: guess -> measure error -> pass blame back -> nudge weights
for step in range(1, STEPS + 1):
    z1, h1, z2, h2, out = forward(X, params)
    err = out - target
    loss = np.mean(err ** 2)
    # backward pass (the "blame" flowing from output back to layer 1)
    d3 = 2 * err / err.size * out * (1 - out)
    g = {"W3": h2.T @ d3, "b3": d3.sum(0)}
    d2 = (d3 @ params["W3"].T) * (z2 > 0)
    g["W2"] = h1.T @ d2; g["b2"] = d2.sum(0)
    d1 = (d2 @ params["W2"].T) * (z1 > 0)
    g["W1"] = X.T @ d1;  g["b1"] = d1.sum(0)
    for k in params:                                       # Adam update
        m[k] = 0.9 * m[k] + 0.1 * g[k]
        v[k] = 0.999 * v[k] + 0.001 * g[k] ** 2
        mh = m[k] / (1 - 0.9 ** step); vh = v[k] / (1 - 0.999 ** step)
        params[k] -= LR * mh / (np.sqrt(vh) + 1e-8)
    if step % 500 == 0 or step == 1:
        print(f"step {step:5d}   error (MSE) = {loss:.5f}")
        if step == 1 or step % 25 == 0:
            save_weights()

# 5. Save the weights for the GPU, in a fixed order 
with open("weights.bin", "wb") as f:
    for k in order:
        params[k].astype(np.float32).tofile(f)
print(f"Saved weights.bin  ({sum(params[k].size for k in order)} numbers, input size {IN})")