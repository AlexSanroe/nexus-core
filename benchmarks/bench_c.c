#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
static double now_ms(void) {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}
#else
#include <time.h>
static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}
#endif

static int count_primes(int limit) {
    int cnt = 0;
    for (int n = 2; n <= limit; n++) {
        int is_p = 1;
        for (int d = 2; d * d <= n && is_p; d++) {
            if (n % d == 0) is_p = 0;
        }
        if (is_p) cnt++;
    }
    return cnt;
}

int main(void) {
    double t0 = now_ms();
    int pc = count_primes(100000);
    double t_primes = now_ms() - t0;
    if (pc != 9592) return 1;

    const int N = 4000000;
    double *va = (double *)malloc((size_t)N * sizeof(double));
    double *vb = (double *)malloc((size_t)N * sizeof(double));
    for (int i = 0; i < N; i++) { va[i] = 1.5; vb[i] = 2.0; }
    double t1 = now_ms();
    double dp = 0.0;
    for (int i = 0; i < N; i++) dp += va[i] * vb[i];
    double t_dot = now_ms() - t1;
    if (dp < 11999999.0 || dp > 12000001.0) return 2;

    const int M = 512;
    double *ma = (double *)malloc((size_t)M * M * sizeof(double));
    double *mb = (double *)malloc((size_t)M * M * sizeof(double));
    double *mc = (double *)calloc((size_t)M * M, sizeof(double));
    for (int i = 0; i < M * M; i++) { ma[i] = 1.0; mb[i] = 2.0; }
    double t2 = now_ms();
    for (int i = 0; i < M; i++) {
        for (int k = 0; k < M; k++) {
            double aik = ma[i * M + k];
            double *crow = &mc[i * M];
            double *brow = &mb[k * M];
            for (int j = 0; j < M; j++) crow[j] += aik * brow[j];
        }
    }
    double t_mm = now_ms() - t2;
    if (mc[0] < 1023.9 || mc[0] > 1024.1) return 3;

    printf("{\"lang\":\"C (gcc -O3 -march=native, 1T)\",\"primes_ms\":%.4f,\"dot4m_ms\":%.4f,\"matmul512_ms\":%.4f}\n",
           t_primes, t_dot, t_mm);
    free(va); free(vb); free(ma); free(mb); free(mc);
    return 0;
}