// ラウドネス・左右の相関・スペクトラム・リングバッファの単体テスト
#include "AudioMeter.h"

#include <cmath>
#include <cstdio>
#include <vector>

static int failures = 0;
#define CHECK(c) do { if (! (c)) { std::printf ("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
#define NEAR(a, b, tol) do { const double _a = (a), _b = (b); if (! (std::fabs (_a - _b) <= (tol))) { std::printf ("FAIL line %d: %s = %.4f, expected %.4f ± %.4f\n", __LINE__, #a, _a, _b, (double) (tol)); ++failures; } } while (0)

static const double kPi = 3.14159265358979323846;

static std::vector<float> sine (double freq, double amp, double sr, int n, double phase = 0.0)
{
    std::vector<float> v ((size_t) n);
    for (int i = 0; i < n; ++i)
        v[(size_t) i] = (float) (amp * std::sin (2.0 * kPi * freq * i / sr + phase));
    return v;
}

// 小さなブロックに分けて流す(実際のDAWに近づける)
template <typename F>
static void feed (const std::vector<float>& l, const std::vector<float>& r, F&& f)
{
    const int block = 480;
    for (size_t i = 0; i < l.size(); i += (size_t) block)
        f (l.data() + i, r.data() + i, (int) std::min<size_t> ((size_t) block, l.size() - i));
}

