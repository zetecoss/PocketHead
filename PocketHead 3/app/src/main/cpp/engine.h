// Platform-independent guitar signal chain. No Android code here so it can be tested on a PC.
// Chain: input gain -> gate -> NAM model -> tone stack -> cab IR -> delay -> reverb -> output
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <Eigen/Dense>

#include "NAM/dsp.h"
#include "NAM/get_dsp.h"
#include "NAM/slimmable.h"

namespace ph
{
constexpr int kRate = 48000;
constexpr int kBlock = 512;
constexpr int kMaxIr = 2048;                 // ~43 ms, plenty for a guitar cab
constexpr int kRiffLen = kRate * 30;         // "riff catcher" memory
constexpr int kTunerLen = 8192;
constexpr float kPi = 3.14159265358979f;

inline float dbToGain(float db) { return std::pow(10.0f, db / 20.0f); }

enum Param
{
  INPUT_DB, GATE_DB, BASS, MIDDLE, TREBLE, OUTPUT_DB, DELAY_MIX, REVERB_MIX, DELAY_MS,
  NORMALIZE, CAB_ON, TUNER_ON, ECO, HISS,
  COMP_ON, COMP, DRIVE_ON, DRIVE, CHORUS_ON, CHORUS, TREM_ON, TREM, NUM_PARAMS
};

struct Biquad
{
  float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
  float run(float x)
  {
    const float y = b0 * x + z1;
    z1 = b1 * x - a1 * y + z2;
    z2 = b2 * x - a2 * y;
    return y;
  }
  void set(float B0, float B1, float B2, float A0, float A1, float A2)
  {
    b0 = B0 / A0; b1 = B1 / A0; b2 = B2 / A0; a1 = A1 / A0; a2 = A2 / A0;
  }
  // RBJ cookbook filters
  void peak(float f, float q, float db)
  {
    const float A = std::pow(10.0f, db / 40.0f), w = 2 * kPi * f / kRate, al = std::sin(w) / (2 * q), c = std::cos(w);
    set(1 + al * A, -2 * c, 1 - al * A, 1 + al / A, -2 * c, 1 - al / A);
  }
  void lowpass(float f, float q)
  {
    const float w = 2 * kPi * f / kRate, al = std::sin(w) / (2 * q), c = std::cos(w);
    set((1 - c) / 2, 1 - c, (1 - c) / 2, 1 + al, -2 * c, 1 - al);
  }
  void highpass(float f)
  {
    const float w = 2 * kPi * f / kRate, al = std::sin(w) / std::sqrt(2.0f), c = std::cos(w);
    set((1 + c) / 2, -(1 + c), (1 + c) / 2, 1 + al, -2 * c, 1 - al);
  }
  void shelf(float f, float db, bool high)
  {
    const float A = std::pow(10.0f, db / 40.0f), w = 2 * kPi * f / kRate, c = std::cos(w);
    const float al = std::sin(w) / 2 * std::sqrt(2.0f), k = 2 * std::sqrt(A) * al, s = high ? -1.0f : 1.0f;
    set(A * ((A + 1) - s * (A - 1) * c + k), s * 2 * A * ((A - 1) - s * (A + 1) * c),
        A * ((A + 1) - s * (A - 1) * c - k), (A + 1) + s * (A - 1) * c + k,
        s * -2 * ((A - 1) + s * (A + 1) * c), (A + 1) + s * (A - 1) * c - k);
  }
};

// Four damped combs into two allpasses: a small, cheap, springy room.
struct Reverb
{
  struct Line
  {
    std::vector<float> b;
    size_t i = 0;
    float lp = 0;
    explicit Line(int n) : b(n, 0.0f) {}
  };
  Line c[4] = {Line(1687), Line(1601), Line(2053), Line(2251)};
  Line a[2] = {Line(347), Line(113)};
  float run(float x)
  {
    float sum = 0;
    for (auto& l : c)
    {
      const float y = l.b[l.i];
      l.lp += 0.45f * (y - l.lp);
      l.b[l.i] = x + l.lp * 0.80f;
      l.i = (l.i + 1) % l.b.size();
      sum += y;
    }
    sum *= 0.25f;
    for (auto& l : a)
    {
      const float z = l.b[l.i];
      const float y = z - 0.5f * sum;
      l.b[l.i] = sum + 0.5f * y;
      l.i = (l.i + 1) % l.b.size();
      sum = y;
    }
    return sum;
  }
};

// Reads mono/stereo PCM16/24/32 or float32 WAV (first channel), resampled to 48 kHz.
inline std::vector<float> readIrWav(const std::string& path)
{
  std::ifstream f(path, std::ios::binary);
  if (!f) throw std::runtime_error("can't open the file");
  std::vector<uint8_t> d;
  char tmp[4096];
  while (f.read(tmp, sizeof tmp) || f.gcount() > 0)
  {
    d.insert(d.end(), tmp, tmp + f.gcount());
    if (d.size() > 8u * 1024 * 1024) throw std::runtime_error("file too big for a cab IR");
  }
  auto u16 = [&](size_t p) { return uint32_t(d[p]) | uint32_t(d[p + 1]) << 8; };
  auto u32 = [&](size_t p) { return u16(p) | u16(p + 2) << 16; };
  if (d.size() < 44 || std::memcmp(d.data(), "RIFF", 4) || std::memcmp(d.data() + 8, "WAVE", 4))
    throw std::runtime_error("not a WAV file");
  uint32_t format = 0, channels = 0, rate = 0, bits = 0;
  size_t data = 0, dataLen = 0;
  for (size_t p = 12; p + 8 <= d.size();)
  {
    const size_t len = u32(p + 4), body = p + 8, avail = d.size() - body;
    if (!std::memcmp(&d[p], "fmt ", 4) && len >= 16 && avail >= 16)
    {
      format = u16(body); channels = u16(body + 2); rate = u32(body + 4); bits = u16(body + 14);
      if (format == 0xFFFE && len >= 26 && avail >= 26) format = u16(body + 24);
    }
    else if (!std::memcmp(&d[p], "data", 4))
    {
      data = body;
      dataLen = std::min(len, avail);
    }
    if (len > avail) break;
    p = body + len + (len & 1);
  }
  const bool pcm = format == 1 && (bits == 16 || bits == 24 || bits == 32), flt = format == 3 && bits == 32;
  if (!(pcm || flt) || channels < 1 || channels > 2 || rate < 8000 || rate > 384000 || !data)
    throw std::runtime_error("unsupported WAV format");
  const size_t bytes = bits / 8, frame = bytes * channels;
  const size_t n = std::min(dataLen / frame, size_t(kMaxIr) * rate / kRate + 2);
  std::vector<float> in(n);
  for (size_t i = 0; i < n; i++)
  {
    const size_t p = data + i * frame;
    if (flt)
    {
      float v;
      std::memcpy(&v, &d[p], 4);
      in[i] = std::isfinite(v) ? v : 0.0f;
    }
    else
    {
      uint32_t v = 0;
      for (size_t b = 0; b < bytes; b++) v |= uint32_t(d[p + b]) << (8 * (4 - bytes + b));
      in[i] = float(int32_t(v)) / 2147483648.0f;
    }
  }
  if (in.empty()) throw std::runtime_error("the WAV is empty");
  const double step = double(rate) / kRate;
  std::vector<float> out;
  for (double t = 0; t < double(in.size()) && out.size() < kMaxIr; t += step)
  {
    const size_t i = size_t(t);
    const float frac = float(t - double(i)), next = i + 1 < in.size() ? in[i + 1] : 0.0f;
    out.push_back(in[i] + (next - in[i]) * frac);
  }
  return out;
}

class Engine
{
public:
  Engine()
  : delay_(kRate * 2, 0.0f)
  , wetRing_(new std::atomic<int16_t>[kRiffLen]())
  , dryRing_(new std::atomic<int16_t>[kRiffLen]())
  , tunerRing_(new std::atomic<float>[kTunerLen]())
  {
    const float defaults[NUM_PARAMS] = {0, -70, 5, 5, 5, 0, 0, 0, 380, 1, 1, 0, 0, 0,
                                        0, 0.5f, 0, 0.4f, 0, 0.5f, 0, 0.5f};
    // hiss filter: cut rumble before the amp, cut fizz after it
    rumble_.highpass(80.0f);
    fizz1_.lowpass(5500.0f, 0.54f);
    fizz2_.lowpass(5500.0f, 1.31f);
    for (int i = 0; i < NUM_PARAMS; i++) p_[i] = defaults[i];
  }

