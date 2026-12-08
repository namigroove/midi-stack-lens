#include "PluginProcessor.h"

#include <cmath>

#include "PluginEditor.h"

namespace
{
juce::StringArray items (std::initializer_list<const char*> list)
{
    juce::StringArray a;
    for (auto* s : list)
        a.add (juce::String::fromUTF8 (s));
    return a;
}

std::unique_ptr<juce::AudioParameterChoice> choice (const char* id, const char* name,
                                                    std::initializer_list<const char*> list, int def)
{
    return std::make_unique<juce::AudioParameterChoice> (
        juce::ParameterID { id, 1 }, juce::String::fromUTF8 (name), items (list), def,
        juce::AudioParameterChoiceAttributes().withAutomatable (false));
}
}  // namespace

juce::AudioProcessorValueTreeState::ParameterLayout MidiStackLensProcessor::createLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    layout.add (choice ("notation", "音名の表記", { "表記 CDE", "表記 ドレミ" }, 0));
    layout.add (choice ("accidental", "臨時記号", { "♭ (G♭)", "♯ (F♯)" }, 0));
    layout.add (choice ("key", "キー(移調楽器)",
                        { "キー C", "キー D♭", "キー D", "キー E♭", "キー E", "キー F",
                          "キー G♭", "キー G", "キー A♭", "キー A", "キー B♭", "キー B" }, 0));
    layout.add (choice ("keyLabels", "鍵盤の音名", { "音名 Cだけ", "音名 全部", "音名 なし" }, 0));
    layout.add (choice ("range", "鍵盤の範囲", { "鍵盤 88", "鍵盤 61", "鍵盤 49", "鍵盤 37" }, 0));
    layout.add (choice ("window", "履歴の長さ", { "履歴 2拍", "履歴 4拍", "履歴 8拍", "履歴 16拍" }, 2));
    layout.add (choice ("colorMode", "色の付け方", { "色 役割", "色 音名", "色 強さ", "色 スケール" }, 0));
    layout.add (choice ("theme", "テーマ", { "テーマ ライト", "テーマ ダーク" }, 0));

    layout.add (std::make_unique<juce::AudioParameterBool> (
        juce::ParameterID { "degrees", 1 }, juce::String::fromUTF8 ("度数"), true,
        juce::AudioParameterBoolAttributes().withAutomatable (false)));
    layout.add (std::make_unique<juce::AudioParameterBool> (
        juce::ParameterID { "chordHistory", 1 }, juce::String::fromUTF8 ("コード履歴"), true,
        juce::AudioParameterBoolAttributes().withAutomatable (false)));

    layout.add (std::make_unique<juce::AudioParameterBool> (
        juce::ParameterID { "scaleHint", 1 }, juce::String::fromUTF8 ("スケール"), true,
        juce::AudioParameterBoolAttributes().withAutomatable (false)));

    // 音を出力へ素通しするか。切ると、入ってきた音は測るだけで、出力は無音にする
    // (REAPER のインストゥルメントのように、ホストが入力の音を出力へ足す場合に、音が2倍になるのを避ける)
    layout.add (std::make_unique<juce::AudioParameterBool> (
        juce::ParameterID { "passthrough", 1 }, juce::String::fromUTF8 ("音を通す"), true,
        juce::AudioParameterBoolAttributes().withAutomatable (false)));

    // 録音をDAWの再生・停止に連動させる
    layout.add (std::make_unique<juce::AudioParameterBool> (
        juce::ParameterID { "recFollow", 1 }, juce::String::fromUTF8 ("録音を再生に連動"), true,
        juce::AudioParameterBoolAttributes().withAutomatable (false)));

    return layout;
}

MidiStackLensProcessor::MidiStackLensProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "STATE", createLayout())
{
    for (auto& v : heldVel)
        v.store (0);

    pRecFollow = apvts.getRawParameterValue ("recFollow");
    pPassthrough = apvts.getRawParameterValue ("passthrough");

    audio.loudness.prepare (44100.0);
    audio.stereo.prepare (44100.0);
}

