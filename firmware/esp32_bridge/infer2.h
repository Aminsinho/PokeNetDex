// Inferencia INT8 generica del clasificador v2 (sin dependencias de Arduino, se
// puede probar en el PC). Capas conv 3x3 stride 2 + ReLU descritas por PV2_L,
// cabeza densa (aplanada o con promedio global). Entrada: 64x64 RGB uint8 en
// planos (CHW), tal cual (zero=128, escala 1/127.5).
#pragma once
#include <stdint.h>
#include <math.h>
#include <string.h>
#include "model_v2.h"

#pragma GCC push_options
#pragma GCC optimize("O3")

// 'pad' necesita ic*(iw+2)^2 bytes. El relleno vale iz; la correccion iz*sum(w)
// hace que el resultado sea identico a rellenar con ceros en (q - iz).
static void pnPrep(const uint8_t* in, uint8_t* pad, const PnLayer& L) {
  const int iw = L.iw, pw = iw + 2, plane = pw * pw;
  for (int c = 0; c < L.ic; ++c) {
    uint8_t* d = pad + c * plane;
    memset(d, L.iz, plane);
    const uint8_t* s = in + c * iw * iw;
    for (int y = 0; y < iw; ++y) memcpy(d + (y + 1) * pw + 1, s + y * iw, iw);
  }
}

// Canales de salida [oLo, oHi) (pares). Lee 'pad' (ya preparado) y escribe filas disjuntas de 'out'.
static void pnConvRange(uint8_t* out, const uint8_t* pad, const PnLayer& L, int oLo, int oHi) {
  const int iw = L.iw, pw = iw + 2, ow = iw / 2, plane = pw * pw;
  // Micro-nucleo 2 canales x 2 pixeles: cada carga de entrada/peso se reutiliza en 2 MAC.
  // (oc y ow son siempre pares en estas redes.)
  const int icN = L.ic;
  for (int o = oLo; o < oHi; o += 2) {
    const int8_t* w0 = L.w + o * icN * 9;
    const int8_t* w1 = w0 + icN * 9;
    const float ws0 = L.ws[o], ws1 = L.ws[o + 1], bi0 = L.bias[o], bi1 = L.bias[o + 1];
    const int32_t corr0 = L.iz * L.wsum[o], corr1 = L.iz * L.wsum[o + 1];
    uint8_t* out0 = out + o * ow * ow;
    uint8_t* out1 = out0 + ow * ow;
    for (int oy = 0; oy < ow; ++oy) {
      for (int ox = 0; ox < ow; ox += 2) {
        int32_t a00 = 0, a01 = 0, a10 = 0, a11 = 0;  // [canal][pixel]
        const uint8_t* base = pad + oy * 2 * pw + ox * 2;
        const int8_t* k0 = w0;
        const int8_t* k1 = w1;
        for (int c = 0; c < icN; ++c) {
          const uint8_t* p = base + c * plane;
          // fila ky: pixeles ox -> columnas 0,1,2 ; pixel ox+1 -> columnas 2,3,4
          for (int ky = 0; ky < 3; ++ky) {
            const uint8_t* r = p + ky * pw;
            const int8_t* q0 = k0 + ky * 3;
            const int8_t* q1 = k1 + ky * 3;
            const int i0 = r[0], i1 = r[1], i2 = r[2], i3 = r[3], i4 = r[4];
            const int s0 = q0[0], s1 = q0[1], s2 = q0[2];
            const int t0 = q1[0], t1 = q1[1], t2 = q1[2];
            a00 += i0 * s0 + i1 * s1 + i2 * s2;
            a01 += i2 * s0 + i3 * s1 + i4 * s2;
            a10 += i0 * t0 + i1 * t1 + i2 * t2;
            a11 += i2 * t0 + i3 * t1 + i4 * t2;
          }
          k0 += 9; k1 += 9;
        }
        a00 -= corr0; a01 -= corr0; a10 -= corr1; a11 -= corr1;
        const float m0 = L.is * ws0, m1 = L.is * ws1;
        float r00 = (float)a00 * m0 + bi0, r01 = (float)a01 * m0 + bi0;
        float r10 = (float)a10 * m1 + bi1, r11 = (float)a11 * m1 + bi1;
        const int idx = oy * ow + ox;
#define PN_Q(R, DST) { if ((R) < 0) (R) = 0; int q = (int)lroundf((R) / L.os) + L.oz; DST = (uint8_t)(q < 0 ? 0 : (q > 255 ? 255 : q)); }
        PN_Q(r00, out0[idx]); PN_Q(r01, out0[idx + 1]);
        PN_Q(r10, out1[idx]); PN_Q(r11, out1[idx + 1]);
      }
    }
  }
}