  void set(int id, float v)
  {
    if (id < 0 || id >= NUM_PARAMS || !std::isfinite(v)) return;
    p_[id] = v;
    if (id == ECO) applyEco();
  }
  float get(int id) const { return p_[id].load(std::memory_order_relaxed); }

  // Not real-time safe. Returns the model's sample rate (or -1 if the file doesn't say).
  double loadModel(const std::string& path)
  {
    std::unique_ptr<nam::DSP> m = nam::get_dsp(std::filesystem::path(path));
    if (!m) throw std::runtime_error("couldn't read this model");
    if (m->NumInputChannels() != 1 || m->NumOutputChannels() != 1)
      throw std::runtime_error("only mono models are supported");
    const double rate = m->GetExpectedSampleRate();
    if (auto* s = dynamic_cast<nam::SlimmableModel*>(m.get())) s->SetSlimmableSize(get(ECO) > 0.5f ? 0.0 : 1.0);
    m->Reset(kRate, kBlock);
    std::lock_guard<std::mutex> lock(swap_);
    model_ = std::move(m);
    return rate;
  }

  void loadIr(const std::string& path)
  {
    std::vector<float> ir = readIrWav(path);
    float energy = 0;
    for (float v : ir) energy += v * v;
    if (energy <= 1e-12f) throw std::runtime_error("the IR is silent");
    const float g = 1.0f / std::sqrt(energy);
    Eigen::VectorXf rev(int(ir.size()));
    for (size_t i = 0; i < ir.size(); i++) rev(int(ir.size() - 1 - i)) = ir[i] * g;
    std::lock_guard<std::mutex> lock(swap_);
    ir_ = std::move(rev);
    hist_.assign(2 * size_t(ir_.size()), 0.0f);
    histPos_ = 0;
  }