void MidiStackLensProcessor::prepareToPlay (double sr, int)
{
    if (sr > 0.0)
        sampleRate.store (sr);

    audio.loudness.prepare (sampleRate.load());
    audio.stereo.prepare (sampleRate.load());
}

bool MidiStackLensProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto out = layouts.getMainOutputChannelSet();
    if (out != juce::AudioChannelSet::stereo() && out != juce::AudioChannelSet::mono())
        return false;

    // 音の入力は、使わない(なし)か、出力と同じ形のどちらか。音はそのまま素通しする
    const auto in = layouts.getMainInputChannelSet();
    return in.isDisabled() || in == out;
}

// 画面確認用の合成音: 4つの音を左右にちがう位置へ置いて、ゆっくり動かす + ときどきハイハット
void MidiStackLensProcessor::fillDemoAudio (juce::AudioBuffer<float>& buf)
{
    static const double freqs[4] = { 130.81, 164.81, 196.00, 246.94 };
    static const double pans[4] = { -0.85, -0.3, 0.35, 0.9 };

    const double sr = sampleRate.load();
    const double twoPi = 6.283185307179586;
    const int n = buf.getNumSamples();
    const int ch = buf.getNumChannels();

    for (int i = 0; i < n; ++i)
    {
        const double t = (double) (demoSamples + i) / sr;
        const double pluck = std::exp (-1.1 * std::fmod (t, 2.0));
        double l = 0.0, r = 0.0;

        for (int k = 0; k < 4; ++k)
        {
            const double ph = twoPi * freqs[k] * t;
            const double s = std::sin (ph + k) + 0.5 * std::sin (2.0 * ph + 2.0 * k) + 0.3 * std::sin (3.0 * ph);
            const double p = pans[k] * std::cos (twoPi * 0.12 * t + k);
            l += s * std::sqrt ((1.0 - p) * 0.5);
            r += s * std::sqrt ((1.0 + p) * 0.5);
        }

        // ハイハットは左右でちがうノイズにして、ゴニオメーターに広がりが出るようにする
        auto nextNoise = [this]
        {
            demoNoise ^= demoNoise << 13;
            demoNoise ^= demoNoise >> 17;
            demoNoise ^= demoNoise << 5;
            return (double) demoNoise / 2147483648.0 - 1.0;
        };
        const double hatEnv = std::exp (-40.0 * std::fmod (t, 0.25)) * 0.12;
        const double hatL = nextNoise() * hatEnv;
        const double hatR = nextNoise() * hatEnv;

        const double body = 0.35 + 0.65 * pluck;
        if (ch > 0)
            buf.setSample (0, i, (float) (l * 0.07 * body + hatL));
        if (ch > 1)
            buf.setSample (1, i, (float) (r * 0.07 * body + hatR));
    }
    demoSamples += n;
}

void MidiStackLensProcessor::push (MidiEvt e) noexcept
{
    const auto scope = fifo.write (1);
    if (scope.blockSize1 > 0)
        fifoBuf[(size_t) scope.startIndex1] = e;
    // いっぱいのときは捨てる(画面が止まっているだけなので問題なし)
}

bool MidiStackLensProcessor::popEvent (MidiEvt& out)
{
    const auto scope = fifo.read (1);
    if (scope.blockSize1 <= 0)
        return false;
    out = fifoBuf[(size_t) scope.startIndex1];
    return true;
}

void MidiStackLensProcessor::armRecording()
{
    {
        const juce::SpinLock::ScopedLockType lock (recLock);
        if (recState.load() != RecIdle)
            return;

        // オーディオスレッドで確保しないよう、先に容量を取っておく。
        // 前回の録音は、新しい録音が実際に始まるまで残す(待機をやめたら元に戻る)
        rec.events.reserve (kMaxRecEvents);
        rec.keys.reserve (kMaxRecKeys);
        recFull.store (false);
    }
    recState.store (RecArmed);
}

