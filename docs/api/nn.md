# Module `nn.nxd`

NEXUS Standard Library: std/nn -- Neural Network Framework (AVX2+FMA, SGD & Adam, Softmax, Cross-Entropy, Mini-Batch)

## Classes

### `class Dense`

Fully-connected layer backed by 256-bit AVX2+FMA tensor_matmul with SGD and Adam state

| Method | Description |
| :--- | :--- |
| `init(in_dim, out_dim, act)` | - |
| `forward(x, batch)` | Forward pass: computes act(x * W + b) |
| `backward(d_out, lr)` | Backward pass with SGD update |
| `backward_adam(d_out, lr, step, beta1, beta2, eps)` | Backward pass with Adam adaptive moment estimation |
| `to_map()` | - |

### `class Sequential`

Sequential multi-layer neural network supporting SGD, Adam, MSE, Cross-Entropy, and mini-batch training

| Method | Description |
| :--- | :--- |
| `init(layers)` | - |
| `forward(x, batch)` | - |
| `train_step(x, y, batch, lr)` | One SGD training step using MSE loss |
| `train_step_adam(x, y, batch, lr, loss_kind)` | One Adam training step supporting 'mse' or 'cross_entropy' (with row-wise softmax) |
| `fit_minibatch(x, y, total_n, in_dim, out_dim, batch_size, epochs, lr, optimizer, loss_kind)` | Mini-batch training loop across epochs using 'adam' or 'sgd' |
| `predict_classes(x, batch)` | Predict argmax class index for each sample row |
| `save(path)` | - |

## Functions

| Signature | Description |
| :--- | :--- |
| `transpose(t, rows, cols)` | Transpose a flat row-major (rows x cols) tensor into (cols x rows) |
| `softmax_rows(logits, batch, classes)` | Numerically stable row-wise softmax over (batch x classes) logits |
| `accuracy(preds, labels)` | Compute classification accuracy percentage (0.0 to 100.0) |
| `load_model(path)` | Load a saved Sequential model JSON file from disk |