  void clearIr()
  {
    std::lock_guard<std::mutex> lock(swap_);
    ir_.resize(0);
  }
  void clearModel()
  {
    std::lock_guard<std::mutex> lock(swap_);
    model_.reset();
  }
  bool modelIsSlimmable()
  {
    std::lock_guard<std::mutex> lock(swap_);
    return dynamic_cast<nam::SlimmableModel*>(model_.get()) != nullptr;
  }

  // Audio thread. in/out are mono, 48 kHz.
  void process(const float* in, float* out, int frames)
  {
    const auto t0 = std::chrono::steady_clock::now();
    for (int done = 0; done < frames; done += kBlock)
      block(in + done, out + done, std::min(kBlock, frames - done));
    const float spent = std::chrono::duration<float>(std::chrono::steady_clock::now() - t0).count();
    if (frames > 0) load_ = load_ * 0.95f + 0.05f * spent * kRate / float(frames);
  }

  float takeInPeak() { return inPeak_.exchange(0); }
  float takeOutPeak() { return outPeak_.exchange(0); }
  float cpuLoad() const { return load_; }

  // Pitch detection (YIN) on the raw guitar signal. Returns 0 when there's no clear note.
  float tunerHz() const
  {
    constexpr int n = kTunerLen / 2; // after 2x decimation: 24 kHz
    constexpr int maxLag = 900, win = n - maxLag; // down to ~27 Hz
    std::vector<float> x(n);
    const uint32_t start = tunerPos_.load();
    float rms = 0;
    for (int i = 0; i < n; i++)
    {
      x[i] = 0.5f * (tunerRing_[(start + 2 * i) % kTunerLen].load(std::memory_order_relaxed)
                     + tunerRing_[(start + 2 * i + 1) % kTunerLen].load(std::memory_order_relaxed));
      rms += x[i] * x[i];
    }
    if (std::sqrt(rms / n) < 0.003f) return 0;
    std::vector<float> d(maxLag + 1, 1.0f);
    float running = 0;
    for (int lag = 1; lag <= maxLag; lag++)
    {
      float s = 0;
      for (int i = 0; i < win; i++)
      {
        const float e = x[i] - x[i + lag];
        s += e * e;
      }
      running += s;
      d[lag] = running > 0 ? s * float(lag) / running : 1.0f;
    }
    for (int lag = 16; lag < maxLag; lag++)
    {
      if (d[lag] < 0.15f)
      {
        while (lag + 1 < maxLag && d[lag + 1] < d[lag]) lag++;
        const float a = d[lag - 1], b = d[lag], c = d[lag + 1], den = a - 2 * b + c;
        const float shift = std::fabs(den) > 1e-9f ? 0.5f * (a - c) / den : 0.0f;
        return 24000.0f / (float(lag) + shift);
      }
    }
    return 0;
  }

