-- SystemAudioMonitor
--
-- Sets up (or explains how to set up) a "system audio" recording device, so
-- Xournal++'s Audio Recording feature (Preferences > Audio Recording > Input
-- Device) can capture whatever is playing out of the speakers/headphones -
-- a song, a lecture recording, etc - instead of only the microphone.
--
-- Xournal++'s own plugin API (the `app.*` table) has no audio functions at
-- all - no device enumeration, no way to set Settings.audioInputDevice. This
-- plugin works entirely through the *standard* Lua `os`/`io` libraries
-- (available because Xournal++ calls luaL_openlibs() unrestricted), shelling
-- out to OS tools to do the real work.
--
-- Cross-platform reality check (see README.md for the long version):
--   Linux   - PulseAudio/PipeWire always expose a hidden ".monitor" source
--             for whatever your default sink is, but ALSA (what Xournal++'s
--             PortAudio build actually talks to) never lists it as a named
--             input device on its own. This plugin writes a small ALSA
--             config block that names it, so it shows up in the dropdown.
--             Fully automatic.
--   macOS   - CoreAudio has no loopback capability at all, by Apple's
--             design. The only way to get one is a real virtual-audio-driver
--             kernel extension (BlackHole, Loopback, Soundflower, ...). If
--             one is already installed, PortAudio already lists it as an
--             ordinary input device - no config file needed, nothing for
--             this plugin to write. This plugin only *detects* whether one
--             is present and tells you which; it cannot install a driver
--             (that needs an admin-password installer, not a Lua script).
--   Windows - WASAPI similarly has no user-facing loopback input by
--             default. Some sound drivers expose a disabled "Stereo Mix"
--             recording device; if enabled (or a virtual cable like
--             VB-CABLE is installed), it shows up directly in Xournal++'s
--             own dropdown, same as macOS. This plugin can't reliably probe
--             Windows' mixer state from plain Lua, so it just shows the
--             manual steps.

local function trim(s)
    if not s then return nil end
    return (s:gsub("^%s+", ""):gsub("%s+$", ""))
end

-- Runs a shell command and returns its stdout (trimmed), or
-- nil if the command failed / isn't available. Never throws.
local function shell(cmd)
    local ok, handle = pcall(io.popen, cmd .. " 2>/dev/null")
    if not ok or handle == nil then return nil end
    local out = handle:read("*a")
    handle:close()
    return trim(out)
end

local function detectOS()
    -- package.config's first character is the platform's path separator:
    -- "\" on Windows, "/" on everything Lua's stdlib treats as POSIX-like.
    if package.config:sub(1, 1) == "\\" then
        return "windows"
    end
    local uname = shell("uname -s")
    if uname == "Darwin" then
        return "macos"
    end
    return "linux"  -- default assumption for everything else (Linux, BSD, ...)
end

local ASOUNDRC_MARKER_BEGIN = "# --- SystemAudioMonitor plugin (Xournal++) ---"
local ASOUNDRC_MARKER_END = "# --- end SystemAudioMonitor plugin ---"
local PCM_NAME = "xournal_system_audio"

-- Returns "" if the file doesn't exist, or nil and the error if it can't be read.
local function readFile(path)
    local f, err, code = io.open(path, "r")
    if not f then
        if code == 2 then return "" end  -- ENOENT
        return nil, err
    end
    local content, readErr = f:read("*a")
    f:close()
    return content, readErr
end

local function writeFile(path, content)
    local f, err = io.open(path, "w")
    if not f then return false, err end
    f:write(content)
    f:close()
    return true
end

-- Escapes Lua pattern magic characters so a literal string (our markers,
-- which contain "-", "(", ")", "+") can be safely embedded in a gsub pattern.
local function escapePattern(s)
    return (s:gsub("([%^%$%(%)%%%.%[%]%*%+%-%?])", "%%%1"))
end

-- Removes any previously-written block from a prior run of this plugin, so
-- re-running it (e.g. after switching speakers/headphones) doesn't pile up
-- duplicate pcm.xournal_system_audio definitions, which ALSA would reject.
local function stripOldBlock(content)
    local pattern = escapePattern(ASOUNDRC_MARKER_BEGIN) .. ".-" .. escapePattern(ASOUNDRC_MARKER_END) .. "\n?"
    return (content:gsub(pattern, ""))
end

