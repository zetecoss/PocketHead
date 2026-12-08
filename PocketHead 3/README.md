# Pocket Head

A Neural Amp Modeler (`.nam`) player for Android.

## Get the APK (free, no Android Studio)
1. On a computer, make a GitHub account and a new repository.
2. Unzip this project. Upload **everything inside** the `PocketHead` folder to the repository,
   including the hidden `.github` folder (that is what builds the app).
   If drag-and-drop skips it: Add file > Create new file, name it `.github/workflows/build.yml`,
   and paste the contents of that file.
3. Open the **Actions** tab, wait for "Build APK" to go green.
4. Open the finished run and download **PocketHead-apk**. Unzip it to get `app-debug.apk`.
5. Send the APK to your phone, tap it, and allow installing from that source.

If the build goes red, copy the error from the log and send it to whoever is helping you.

Each build is signed with a new debug key, so uninstall the old app before installing a newer build.

## What you need to play
- A USB-C audio interface (or USB guitar cable) and **wired** headphones or speakers on it.
- Your captures: make a folder such as `Download/NAM` and put `.nam` files and cab IR `.wav` files in it.
  Android won't let apps pick the whole `Download` folder, so use a subfolder.

## Controls
- Drag a knob up/down. Double-tap resets it.
- Gear: input/output device, input channel, buffer, level matching, eco mode, delay time.
- CH A / B / C: three footswitch channels, each with its own capture, cab, knobs and delay time.
- PEDALS: compressor and overdrive (before the amp), chorus and tremolo (after the cab). Saved per channel.
- TUNER: mutes the output while you tune.
- SAVE RIFF: saves the last 30 seconds you played (amp sound + clean DI) into `riffs/` in your model folder.
- Threshold fully left turns the noise gate off.

## If it hisses or picks up noise
Turn **Input** down and use a cleaner capture (high gain multiplies noise). In settings, switch on
**Hiss filter**, then power on, mute the strings and tap **Learn noise**. A gate only silences the gaps
between notes; hiss under a ringing note comes down only with less gain or the filter.

## If it crackles
Raise the buffer in settings, try a lighter ("lite", "feather" or "nano") capture, or turn on eco mode
for A2 captures. Turn off battery saver. The CPU number at the top should stay well under 100%.

## Credits
- [NeuralAmpModelerCore](https://github.com/sdatkinson/NeuralAmpModelerCore) by Steven Atkinson (MIT)
- [Oboe](https://github.com/google/oboe) (Apache 2.0), [Eigen](https://eigen.tuxfamily.org) (MPL 2.0)
- Oswald and Yellowtail fonts (licences in `app/src/main/assets/fonts`)