  // Writes the last (up to) 30 s as two mono WAVs: amped sound and clean DI. Returns seconds saved.
  float saveRiff(const std::string& wetPath, const std::string& dryPath) const
  {
    const uint64_t end = riffCount_.load();
    // skip the oldest 0.2 s so the audio thread can't overwrite what we're copying
    const uint64_t len = std::min<uint64_t>(end, kRiffLen - kRate / 5);
    if (len < kRate / 2) return 0;
    const bool ok = writeWav(wetPath, wetRing_.get(), end - len, len) && writeWav(dryPath, dryRing_.get(), end - len, len);
    return ok ? float(len) / kRate : 0;
  }

private:
  void applyEco()
  {
    std::lock_guard<std::mutex> lock(swap_);
    if (auto* s = dynamic_cast<nam::SlimmableModel*>(model_.get())) s->SetSlimmableSize(get(ECO) > 0.5f ? 0.0 : 1.0);
  }

  static bool writeWav(const std::string& path, const std::atomic<int16_t>* ring, uint64_t from, uint64_t len)
  {
    std::ofstream f(path, std::ios::binary);
    auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    const uint32_t bytes = uint32_t(len * 2);
    f.write("RIFF", 4); u32(36 + bytes); f.write("WAVEfmt ", 8); u32(16); u16(1); u16(1);
    u32(kRate); u32(kRate * 2); u16(2); u16(16); f.write("data", 4); u32(bytes);
    for (uint64_t i = 0; i < len; i++) u16(uint16_t(ring[(from + i) % kRiffLen].load(std::memory_order_relaxed)));
    return bool(f);
  }

  static void raise(std::atomic<float>& a, float v)
  {
    if (v > a.load(std::memory_order_relaxed)) a.store(v, std::memory_order_relaxed);
  }

