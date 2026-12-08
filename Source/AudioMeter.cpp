#include "AudioMeter.h"

#include <algorithm>
#include <cmath>

namespace msl
{
namespace
{
constexpr double kPi = 3.14159265358979323846;

float toLufs (double meanSquare)
{
    if (meanSquare <= 1e-12)
        return LoudnessMeter::kSilence;
    return (float) std::max<double> (LoudnessMeter::kSilence, -0.691 + 10.0 * std::log10 (meanSquare));
}
}  // namespace

// ---- LoudnessMeter -------------------------------------------------------------------
void LoudnessMeter::prepare (double sr)
{
    if (sr < 8000.0)
        sr = 48000.0;

    // BS.1770 の K特性 = 高域をもちあげるシェルフ + 低域を削るハイパス(サンプルレートに合わせて計算)
    {
        const double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
        const double K = std::tan (kPi * f0 / sr);
        const double Vh = std::pow (10.0, G / 20.0);
        const double Vb = std::pow (Vh, 0.4996667741545416);
        const double a0 = 1.0 + K / Q + K * K;

        Biquad b;
        b.b0 = (Vh + Vb * K / Q + K * K) / a0;
        b.b1 = 2.0 * (K * K - Vh) / a0;
        b.b2 = (Vh - Vb * K / Q + K * K) / a0;
        b.a1 = 2.0 * (K * K - 1.0) / a0;
        b.a2 = (1.0 - K / Q + K * K) / a0;
        shelf[0] = shelf[1] = b;
    }
    {
        const double f0 = 38.13547087602444, Q = 0.5003270373238773;
        const double K = std::tan (kPi * f0 / sr);
        const double a0 = 1.0 + K / Q + K * K;

        Biquad b;
        b.b0 = 1.0;
        b.b1 = -2.0;
        b.b2 = 1.0;
        b.a1 = 2.0 * (K * K - 1.0) / a0;
        b.a2 = (1.0 - K / Q + K * K) / a0;
        hp[0] = hp[1] = b;
    }

    subLen = std::max (1, (int) std::lround (sr * 0.1));
    subCount = 0;
    subSum = 0.0;
    ring.fill (0.0);
    ringPos = 0;
    ringFill = 0;
    mom.store (kSilence);
    st.store (kSilence);
    momMax.store (kSilence);
    stMax.store (kSilence);
}

void LoudnessMeter::process (const float* l, const float* r, int n) noexcept
{
    if (resetFlag.exchange (false))
    {
        momMax.store (kSilence);
        stMax.store (kSilence);
    }

    for (int i = 0; i < n; ++i)
    {
        const double yl = hp[0].run (shelf[0].run ((double) l[i]));
        const double yr = hp[1].run (shelf[1].run ((double) r[i]));
        subSum += yl * yl + yr * yr;

        if (++subCount < subLen)
            continue;

        // 100ms ぶんたまった
        ring[(size_t) ringPos] = subSum / (double) subLen;
        ringPos = (ringPos + 1) % kSubPerShort;
        ringFill = std::min (ringFill + 1, kSubPerShort);
        subSum = 0.0;
        subCount = 0;

        auto meanOfLatest = [this] (int count)
        {
            double s = 0.0;
            for (int k = 1; k <= count; ++k)
                s += ring[(size_t) ((ringPos - k + kSubPerShort * 2) % kSubPerShort)];
            return s / (double) count;
        };

        // 瞬間 = 直近400ms(たまるまでは表示しない)。短期 = 直近3秒(たまるまでは、あるぶんの平均)
        if (ringFill >= kSubPerMomentary)
        {
            const float m = toLufs (meanOfLatest (kSubPerMomentary));
            const float s = toLufs (meanOfLatest (std::min (ringFill, kSubPerShort)));
            mom.store (m);
            st.store (s);
            if (m > momMax.load())
                momMax.store (m);
            if (s > stMax.load())
                stMax.store (s);
        }
    }
}

// ---- StereoMeter ---------------------------------------------------------------------
void StereoMeter::prepare (double sr)
{
    if (sr < 8000.0)
        sr = 48000.0;
    alpha = 1.0 - std::exp (-1.0 / (0.3 * sr));  // 約300msで追従
    sLL = sRR = sLR = 0.0;
    corr.store (0.0f);
    bal.store (0.0f);
}

void StereoMeter::process (const float* l, const float* r, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        const double a = l[i], b = r[i];
        sLL += alpha * (a * a - sLL);
        sRR += alpha * (b * b - sRR);
        sLR += alpha * (a * b - sLR);
    }

    // 無音のあいだは、最後の値のまま
    const double denom = std::sqrt (sLL * sRR);
    if (denom > 1e-9)
        corr.store ((float) std::clamp (sLR / denom, -1.0, 1.0));

    const double rl = std::sqrt (sLL), rr = std::sqrt (sRR);
    if (rl + rr > 1e-4)
        bal.store ((float) std::clamp ((rr - rl) / (rr + rl), -1.0, 1.0));
}