int main()
{
    const double sr = 48000.0;

    // ---- ラウドネス: 左右に -23 dBFS(ピーク)の 1kHz を入れると約 -23 LUFS ----
    {
        msl::LoudnessMeter m;
        m.prepare (sr);
        const auto s = sine (1000.0, std::pow (10.0, -23.0 / 20.0), sr, (int) sr * 5);
        feed (s, s, [&] (const float* l, const float* r, int n) { m.process (l, r, n); });
        NEAR (m.momentary(), -23.0, 0.15);
        NEAR (m.shortTerm(), -23.0, 0.15);
        NEAR (m.momentaryMax(), -23.0, 0.15);

        // 片チャンネルだけなら 3dB 低い
        msl::LoudnessMeter one;
        one.prepare (sr);
        const std::vector<float> zero (s.size(), 0.0f);
        feed (s, zero, [&] (const float* l, const float* r, int n) { one.process (l, r, n); });
        NEAR (one.momentary(), -26.0, 0.2);
    }

    // ---- ラウドネス: 音が止まると瞬間値は下がり、最大は残る。リセットで消える ----
    {
        msl::LoudnessMeter m;
        m.prepare (sr);
        const auto s = sine (1000.0, 0.5, sr, (int) sr * 2);
        const std::vector<float> silence ((size_t) sr * 2, 0.0f);
        feed (s, s, [&] (const float* l, const float* r, int n) { m.process (l, r, n); });
        const float loud = m.momentary();
        feed (silence, silence, [&] (const float* l, const float* r, int n) { m.process (l, r, n); });
        CHECK (m.momentary() < loud - 40.0f);
        NEAR (m.momentaryMax(), loud, 0.01);
        m.resetMax();
        feed (silence, silence, [&] (const float* l, const float* r, int n) { m.process (l, r, n); });
        CHECK (m.momentaryMax() < loud - 40.0f);
    }

    // ---- ラウドネス: 44.1kHz でも同じ値になる(係数がサンプルレートに追従する) ----
    {
        msl::LoudnessMeter m;
        m.prepare (44100.0);
        const auto s = sine (1000.0, std::pow (10.0, -23.0 / 20.0), 44100.0, 44100 * 3);
        feed (s, s, [&] (const float* l, const float* r, int n) { m.process (l, r, n); });
        NEAR (m.momentary(), -23.0, 0.15);
    }

    // ---- 左右の相関とパン ----
    {
        msl::StereoMeter m;
        m.prepare (sr);
        const auto s = sine (440.0, 0.5, sr, (int) sr);
        feed (s, s, [&] (const float* l, const float* r, int n) { m.process (l, r, n); });
        NEAR (m.correlation(), 1.0, 0.01);
        NEAR (m.balance(), 0.0, 0.01);

        msl::StereoMeter inv;
        inv.prepare (sr);
        std::vector<float> neg (s.size());
        for (size_t i = 0; i < s.size(); ++i)
            neg[i] = -s[i];
        feed (s, neg, [&] (const float* l, const float* r, int n) { inv.process (l, r, n); });
        NEAR (inv.correlation(), -1.0, 0.01);

        // 90度ずれた2つの正弦波は相関 0
        msl::StereoMeter quad;
        quad.prepare (sr);
        const auto c = sine (440.0, 0.5, sr, (int) sr, kPi / 2);
        feed (s, c, [&] (const float* l, const float* r, int n) { quad.process (l, r, n); });
        NEAR (quad.correlation(), 0.0, 0.05);

        // 右だけ 6dB 大きい → パンは右寄り(+1/3)
        msl::StereoMeter pan;
        pan.prepare (sr);
        const auto big = sine (440.0, 1.0, sr, (int) sr);
        const auto small = sine (440.0, 0.5, sr, (int) sr);
        feed (small, big, [&] (const float* l, const float* r, int n) { pan.process (l, r, n); });
        NEAR (pan.balance(), 1.0 / 3.0, 0.02);

        // 左だけ
        msl::StereoMeter left;
        left.prepare (sr);
        const std::vector<float> zero (s.size(), 0.0f);
        feed (s, zero, [&] (const float* l, const float* r, int n) { left.process (l, r, n); });
        NEAR (left.balance(), -1.0, 0.01);

        // 無音になっても、最後の値のまま(0 に飛ばない)
        feed (zero, zero, [&] (const float* l, const float* r, int n) { left.process (l, r, n); });
        CHECK (left.balance() < -0.9f);
    }

    // ---- リングバッファ ----
    {
        msl::SampleRing ring;
        std::vector<float> l (1000), r (1000);
        for (int i = 0; i < 1000; ++i)
        {
            l[(size_t) i] = (float) i;
            r[(size_t) i] = (float) -i;
        }
        ring.write (l.data(), r.data(), 1000);

        std::vector<float> ol (10), orr (10);
        ring.copyLatest (ol.data(), orr.data(), 10);
        CHECK (ol[0] == 990.0f && ol[9] == 999.0f);
        CHECK (orr[0] == -990.0f && orr[9] == -999.0f);

        // 書いた量より多く読むと、前を 0 で埋める
        std::vector<float> big (1500), bigR (1500);
        ring.copyLatest (big.data(), bigR.data(), 1500);
        CHECK (big[0] == 0.0f && big[499] == 0.0f && big[500] == 0.0f && big[501] == 1.0f && big[1499] == 999.0f);

        // 1周以上書いても最新が取れる
        for (int k = 0; k < 100; ++k)
            ring.write (l.data(), r.data(), 1000);
        ring.copyLatest (ol.data(), orr.data(), 10);
        CHECK (ol[9] == 999.0f && ol[0] == 990.0f);
    }

    // ---- スペクトラム: 1kHz・振幅0.5 → 約 -6 dB が 1kHz のあたりに立つ ----
    {
        msl::SpectrumAnalyzer sp;
        const int bins = 128;
        std::vector<float> db ((size_t) bins);
        const auto s = sine (1000.0, 0.5, sr, msl::SpectrumAnalyzer::kFft);
        sp.analyse (s.data(), sr, db.data(), bins);

        int best = 0;
        for (int i = 1; i < bins; ++i)
            if (db[(size_t) i] > db[(size_t) best])
                best = i;

        const double fc = 20.0 * std::pow (1000.0, (best + 0.5) / bins);
        NEAR (fc, 1000.0, 70.0);
        NEAR (db[(size_t) best], -6.0, 1.6);

        // 離れた帯域はずっと低い
        CHECK (db[10] < -60.0f);
        CHECK (db[120] < -60.0f);
    }

    // ---- スペクトラム: 100Hz(低域は補間)も正しい場所に出る ----
    {
        msl::SpectrumAnalyzer sp;
        const int bins = 128;
        std::vector<float> db ((size_t) bins);
        const auto s = sine (100.0, 1.0, sr, msl::SpectrumAnalyzer::kFft);
        sp.analyse (s.data(), sr, db.data(), bins);

        int best = 0;
        for (int i = 1; i < bins; ++i)
            if (db[(size_t) i] > db[(size_t) best])
                best = i;
        const double fc = 20.0 * std::pow (1000.0, (best + 0.5) / bins);
        NEAR (fc, 100.0, 12.0);
        CHECK (db[(size_t) best] > -4.5f);
    }

    // ---- スペクトラム: 無音は十分低い ----
    {
        msl::SpectrumAnalyzer sp;
        std::vector<float> db (64);
        const std::vector<float> z ((size_t) msl::SpectrumAnalyzer::kFft, 0.0f);
        sp.analyse (z.data(), sr, db.data(), 64);
        for (float v : db)
            CHECK (v <= -100.0f);
    }

    std::printf (failures == 0 ? "all passed\n" : "%d failed\n", failures);
    return failures == 0 ? 0 : 1;
}