  void block(const float* in, float* out, int n)
  {
    const float inGain = dbToGain(get(INPUT_DB));
    const float gateDb = get(GATE_DB), gateLin = dbToGain(gateDb);
    const bool gateOn = gateDb > -99.0f, tuner = get(TUNER_ON) > 0.5f;
    const bool hiss = get(HISS) > 0.5f;
    float dry[kBlock], x[kBlock], y[kBlock];
    float inPk = 0;
    uint32_t tp = tunerPos_.load(std::memory_order_relaxed);
    for (int i = 0; i < n; i++)
    {
      const float raw = std::isfinite(in[i]) ? in[i] : 0.0f;
      dry[i] = raw;
      tunerRing_[tp].store(raw, std::memory_order_relaxed);
      tp = (tp + 1) % kTunerLen;
      inPk = std::max(inPk, std::fabs(raw));
      const float s = (hiss ? rumble_.run(raw) : raw) * inGain;
      // gate: fast-attack envelope, hold-ish release, 4 dB hysteresis
      const float mag = std::fabs(s);
      env_ = mag > env_ ? mag : env_ * 0.9990f;
      if (env_ > gateLin) gateOpen_ = true;
      else if (env_ < gateLin * 0.63f) gateOpen_ = false;
      const float target = (!gateOn || gateOpen_) ? 1.0f : 0.0f;
      gateGain_ += (target - gateGain_) * (target > gateGain_ ? 0.02f : 0.0008f);
      x[i] = pedalsIn(s * gateGain_);
    }
    tunerPos_.store(tp);
    raise(inPeak_, inPk);

    updateTone();
    const float outGain = dbToGain(get(OUTPUT_DB));
    const float dMix = get(DELAY_MIX), rMix = get(REVERB_MIX);
    const size_t dLen = delay_.size();
    const size_t dTime = size_t(std::clamp(get(DELAY_MS), 40.0f, 1500.0f) * kRate / 1000.0f);

    std::unique_lock<std::mutex> lock(swap_, std::try_to_lock);
    if (!lock.owns_lock()) // a model is being swapped in: stay quiet for this block
    {
      std::fill(out, out + n, 0.0f);
      return;
    }
    float norm = 1.0f;
    if (model_)
    {
      float* ip[1] = {x};
      float* op[1] = {y};
      model_->process(ip, op, n);
      if (get(NORMALIZE) > 0.5f && model_->HasLoudness())
        norm = dbToGain(std::clamp(float(-18.0 - model_->GetLoudness()), -30.0f, 30.0f));
    }
    else std::copy(x, x + n, y);

    const int irLen = int(ir_.size());
    const bool cab = irLen > 0 && get(CAB_ON) > 0.5f;
    float outPk = 0;
    uint64_t rc = riffCount_.load(std::memory_order_relaxed);
    for (int i = 0; i < n; i++)
    {
      float s = std::isfinite(y[i]) ? y[i] * norm : 0.0f;
      s = treble_.run(middle_.run(bass_.run(s)));
      if (irLen > 0)
      {
        // doubled ring buffer keeps the last irLen samples contiguous
        hist_[histPos_] = hist_[histPos_ + irLen] = s;
        histPos_ = (histPos_ + 1) % size_t(irLen);
        if (cab) s = ir_.dot(Eigen::Map<const Eigen::VectorXf>(hist_.data() + histPos_, irLen));
      }
      if (hiss) s = fizz2_.run(fizz1_.run(s));
      s = pedalsOut(s);
      const float echo = delay_[(dPos_ + dLen - dTime) % dLen];
      echoTone_ += 0.35f * (echo - echoTone_);
      delay_[dPos_] = s + echoTone_ * 0.38f;
      dPos_ = (dPos_ + 1) % dLen;
      s += echo * dMix * 0.7f;
      s += reverb_.run(s) * rMix * 0.9f;
      s *= outGain;
      // soft safety clip above -2.5 dBFS so nothing blows up your ears
      const float a = std::fabs(s);
      if (a > 0.75f) s = std::copysign(0.75f + 0.24f * std::tanh((a - 0.75f) / 0.24f), s);
      outPk = std::max(outPk, std::fabs(s));
      if (!tuner)
      {
        wetRing_[rc % kRiffLen].store(int16_t(s * 32767.0f), std::memory_order_relaxed);
        dryRing_[rc % kRiffLen].store(int16_t(std::clamp(dry[i], -1.0f, 1.0f) * 32767.0f), std::memory_order_relaxed);
        rc++;
      }
      out[i] = tuner ? 0.0f : s;
    }
    riffCount_.store(rc);
    raise(outPeak_, outPk);
  }