// Segundo nucleo opcional (lo aporta el .ino): pnRunOther lanza fn(arg) en el otro nucleo y
// pnWaitOther espera a que termine. Sin hook (PC) todo corre en el hilo actual.
typedef void (*PnJobFn)(void*);
static void (*pnRunOther)(PnJobFn, void*) = nullptr;
static void (*pnWaitOther)() = nullptr;

struct PnConvJob { uint8_t* out; const uint8_t* pad; const PnLayer* L; int lo, hi; };
static void pnConvJobFn(void* a) { PnConvJob* j = (PnConvJob*)a; pnConvRange(j->out, j->pad, *j->L, j->lo, j->hi); }

struct PnFcJob { const uint8_t* cur; const int32_t* gap; float* sc; int lo, hi; };
static void pnFcRange(const uint8_t* cur, const int32_t* gapSum, float* scores, int lo, int hi) {
  const float scale = PV2_GAP ? PV2_FC_SCALE / (float)PV2_FEAT_HW : PV2_FC_SCALE;
  for (int o = lo; o < hi; ++o) {
    const int8_t* wr = PV2_WF + o * PV2_FEAT;
    int32_t acc = 0;
    if (PV2_GAP) { for (int i = 0; i < PV2_FEAT; ++i) acc += gapSum[i] * wr[i]; }
    else { for (int i = 0; i < PV2_FEAT; ++i) acc += cur[i] * wr[i]; }
    scores[o] = (float)acc * scale * PV2_WFS[o] + PV2_BF[o];
  }
}
static void pnFcJobFn(void* a) { PnFcJob* j = (PnFcJob*)a; pnFcRange(j->cur, j->gap, j->sc, j->lo, j->hi); }

// Puntuaciones crudas (antes de la temperatura). a/b: PV2_MAXACT bytes cada uno.
static void pokeScores(const uint8_t* chw, uint8_t* a, uint8_t* b, uint8_t* pad, float* scores) {
  const uint8_t* cur = chw;
  uint8_t* bufs[2] = {a, b};
  for (int k = 0; k < PV2_NL; ++k) {
    uint8_t* dst = bufs[k & 1];
    const PnLayer& L = PV2_L[k];
    pnPrep(cur, pad, L);
    if (pnRunOther) {
      int mid = (L.oc / 2) & ~1;  // mitades pares
      PnConvJob other = {dst, pad, &L, mid, L.oc};
      pnRunOther(pnConvJobFn, &other);
      pnConvRange(dst, pad, L, 0, mid);
      pnWaitOther();
    } else {
      pnConvRange(dst, pad, L, 0, L.oc);
    }
    cur = dst;
  }
  int32_t gapSum[PV2_GAP ? PV2_FEAT_C : 1];
  if (PV2_GAP) {
    for (int c = 0; c < PV2_FEAT_C; ++c) {
      int32_t s = 0;
      for (int i = 0; i < PV2_FEAT_HW; ++i) s += cur[c * PV2_FEAT_HW + i];
      gapSum[c] = s;
    }
  }
  if (pnRunOther) {
    PnFcJob other = {cur, gapSum, scores, PV2_NCLS / 2, PV2_NCLS};
    pnRunOther(pnFcJobFn, &other);
    pnFcRange(cur, gapSum, scores, 0, PV2_NCLS / 2);
    pnWaitOther();
  } else {
    pnFcRange(cur, gapSum, scores, 0, PV2_NCLS);
  }
}

// Top-3 entre las 151 especies y probabilidad (%) de "desconocido".
static void pokeInfer(const uint8_t* chw, uint8_t* a, uint8_t* b, uint8_t* pad,
                      uint8_t ids[3], float pct[3], float* unknownPct) {
  float s[PV2_NCLS];
  pokeScores(chw, a, b, pad, s);
  float mx = s[0];
  for (int i = 1; i < PV2_NCLS; ++i) if (s[i] > mx) mx = s[i];
  float sum = 0;
  for (int i = 0; i < PV2_NCLS; ++i) { s[i] = expf((s[i] - mx) / PV2_TEMP); sum += s[i]; }
  *unknownPct = s[PV2_UNKNOWN] * 100.0f / sum;
  s[PV2_UNKNOWN] = -1;
  for (int k = 0; k < 3; ++k) {
    int best = 0;
    for (int i = 1; i < PV2_UNKNOWN; ++i) if (s[i] > s[best]) best = i;
    ids[k] = (uint8_t)best; pct[k] = s[best] * 100.0f / sum; s[best] = -1;
  }
}

#pragma GCC pop_options
