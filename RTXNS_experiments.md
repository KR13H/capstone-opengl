# RTXNS experiments: SimpleTraining (NVIDIA logo)

Run on CSIL, NVIDIA RTX 2000 Ada, Vulkan + cooperative vectors.
File changed: `RTXNS/samples/SimpleTraining/NetworkConfig.h`

## 1. Learning rate (network: 64 neurons x 4 layers)

| BASE_LEARNING_RATE | Result | Why |
|---|---|---|
| 0.0001 | Very blurry | Steps too small, so it learns too slowly |
| 0.001 (default) | Good | Balanced |
| 0.01 | Sharper | Bigger steps, so it learns faster |
| 0.1 | Network output disappears | Steps too big, so training diverges |

## 2. Network size (learning rate 0.001)

| Neurons x Layers | Result | Why |
|---|---|---|
| 64 x 4 (default) | Good | Baseline |
| 16 x 4 | Ugly, loses detail | Too few neurons to store fine detail |
| 64 x 1 | Very blurry | Depth matters: one layer can't combine simple patterns into complex ones |
| 32 x 16 | Error: "Too many layers - 17 > 8" | Library limit is 8 layers including input/output |
| 32 x 6 | Very good | Extra depth helped more than width |
| 64 x 6 | Sharp, yellow artifact inside the "A" | Network learns a color formula over (x, y); it blends colors near sharp edges |

## Takeaways
- Learning rate controls step size: too small is slow, too big diverges.
- Depth (layers) mattered more than width (neurons) for detail.
- The network approximates the image as a function, which can cause artifacts at sharp edges.

## 3. Loss function (line 120 of SimpleTraining_Training.slang)

| Loss | Gradient | Result |
|---|---|---|
| L2 (default) | 2 × error | Fast: cartoon-like logo early, then sharp |
| L1 | sign(error) | Much slower at first; after ~80 s just as accurate |