void MidiStackLensProcessor::stopRecording()
{
    const juce::SpinLock::ScopedLockType lock (recLock);
    const auto st = recState.load();
    if (st == RecRunning)
    {
        rec.duration = (double) recSamples / sampleRate.load();
        recSeconds.store (rec.duration);
    }
    recState.store (RecIdle);
}

msl::Recording MidiStackLensProcessor::copyRecording()
{
    const juce::SpinLock::ScopedLockType lock (recLock);
    return rec;
}

// recLock を持った状態で呼ぶ
void MidiStackLensProcessor::startRecordingLocked (double bpmNow, bool hostPos, double ppqNow)
{
    rec.events.clear();
    rec.keys.clear();
    rec.duration = 0.0;
    rec.startPpq = hostPos ? ppqNow : -1.0;
    rec.bpm = bpmNow;
    rec.num = tsNum.load();
    rec.den = tsDen.load();
    recSamples = 0;
    recLastKeySec = -1.0;
    recHostDriven = hostPos;
    recPrevPlaying = true;
    recSeconds.store (0.0);

    // 録音を始めた時点で押さえている音は、時刻 0 のノートオンとして入れる
    for (int n = 0; n < 128; ++n)
    {
        const auto v = heldVel[(size_t) n].load();
        if (v > 0)
            rec.events.push_back ({ 0.0, ppqNow, (uint8_t) n, v, 1 });
    }
    recState.store (RecRunning);
}

void MidiStackLensProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;

    // ---- 音: 入力がつながっているときは、そのまま素通しして横で測る。MIDIも素通し ----
    if (demoAudio.load())
        fillDemoAudio (buffer);
    else if (getTotalNumInputChannels() == 0)
        buffer.clear();  // 入力なし(出力は無音)

    if (buffer.getNumChannels() > 0 && buffer.getNumSamples() > 0)
    {
        const int n = buffer.getNumSamples();
        const float* l = buffer.getReadPointer (0);
        const float* r = buffer.getReadPointer (buffer.getNumChannels() > 1 ? 1 : 0);
        audio.ring.write (l, r, n);
        audio.loudness.process (l, r, n);
        audio.stereo.process (l, r, n);
    }

    // 素通しを切っているときは、測ったあとで出力を無音にする
    if (! demoAudio.load() && pPassthrough != nullptr && pPassthrough->load() < 0.5f)
        buffer.clear();

    // ---- 再生位置・テンポ ----
    bool gotPosition = false;
    bool isPlaying = false;
    if (auto* ph = getPlayHead())
    {
        if (auto pos = ph->getPosition())
        {
            if (auto b = pos->getBpm())
                if (*b > 20.0 && *b < 400.0)
                    bpm.store (*b);

            if (auto ts = pos->getTimeSignature())
            {
                if (ts->numerator > 0 && ts->denominator > 0)
                {
                    tsNum.store (ts->numerator);
                    tsDen.store (ts->denominator);
                }
            }

            if (auto q = pos->getPpqPosition())
            {
                ppq.store (*q);
                gotPosition = true;

                if (auto bs = pos->getPpqPositionOfLastBarStart())
                    barStartPpq.store (*bs);
                else
                    barStartPpq.store (-1.0);
            }

            isPlaying = pos->getIsPlaying();
            playing.store (isPlaying);
        }
    }

    if (! gotPosition)
    {
        ppq.store (-1.0);
        barStartPpq.store (-1.0);
        playing.store (false);
        isPlaying = false;
    }

    // ---- 録音の開始・停止の判断 ----
    const double sr = sampleRate.load();
    const double bpmNow = bpm.load();
    const double ppqBlock = gotPosition ? ppq.load() : -1.0;
    const bool follow = pRecFollow != nullptr && pRecFollow->load() > 0.5f;

    const juce::SpinLock::ScopedTryLockType recGuard (recLock);
    bool recording = false;
    if (recGuard.isLocked())
    {
        if (recState.load() == RecArmed && (! follow || ! gotPosition || isPlaying))
            startRecordingLocked (bpmNow, follow && gotPosition, ppqBlock);

        if (recState.load() == RecRunning)
        {
            if (recHostDriven && recPrevPlaying && ! isPlaying)
            {
                // DAWが止まった → 録音も止める
                rec.duration = (double) recSamples / sr;
                recSeconds.store (rec.duration);
                recState.store (RecIdle);
            }
            else
            {
                recording = true;
                recPrevPlaying = isPlaying;

                const double sec = (double) recSamples / sr;
                const bool changed = recLastKeySec < 0.0 || std::abs (recLastKey.bpm - bpmNow) > 0.01
                                     || recLastKey.num != tsNum.load() || recLastKey.den != tsDen.load()
                                     || recLastKey.playing != isPlaying;
                if ((changed || sec - recLastKeySec >= 0.05) && rec.keys.size() < kMaxRecKeys)
                {
                    recLastKey = { sec, ppqBlock, gotPosition ? barStartPpq.load() : -1.0, bpmNow,
                                   tsNum.load(), tsDen.load(), isPlaying };
                    rec.keys.push_back (recLastKey);
                    recLastKeySec = sec;
                }
            }
        }
    }

    auto recordEvent = [&] (int samplePos, uint8_t note, uint8_t vel, uint8_t kind)
    {
        if (! recording)
            return;
        if (rec.events.size() >= kMaxRecEvents)
        {
            rec.duration = (double) (recSamples + samplePos) / sr;
            recSeconds.store (rec.duration);
            recFull.store (true);
            recState.store (RecIdle);
            recording = false;
            return;
        }
        const double sec = (double) (recSamples + samplePos) / sr;
        const double q = ppqBlock >= 0.0 ? ppqBlock + (double) samplePos / sr * bpmNow / 60.0 : -1.0;
        rec.events.push_back ({ sec, q, note, vel, kind });
    };

    for (const auto meta : midi)
    {
        const auto m = meta.getMessage();

        if (m.isNoteOn())
        {
            const auto n = (size_t) juce::jlimit (0, 127, m.getNoteNumber());
            const auto v = (uint8_t) juce::jlimit (1, 127, (int) m.getVelocity());
            heldVel[n].store (v);
            push ({ (uint8_t) n, v, 1 });
            recordEvent (meta.samplePosition, (uint8_t) n, v, 1);
        }
        else if (m.isNoteOff())
        {
            const auto n = (size_t) juce::jlimit (0, 127, m.getNoteNumber());
            heldVel[n].store (0);
            push ({ (uint8_t) n, 0, 0 });
            recordEvent (meta.samplePosition, (uint8_t) n, 0, 0);
        }
        else if (m.isAllNotesOff() || m.isAllSoundOff())
        {
            for (auto& v : heldVel)
                v.store (0);
            push ({ 0, 0, 2 });
            recordEvent (meta.samplePosition, 0, 0, 2);
        }
    }

    if (recording)
    {
        recSamples += buffer.getNumSamples();
        recSeconds.store ((double) recSamples / sr);
    }
}

juce::AudioProcessorEditor* MidiStackLensProcessor::createEditor()
{
    return new MidiStackLensEditor (*this);
}

void MidiStackLensProcessor::getStateInformation (juce::MemoryBlock& dest)
{
    if (auto xml = apvts.copyState().createXml())
        copyXmlToBinary (*xml, dest);
}

void MidiStackLensProcessor::setStateInformation (const void* data, int size)
{
    if (auto xml = getXmlFromBinary (data, size))
        if (xml->hasTagName (apvts.state.getType()))
            apvts.replaceState (juce::ValueTree::fromXml (*xml));
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new MidiStackLensProcessor();
}
