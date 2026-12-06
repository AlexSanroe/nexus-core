const { performance } = require("perf_hooks");

function countPrimes(limit) {
    let cnt = 0;
    for (let n = 2; n <= limit; n++) {
        let isP = 1;
        for (let d = 2; d * d <= n && isP; d++) {
            if (n % d === 0) isP = 0;
        }
        if (isP) cnt++;
    }
    return cnt;
}

countPrimes(200);
let t0 = performance.now();
const pc = countPrimes(100000);
const tPrimes = performance.now() - t0;
if (pc !== 9592) process.exit(1);

const N = 4000000;
const va = new Float64Array(N).fill(1.5);
const vb = new Float64Array(N).fill(2.0);
let t1 = performance.now();
let dp = 0.0;
for (let i = 0; i < N; i++) dp += va[i] * vb[i];
const tDot = performance.now() - t1;
if (dp < 11999999.0 || dp > 12000001.0) process.exit(2);

const M = 512;
const ma = new Float64Array(M * M).fill(1.0);
const mb = new Float64Array(M * M).fill(2.0);
const mc = new Float64Array(M * M);
let t2 = performance.now();
for (let i = 0; i < M; i++) {
    const iOff = i * M;
    for (let k = 0; k < M; k++) {
        const aik = ma[iOff + k];
        const kOff = k * M;
        for (let j = 0; j < M; j++) mc[iOff + j] += aik * mb[kOff + j];
    }
}
const tMm = performance.now() - t2;
if (mc[0] < 1023.9 || mc[0] > 1024.1) process.exit(3);

console.log(JSON.stringify({ lang: "Node.js (" + process.version + ")", primes_ms: tPrimes, dot4m_ms: tDot, matmul512_ms: tMm }));