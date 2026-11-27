# PCSX-Redux reference scripts (copy to build/ref/, adjust paths)

Run: `pcsx-redux.exe -portable -run -iso <cue> -dofile <lua>` (GT2 project: tools/downloads/pcsx-redux-31966/x).

```lua
-- same input as build/input-skip.txt; screenshots + VRAM dumps at chosen vsyncs
local n = 0
local out = 'C:/.../Need for Speed III/build/ref/us/'
local pad = PCSX.SIO0.slots[1].pads[1]
gListener = PCSX.Events.createEventListener('GPU::Vsync', function()
    n = n + 1
    if n >= 600 and (n - 600) % 300 == 0 then pad.setOverride(PCSX.CONSTS.PAD.BUTTON.START) end
    if n >= 608 and (n - 608) % 300 == 0 then pad.clearOverride(PCSX.CONSTS.PAD.BUTTON.START) end
    if n == 4100 then
        local f = Support.File.open(out .. 'vram.bin', 'TRUNCATE')
        f:writeMoveSlice(PCSX.GPU.getVRAM())          -- 2 MB slice, VRAM = first 1024x512x2 bytes
        f:close()
        local s = PCSX.GPU.takeScreenShot()           -- header "<w> <h> <bpp>\n" + pixels
        f = Support.File.open(out .. 'shot.raw', 'TRUNCATE')
        f:write(string.format('%d %d %s\n', s.width, s.height, tostring(s.bpp)))
        f:writeMoveSlice(s.data)
        f:close()
    end
    if n >= 4110 then PCSX.quit() end
end)
```
