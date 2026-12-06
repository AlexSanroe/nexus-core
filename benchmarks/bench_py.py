import json, sys, time, operator

def count_primes(limit):
    cnt = 0
    for n in range(2, limit + 1):
        is_p = True
        d = 2
        while d * d <= n:
            if n % d == 0:
                is_p = False
                break
            d += 1
        if is_p:
            cnt += 1
    return cnt

t0 = time.perf_counter()
pc = count_primes(100000)
t_primes = (time.perf_counter() - t0) * 1000.0
assert pc == 9592

N = 4000000
va = [1.5] * N
vb = [2.0] * N
t1 = time.perf_counter()
dp = sum(map(operator.mul, va, vb))
t_dot = (time.perf_counter() - t1) * 1000.0
assert 11999999.0 < dp < 12000001.0

t_mm = None
try:
    import numpy as np
    ma = np.ones((512, 512), dtype=np.float64)
    mb = np.full((512, 512), 2.0, dtype=np.float64)
    t2 = time.perf_counter()
    mc = ma @ mb
    t_mm = (time.perf_counter() - t2) * 1000.0
    assert 1023.9 < mc[0, 0] < 1024.1
    label = f"Python {sys.version.split()[0]} + NumPy"
except Exception:
    label = f"Python {sys.version.split()[0]} (pure)"

print(json.dumps({ "lang": label, "primes_ms": t_primes, "dot4m_ms": t_dot, "matmul512_ms": t_mm }))