local function setupLinux()
    local sink = shell("pactl get-default-sink")
    if not sink or sink == "" then
        app.openDialog(
            "Couldn't find a PulseAudio/PipeWire default sink (tried `pactl get-default-sink`).\n\n" ..
            "This plugin needs PulseAudio or PipeWire's pulse-compatibility layer to identify which " ..
            "device to loop back. If you're on plain ALSA with neither running, you'll need to set up " ..
            "the ALSA loopback (snd-aloop) or a monitor PCM by hand instead.",
            {"OK"}, "", true)
        return
    end

    local home = os.getenv("HOME")
    if not home then
        app.openDialog("Couldn't determine $HOME - can't write ~/.asoundrc.", {"OK"}, "", true)
        return
    end

    local asoundrcPath = home .. "/.asoundrc"
    local current, readErr = readFile(asoundrcPath)
    if not current then
        app.openDialog("Couldn't read " .. asoundrcPath .. ", so it was left unchanged:\n" .. tostring(readErr),
                       {"OK"}, "", true)
        return
    end
    local existing = stripOldBlock(current)
    local block = ASOUNDRC_MARKER_BEGIN .. "\n" ..
                  "pcm." .. PCM_NAME .. " {\n" ..
                  "    type pulse\n" ..
                  "    device \"" .. sink .. ".monitor\"\n" ..
                  "}\n" ..
                  ASOUNDRC_MARKER_END .. "\n"

    -- Keep whatever the user already has in there; just append/replace our block.
    local newContent = existing
    if #existing > 0 and not existing:match("\n$") then
        newContent = newContent .. "\n"
    end
    newContent = newContent .. block

    local ok, err = writeFile(asoundrcPath, newContent)
    if not ok then
        app.openDialog("Failed to write " .. asoundrcPath .. ":\n" .. tostring(err), {"OK"}, "", true)
        return
    end

    app.openDialog(
        "Done. Added a '" .. PCM_NAME .. "' recording device to " .. asoundrcPath ..
        ", routed to your current default output (" .. sink .. ".monitor).\n\n" ..
        "Quit and relaunch Xournal++, then go to Preferences > Audio Recording > Input Device and " ..
        "select '" .. PCM_NAME .. "'. Re-run this plugin any time you switch speakers/headphones - " ..
        "it always points at whatever the current default output is at the time you run it.",
        {"OK"}, "", false)
end

local function setupMacos()
    local profile = shell("system_profiler SPAudioDataType")
    local found = nil
    if profile then
        for _, name in ipairs({"BlackHole", "Loopback", "Soundflower", "iShowU Audio Capture"}) do
            if profile:find(name, 1, true) then
                found = name
                break
            end
        end
    end

    if found then
        app.openDialog(
            "Found an existing loopback audio driver: " .. found .. ".\n\n" ..
            "macOS needs no config file for this (unlike Linux) - it should already appear directly " ..
            "in Preferences > Audio Recording > Input Device. Just select it there; make sure your " ..
            "system output device is also set to route through it (or a Multi-Output Device combining " ..
            "it with your speakers, via Audio MIDI Setup, if you also want to hear the audio yourself).",
            {"OK"}, "", false)
    else
        app.openDialog(
            "No loopback audio driver detected (checked for BlackHole, Loopback, Soundflower).\n\n" ..
            "macOS has no built-in way to record what's playing out of your speakers - Apple doesn't " ..
            "expose it, and neither Xournal++ nor a Lua plugin can add it in software. You need a free " ..
            "virtual audio driver: install BlackHole (blackhole-audio.com, or 'brew install " ..
            "blackhole-2ch'), then set it as an Audio MIDI Setup Multi-Output Device alongside your " ..
            "normal speakers so you can still hear playback. Once installed, it'll appear directly in " ..
            "Xournal++'s own Input Device dropdown - re-run this plugin afterward just to confirm.",
            {"OK"}, "", true)
    end
end

local function setupWindows()
    app.openDialog(
        "Windows has no built-in loopback recording device Xournal++ can select automatically, and " ..
        "this plugin can't reliably probe Windows' audio mixer from a Lua script the way it can on " ..
        "Linux. Two options, either of which will then show up directly in Preferences > Audio " ..
        "Recording > Input Device (no plugin step needed once set up):\n\n" ..
        "1) 'Stereo Mix' - right-click the speaker icon in the taskbar > Sounds > Recording tab > " ..
        "right-click empty space > 'Show Disabled Devices'. If 'Stereo Mix' appears, right-click it > " ..
        "Enable. Not all sound drivers expose this (increasingly rare on modern laptops).\n\n" ..
        "2) VB-CABLE (free, vb-audio.com/Cable) - a virtual audio cable. Set it as your playback " ..
        "device when you want to record, and it appears as a normal input device too.",
        {"OK"}, "", false)
end

function setupSystemAudio()
    local os_name = detectOS()
    if os_name == "linux" then
        setupLinux()
    elseif os_name == "macos" then
        setupMacos()
    else
        setupWindows()
    end
end

function initUi()
    app.registerUi({["menu"] = "Set Up System Audio Recording...", ["callback"] = "setupSystemAudio"})
end
