// Oboe (low-latency full duplex) + JNI bridge.
#include <jni.h>
#include <cstdio>
#include <cstring>
#include <mutex>

#include <oboe/Oboe.h>

#include "engine.h"

namespace
{
ph::Engine& engine()
{
  static ph::Engine e;
  return e;
}

class Duplex : public oboe::FullDuplexStream, public oboe::AudioStreamErrorCallback
{
public:
  std::atomic<bool> lost{false};
  int inChannel = 0;

  oboe::DataCallbackResult onBothStreamsReady(const void* inputData, int inFrames, void* outputData,
                                              int outFrames) override
  {
    const float* in = static_cast<const float*>(inputData);
    float* out = static_cast<float*>(outputData);
    const int inCh = getInputStream()->getChannelCount(), outCh = getOutputStream()->getChannelCount();
    const int pick = std::min(inChannel, inCh - 1);
    const int total = std::min(inFrames, outFrames);
    float mono[ph::kBlock], wet[ph::kBlock];
    for (int done = 0; done < total; done += ph::kBlock)
    {
      const int n = std::min(ph::kBlock, total - done);
      for (int i = 0; i < n; i++) mono[i] = in[(done + i) * inCh + pick];
      engine().process(mono, wet, n);
      for (int i = 0; i < n; i++)
        for (int c = 0; c < outCh; c++) out[(done + i) * outCh + c] = wet[i];
    }
    return oboe::DataCallbackResult::Continue; // any shortfall was already zeroed by Oboe
  }

  void onErrorAfterClose(oboe::AudioStream*, oboe::Result) override { lost = true; }
};

std::mutex gLife;
std::shared_ptr<Duplex> gDuplex;
std::shared_ptr<oboe::AudioStream> gIn, gOut;

void stopLocked()
{
  if (gOut) { gOut->stop(); gOut->close(); }
  if (gIn) { gIn->stop(); gIn->close(); }
  gOut.reset();
  gIn.reset();
  gDuplex.reset();
}

std::string startLocked(int inId, int outId, int channel, int bursts)
{
  stopLocked();
  auto duplex = std::make_shared<Duplex>();
  duplex->inChannel = channel;

  oboe::AudioStreamBuilder out;
  out.setDirection(oboe::Direction::Output)
    ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
    ->setSharingMode(oboe::SharingMode::Exclusive)
    ->setFormat(oboe::AudioFormat::Float)
    ->setFormatConversionAllowed(true)
    ->setChannelCount(2)
    ->setChannelConversionAllowed(true)
    ->setSampleRate(ph::kRate)
    ->setSampleRateConversionQuality(oboe::SampleRateConversionQuality::Medium)
    ->setUsage(oboe::Usage::Game)
    ->setDataCallback(std::static_pointer_cast<oboe::AudioStreamDataCallback>(
      std::static_pointer_cast<oboe::FullDuplexStream>(duplex)))
    ->setErrorCallback(std::static_pointer_cast<oboe::AudioStreamErrorCallback>(duplex));
  if (outId > 0) out.setDeviceId(outId);
  oboe::Result r = out.openStream(gOut);
  if (r != oboe::Result::OK) return std::string("Output: ") + oboe::convertToText(r);

  oboe::AudioStreamBuilder in;
  in.setDirection(oboe::Direction::Input)
    ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
    ->setSharingMode(oboe::SharingMode::Exclusive)
    ->setFormat(oboe::AudioFormat::Float)
    ->setFormatConversionAllowed(true)
    ->setChannelCount(channel > 0 ? 2 : 1)
    ->setChannelConversionAllowed(true)
    ->setSampleRate(ph::kRate)
    ->setSampleRateConversionQuality(oboe::SampleRateConversionQuality::Medium)
    ->setInputPreset(oboe::InputPreset::VoicePerformance)
    ->setBufferCapacityInFrames(gOut->getBufferCapacityInFrames() * 2);
  if (inId > 0) in.setDeviceId(inId);
  r = in.openStream(gIn);
  if (r != oboe::Result::OK) return std::string("Input: ") + oboe::convertToText(r);

  gOut->setBufferSizeInFrames(gOut->getFramesPerBurst() * std::max(1, bursts));
  duplex->setSharedInputStream(gIn);
  duplex->setSharedOutputStream(gOut);
  r = duplex->start();
  if (r != oboe::Result::OK) return std::string("Start: ") + oboe::convertToText(r);
  gDuplex = duplex;
  return "";
}

std::string str(JNIEnv* env, jstring s)
{
  const char* c = env->GetStringUTFChars(s, nullptr);
  std::string out(c ? c : "");
  if (c) env->ReleaseStringUTFChars(s, c);
  return out;
}

// JNI's NewStringUTF aborts on invalid UTF-8, so keep error messages plain ASCII.
jstring jstr(JNIEnv* env, std::string s)
{
  for (char& c : s)
    if (static_cast<unsigned char>(c) < 32 || static_cast<unsigned char>(c) > 126) c = ' ';
  return env->NewStringUTF(s.c_str());
}
} // namespace

