# Module `game.nxd`

NEXUS 1.0 Standard Library: std/game -- 2D Framebuffer Engine, Entities, Collisions & 5x7 Pixel HUD Font

## Classes

### `class Entity`

| Method | Description |
| :--- | :--- |
| `init(x, y, w, h, color)` | - |
| `step(dt)` | - |
| `hits(other)` | - |
| `draw(win_id)` | - |

### `class Game`

| Method | Description |
| :--- | :--- |
| `init(w, h, title, headless)` | - |
| `clear(col)` | - |
| `rect(x, y, w, h, col)` | - |
| `circle(x, y, r, col)` | - |
| `line(x0, y0, x1, y1, c)` | - |
| `pixel(x, y)` | - |
| `key(k)` | - |
| `mouse()` | - |
| `poll()` | - |
| `present()` | - |
| `save_bmp(p)` | - |
| `close()` | - |
| `draw_digit(x, y, d, scale, col)` | - |
| `draw_number(x, y, num_val, scale, col)` | - |

## Functions

| Signature | Description |
| :--- | :--- |
| `clamp(v, lo, hi)` | - |
| `rects_overlap(ax, ay, aw, ah, bx, by, bw, bh)` | - |
| `circles_overlap(ax, ay, ar, bx, by, br)` | - |