// ---- SampleRing ----------------------------------------------------------------------
void SampleRing::write (const float* l, const float* r, int n) noexcept
{
    const uint64_t h = head.load (std::memory_order_relaxed);
    for (int i = 0; i < n; ++i)
    {
        const size_t idx = (size_t) ((h + (uint64_t) i) & (uint64_t) (kSize - 1));
        bufL[idx] = l[i];
        bufR[idx] = r[i];
    }
    head.store (h + (uint64_t) n, std::memory_order_release);
}

void SampleRing::copyLatest (float* l, float* r, int n) const noexcept
{
    n = std::min (n, kSize);
    const int64_t h = (int64_t) head.load (std::memory_order_acquire);
    for (int i = 0; i < n; ++i)
    {
        const int64_t pos = h - n + i;
        if (pos < 0)
        {
            l[i] = 0.0f;
            r[i] = 0.0f;
        }
        else
        {
            const size_t idx = (size_t) (pos & (kSize - 1));
            l[i] = bufL[idx];
            r[i] = bufR[idx];
        }
    }
}

// ---- SpectrumAnalyzer ----------------------------------------------------------------
SpectrumAnalyzer::SpectrumAnalyzer()
    : window ((size_t) kFft), re ((size_t) kFft), im ((size_t) kFft), mag ((size_t) kFft / 2 + 1),
      cosTab ((size_t) kFft / 2), sinTab ((size_t) kFft / 2), rev ((size_t) kFft)
{
    for (int i = 0; i < kFft; ++i)
        window[(size_t) i] = (float) (0.5 - 0.5 * std::cos (2.0 * kPi * i / kFft));  // Hann

    for (int i = 0; i < kFft / 2; ++i)
    {
        cosTab[(size_t) i] = (float) std::cos (2.0 * kPi * i / kFft);
        sinTab[(size_t) i] = (float) -std::sin (2.0 * kPi * i / kFft);
    }

    int bits = 0;
    while ((1 << bits) < kFft)
        ++bits;
    for (int i = 0; i < kFft; ++i)
    {
        int x = i, y = 0;
        for (int b = 0; b < bits; ++b)
        {
            y = (y << 1) | (x & 1);
            x >>= 1;
        }
        rev[(size_t) i] = y;
    }
}

void SpectrumAnalyzer::fft()
{
    for (int i = 0; i < kFft; ++i)
    {
        const int j = rev[(size_t) i];
        if (j > i)
        {
            std::swap (re[(size_t) i], re[(size_t) j]);
            std::swap (im[(size_t) i], im[(size_t) j]);
        }
    }

    for (int len = 2; len <= kFft; len <<= 1)
    {
        const int half = len / 2, step = kFft / len;
        for (int s = 0; s < kFft; s += len)
        {
            for (int k = 0; k < half; ++k)
            {
                const float wr = cosTab[(size_t) (k * step)], wi = sinTab[(size_t) (k * step)];
                const size_t a = (size_t) (s + k), b = (size_t) (s + k + half);
                const float tr = re[b] * wr - im[b] * wi;
                const float ti = re[b] * wi + im[b] * wr;
                re[b] = re[a] - tr;
                im[b] = im[a] - ti;
                re[a] += tr;
                im[a] += ti;
            }
        }
    }
}

void SpectrumAnalyzer::analyse (const float* mono, double sr, float* outDb, int bins, float fMin, float fMax)
{
    for (int i = 0; i < kFft; ++i)
    {
        re[(size_t) i] = mono[i] * window[(size_t) i];
        im[(size_t) i] = 0.0f;
    }
    fft();

    // 振幅 1.0 の正弦波が 0 dB になるように揃える(Hann の窓の分で N/4)
    const float norm = 4.0f / (float) kFft;
    for (int k = 0; k <= kFft / 2; ++k)
    {
        const float m = std::sqrt (re[(size_t) k] * re[(size_t) k] + im[(size_t) k] * im[(size_t) k]) * norm;
        mag[(size_t) k] = 20.0f * std::log10 (std::max (m, 1e-6f));
    }

    const double binHz = sr / kFft;
    const int maxK = kFft / 2 - 1;
    const double ratio = (double) fMax / (double) fMin;

    for (int i = 0; i < bins; ++i)
    {
        const double fLo = fMin * std::pow (ratio, (double) i / bins);
        const double fHi = fMin * std::pow (ratio, (double) (i + 1) / bins);
        if (fLo >= sr * 0.5)
        {
            outDb[i] = -120.0f;
            continue;
        }

        const double pLo = fLo / binHz, pHi = fHi / binHz;
        if (pHi - pLo < 1.0)
        {
            // 低い音域: FFT の目盛りより細かいので、まわりの2点から補間
            const double c = std::clamp ((pLo + pHi) * 0.5, 1.0, (double) maxK - 1.0);
            const int k0 = (int) c;
            const float t = (float) (c - k0);
            outDb[i] = mag[(size_t) k0] * (1.0f - t) + mag[(size_t) k0 + 1] * t;
        }
        else
        {
            const int k0 = std::clamp ((int) std::floor (pLo + 0.5), 1, maxK);
            const int k1 = std::clamp ((int) std::floor (pHi + 0.5), k0, maxK);
            float best = -120.0f;
            for (int k = k0; k <= k1; ++k)
                best = std::max (best, mag[(size_t) k]);
            outDb[i] = best;
        }
    }
}
}  // namespace msl