  // Pedals in front of the amp: compressor then overdrive.
  float pedalsIn(float s)
  {
    if (get(COMP_ON) > 0.5f)
    {
      const float amount = get(COMP), mag = std::fabs(s);
      compEnv_ += (mag - compEnv_) * (mag > compEnv_ ? 0.01f : 0.0003f);
      const float threshold = dbToGain(-12.0f - 24.0f * amount);
      if (compEnv_ > threshold) s *= std::pow(threshold / compEnv_, 0.75f); // 4:1
      s *= dbToGain(10.0f * amount); // make-up gain
    }
    if (get(DRIVE_ON) > 0.5f)
    {
      const float amount = get(DRIVE), gain = dbToGain(6.0f + 30.0f * amount);
      driveLow_ += 0.085f * (s - driveLow_); // keep bass out of the clipper (~680 Hz)
      const float clipped = std::tanh((s - 0.7f * driveLow_) * gain);
      driveTone_ += 0.45f * (clipped - driveTone_);
      s = driveTone_ * (0.35f - 0.15f * amount);
    }
    return s;
  }

  // Pedals after the cab: chorus then tremolo.
  float pedalsOut(float s)
  {
    chorus_[cPos_] = s;
    if (get(CHORUS_ON) > 0.5f)
    {
      chorusPhase_ += 0.8f / kRate;
      if (chorusPhase_ >= 1) chorusPhase_ -= 1;
      const float delay = kRate * (0.012f + 0.004f * get(CHORUS) * std::sin(2 * kPi * chorusPhase_));
      const float at = float(cPos_ + chorus_.size()) - delay;
      const size_t i = size_t(at);
      const float a = chorus_[i % chorus_.size()], b = chorus_[(i + 1) % chorus_.size()];
      s = 0.75f * s + 0.6f * (a + (b - a) * (at - float(i)));
    }
    cPos_ = (cPos_ + 1) % chorus_.size();
    if (get(TREM_ON) > 0.5f)
    {
      tremPhase_ += 5.0f / kRate;
      if (tremPhase_ >= 1) tremPhase_ -= 1;
      s *= 1.0f - get(TREM) * (0.5f + 0.5f * std::sin(2 * kPi * tremPhase_));
    }
    return s;
  }

  void updateTone()
  {
    const float b = get(BASS), m = get(MIDDLE), t = get(TREBLE);
    if (b != lastB_) bass_.shelf(150.0f, (lastB_ = b, (b - 5) * 2.4f), false);
    if (m != lastM_) middle_.peak(500.0f, 0.7f, (lastM_ = m, (m - 5) * 2.4f));
    if (t != lastT_) treble_.shelf(2000.0f, (lastT_ = t, (t - 5) * 2.4f), true);
  }

  std::atomic<float> p_[NUM_PARAMS];
  std::mutex swap_; // guards model_, ir_, hist_
  std::unique_ptr<nam::DSP> model_;
  Eigen::VectorXf ir_;
  std::vector<float> hist_;
  size_t histPos_ = 0;
  Biquad bass_, middle_, treble_, rumble_, fizz1_, fizz2_;
  float lastB_ = -1, lastM_ = -1, lastT_ = -1;
  float env_ = 0, gateGain_ = 1, echoTone_ = 0;
  bool gateOpen_ = false;
  std::vector<float> delay_;
  size_t dPos_ = 0;
  Reverb reverb_;
  std::vector<float> chorus_ = std::vector<float>(2048, 0.0f);
  size_t cPos_ = 0;
  float compEnv_ = 0, driveLow_ = 0, driveTone_ = 0, chorusPhase_ = 0, tremPhase_ = 0;
  std::unique_ptr<std::atomic<int16_t>[]> wetRing_, dryRing_;
  std::atomic<uint64_t> riffCount_{0};
  std::unique_ptr<std::atomic<float>[]> tunerRing_;
  std::atomic<uint32_t> tunerPos_{0};
  std::atomic<float> inPeak_{0}, outPeak_{0}, load_{0};
};
} // namespace ph
