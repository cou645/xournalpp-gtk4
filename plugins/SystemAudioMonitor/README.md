# SystemAudioMonitor

Adds a menu item, **Plugins > Set Up System Audio Recording...**, that sets up (or
explains how to set up) a "system audio" input device — so Xournal++'s built-in
Audio Recording feature can capture whatever is playing out of your speakers or
headphones (a song, a lecture recording, a video call) instead of only the
microphone. Combine with Xournal++'s "Play Object" tool to take notes — arrangement
ideas, lecture annotations, whatever — each one linked to the exact moment in the
audio it was written at.

## Why this needs a plugin at all

Xournal++'s Lua API (`app.*`) has no audio functions whatsoever — no device list, no
way to set the input device from a script. This plugin works entirely through the
*standard* Lua `os`/`io` libraries (Xournal++ loads the unrestricted Lua standard
library, not a sandboxed subset) to shell out to OS tools and write OS config files
directly. It does not — and structurally cannot — reach into Xournal++'s own compiled
audio code.

## What it actually does, per platform

**Linux** — fully automatic. PulseAudio and PipeWire (via its `pactl`
compatibility shim) always expose a hidden `<sink-name>.monitor` source for
whatever your current default output is, but plain ALSA — which is what
Xournal++'s PortAudio build actually talks to — never lists it as a named
device on its own. This plugin runs `pactl get-default-sink`, then writes a
small named PCM block to `~/.asoundrc`:

```
pcm.xournal_system_audio {
    type pulse
    device "<your-current-default-sink>.monitor"
}
```

That block is delimited by `# --- SystemAudioMonitor plugin (Xournal++) ---` /
`# --- end SystemAudioMonitor plugin ---` markers so re-running the plugin (e.g.
after switching from speakers to headphones) replaces just that block, leaving
any other ALSA config you have untouched. **You must quit and relaunch
Xournal++** after running it — ALSA config is only read at process start —
then pick `xournal_system_audio` from Preferences > Audio Recording > Input
Device.

**macOS** — detection only, no file written. CoreAudio has no loopback
capability by design; Apple doesn't expose one, and nothing running in
userspace (this plugin included) can add one without a real virtual-audio
kernel driver. The plugin checks `system_profiler SPAudioDataType` for a known
driver (BlackHole, Rogue Amoeba Loopback, Soundflower) and either tells you
it's already usable directly from the Input Device dropdown (no file needed —
CoreAudio devices are just visible to PortAudio once installed), or points you
at installing BlackHole (free) if none is found.

**Windows** — instructions only, no file written and no detection performed.
WASAPI has no default loopback input either. Some drivers expose a disabled
"Stereo Mix" recording device (Sound Control Panel > Recording tab > Show
Disabled Devices); if present and enabled, or if a virtual cable like
VB-CABLE is installed, it shows up directly in the Input Device dropdown, same
as macOS — nothing this plugin does is needed once that's set up. Reliably
probing Windows' mixer state isn't practical from plain Lua, so this path just
shows the manual steps instead of guessing.

## Known limitation

This plugin can get a device *into the dropdown*; it cannot select it *for*
you (`app.*` has no `setAudioInputDevice` call), and on Linux specifically, it
has to be re-run any time your default output device changes (headphones vs.
speakers, a different USB DAC, etc.) since the `.monitor` name is tied to
whichever sink was default at the moment you ran it.
