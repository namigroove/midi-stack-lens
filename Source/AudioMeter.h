#pragma once
// 音声の解析だけを集めたコード(JUCE に依存しない。tests/audio_meter_test.cpp で単体テスト)。
//   LoudnessMeter     ラウドネス(ITU-R BS.1770 の K特性。瞬間 / 短期 とその最大)
//   StereoMeter       左右の相関と、パン(左右の偏り)
//   SampleRing        オーディオスレッド → 画面へ渡す、直近の音の置き場
//   SpectrumAnalyzer  対数目盛りのスペクトラム
// オーディオスレッドで呼ぶ関数は、確保も待ちもしない。
#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace msl
{
class LoudnessMeter
{
public:
    static constexpr float kSilence = -100.0f;  // 音がないときの値(LUFS)

    void prepare (double sampleRate);
    void process (const float* l, const float* r, int n) noexcept;

    // 最大値のリセット。画面から呼んでよい(次のブロックの頭で反映される)
    void resetMax() noexcept { resetFlag.store (true); }

    float momentary() const noexcept { return mom.load(); }
    float shortTerm() const noexcept { return st.load(); }
    float momentaryMax() const noexcept { return momMax.load(); }
    float shortTermMax() const noexcept { return stMax.load(); }

private:
    struct Biquad
    {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
        double run (double x) noexcept
        {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };

    static constexpr int kSubPerShort = 30;  // 100ms × 30 = 3秒
    static constexpr int kSubPerMomentary = 4;  // 100ms × 4 = 400ms

    Biquad shelf[2], hp[2];
    int subLen = 4800;
    int subCount = 0;
    double subSum = 0.0;
    std::array<double, kSubPerShort> ring {};
    int ringPos = 0;
    int ringFill = 0;

    std::atomic<float> mom { kSilence }, st { kSilence }, momMax { kSilence }, stMax { kSilence };
    std::atomic<bool> resetFlag { false };
};

class StereoMeter
{
public:
    void prepare (double sampleRate);
    void process (const float* l, const float* r, int n) noexcept;

    float correlation() const noexcept { return corr.load(); }  // -1(逆相) .. +1(同相)
    float balance() const noexcept { return bal.load(); }       // -1(左) .. +1(右)

private:
    double alpha = 0.001;
    double sLL = 0.0, sRR = 0.0, sLR = 0.0;
    std::atomic<float> corr { 0.0f }, bal { 0.0f };
};

// 直近の音(L/R)を、オーディオスレッドが書き、画面が読む。
// 読んでいる最中に書き換わることがあるが、波形の表示には影響しない程度。
class SampleRing
{
public:
    static constexpr int kSize = 1 << 15;

    void write (const float* l, const float* r, int n) noexcept;
    // 最新の n サンプルを 古い→新しい の順でコピー(n <= kSize)。足りない分は 0
    void copyLatest (float* l, float* r, int n) const noexcept;

private:
    std::array<float, kSize> bufL {}, bufR {};
    std::atomic<uint64_t> head { 0 };
};

class SpectrumAnalyzer
{
public:
    static constexpr int kFft = 4096;

    SpectrumAnalyzer();

    // mono は kFft サンプル。出力は dBFS(正弦波の振幅 1.0 で 0 dB)を、
    // fMin〜fMax の対数目盛りに bins 個に並べたもの
    void analyse (const float* mono, double sampleRate, float* outDb, int bins, float fMin = 20.0f,
                  float fMax = 20000.0f);

private:
    void fft();

    std::vector<float> window, re, im, mag, cosTab, sinTab;
    std::vector<int> rev;
};

// 画面(MidiStackView)が読む、音の解析ひとまとめ。
// ライブではプラグインが、動画の書き出しでは WAV から、同じものを埋める
struct AudioAnalysis
{
    SampleRing ring;
    LoudnessMeter loudness;
    StereoMeter stereo;
};

// 瞬間値の LUFS → 画面用の文字("-14.2" / "--")
inline bool lufsIsSilent (float v) { return v <= LoudnessMeter::kSilence + 0.01f; }
}  // namespace msl