#define JNI(type, name) extern "C" JNIEXPORT type JNICALL Java_com_pockethead_app_Engine_##name

JNI(jstring, start)(JNIEnv* env, jclass, jint inId, jint outId, jint channel, jint bursts)
{
  std::lock_guard<std::mutex> l(gLife);
  const std::string err = startLocked(inId, outId, channel, bursts);
  if (!err.empty()) stopLocked();
  return jstr(env, err);
}

JNI(void, stop)(JNIEnv*, jclass)
{
  std::lock_guard<std::mutex> l(gLife);
  stopLocked();
}

JNI(void, set)(JNIEnv*, jclass, jint id, jfloat v) { engine().set(id, v); }

// Returns "ok|<sampleRate>|<slimmable 0/1>" or "err|<message>"
JNI(jstring, loadModel)(JNIEnv* env, jclass, jstring path)
{
  try
  {
    const double rate = engine().loadModel(str(env, path));
    return jstr(env, "ok|" + std::to_string(int(rate)) + "|" + (engine().modelIsSlimmable() ? "1" : "0"));
  }
  catch (const std::exception& e)
  {
    return jstr(env, std::string("err|") + e.what());
  }
}

JNI(jstring, loadIr)(JNIEnv* env, jclass, jstring path)
{
  try
  {
    engine().loadIr(str(env, path));
    return jstr(env, "");
  }
  catch (const std::exception& e)
  {
    return jstr(env, e.what());
  }
}

JNI(void, clearIr)(JNIEnv*, jclass) { engine().clearIr(); }
JNI(void, clearModel)(JNIEnv*, jclass) { engine().clearModel(); }

JNI(jstring, status)(JNIEnv* env, jclass, jboolean wantPitch)
{
  bool running = false, lost = false;
  double ms = -1;
  int xruns = 0, rate = 0, burst = 0;
  {
    std::lock_guard<std::mutex> l(gLife);
    if (gDuplex)
    {
      lost = gDuplex->lost;
      running = !lost;
      if (running)
      {
        auto a = gIn->calculateLatencyMillis();
        auto b = gOut->calculateLatencyMillis();
        if (a && b) ms = a.value() + b.value();
        auto x = gOut->getXRunCount();
        if (x) xruns = x.value();
        rate = gOut->getHardwareSampleRate() > 0 ? gOut->getHardwareSampleRate() : gOut->getSampleRate();
        burst = gOut->getFramesPerBurst();
      }
    }
  }
  char buf[320];
  std::snprintf(buf, sizeof buf,
                "{\"running\":%s,\"lost\":%s,\"in\":%.4f,\"out\":%.4f,\"cpu\":%.3f,\"ms\":%.1f,\"xruns\":%d,"
                "\"rate\":%d,\"burst\":%d,\"hz\":%.2f}",
                running ? "true" : "false", lost ? "true" : "false", engine().takeInPeak(), engine().takeOutPeak(),
                engine().cpuLoad(), ms, xruns, rate, burst, wantPitch ? engine().tunerHz() : 0.0f);
  return jstr(env, buf);
}

JNI(jfloat, saveRiff)(JNIEnv* env, jclass, jstring wet, jstring dry)
{
  return engine().saveRiff(str(env, wet), str(env, dry));
}
